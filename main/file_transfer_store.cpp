// SPDX-License-Identifier: MIT
#include "file_transfer_store.h"
#include "file_transfer_names.h"
#include "sd_dictionary.h"
#include "sd_serial_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <limits>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
constexpr uint64_t RESERVE = 2ULL * 1024 * 1024;
constexpr uint64_t SYNC_BYTES = 64ULL * 1024;
constexpr uint32_t SYNC_MS = 2000;
constexpr uint32_t IO_TIMEOUT = 3000;
class IoLock {
public:
    explicit IoLock(uint32_t timeout = IO_TIMEOUT) : held(sd_dictionary_lock(timeout)) {}
    ~IoLock() { if (held) sd_dictionary_unlock(); }
    bool held;
};
uint32_t now_ms() { return static_cast<uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS); }
bool error(ft_store_t *s, int code, const char *what)
{
    if (s && !s->failed) {
        s->failed = true;
        s->system_errno = code ? code : EIO;
        const char *kind = s->system_errno == ENOSPC ? "FULL" :
            (s->system_errno == EACCES || s->system_errno == EPERM || s->system_errno == EROFS) ? "RO" :
            s->system_errno == EBUSY ? "BUSY" : s->system_errno == EFBIG ? "SIZE" : "IO";
        snprintf(s->message, sizeof(s->message), "%s: %s (errno=%d)%s", kind, what,
                 s->system_errno, s->temporary_path[0] ? "; partial retained" : "");
    }
    return false;
}
bool active(ft_store_t *s)
{
    if (!s || s->failed) return false;
    if (!s->session_active || !sd_dictionary_session_owned_by(s)) return error(s, EINVAL, "no SD session");
    return true;
}
bool path_join(char *out, size_t capacity, const char *dir, const char *base)
{
    const int n = snprintf(out, capacity, "%s/%s", dir, base);
    return n >= 0 && static_cast<size_t>(n) < capacity;
}
bool directory_locked(ft_store_t *s, const char *path)
{
    errno = 0;
    if (mkdir(path, 0775) != 0 && errno != EEXIST) return error(s, errno, "create directory");
    struct stat st = {};
    if (stat(path, &st) != 0) return error(s, errno, "stat directory");
    if (!S_ISDIR(st.st_mode)) return error(s, ENOTDIR, "directory name occupied");
    return true;
}
bool rounded(uint64_t n, uint64_t unit, uint64_t *out)
{
    if (!unit || n > UINT64_MAX - (unit - 1)) return false;
    *out = ((n + unit - 1) / unit) * unit;
    return true;
}
bool space_locked(ft_store_t *s, uint64_t additional)
{
    uint64_t total = 0, free = 0, need = 0;
    errno = 0;
    if (sd_dictionary_get_space_info(&total, &free) != ESP_OK) return error(s, errno, "SD free-space query");
    if (!rounded(additional, s->allocation_unit, &need) || need > UINT64_MAX - RESERVE)
        return error(s, EFBIG, "capacity arithmetic overflow");
    if (free < need + RESERVE) return error(s, ENOSPC, "2 MiB reserve / allocation required");
    return true;
}
// Directory scans release the I/O mutex between entries. The logical lease
// protects the DIR and mount, but never holds an SD lock during a task yield.
int exists_case(ft_store_t *s, const char *directory, const char *name)
{
    DIR *dir = nullptr;
    {
        IoLock lock;
        if (!lock.held) { error(s, ETIMEDOUT, "directory lock"); return -1; }
        dir = opendir(directory);
        if (!dir) { error(s, errno, "open directory"); return -1; }
    }
    int found = 0;
    size_t scanned = 0;
    while (true) {
        {
            IoLock lock;
            if (!lock.held) { error(s, ETIMEDOUT, "directory scan lock"); found = -1; break; }
            errno = 0;
            struct dirent *entry = readdir(dir);
            if (!entry) {
                if (errno) { error(s, errno, "read directory"); found = -1; }
                break;
            }
            if (ft_name_equal_ascii_case(entry->d_name, name)) { found = 1; break; }
        }
        // taskYIELD alone cannot schedule the lower-priority app/RX task.
        if (++scanned % 32 == 0) vTaskDelay(1);
    }
    {
        IoLock lock(0); // Never release lease with a live directory object.
        if (!lock.held || closedir(dir) != 0) { error(s, errno, "close directory"); found = -1; }
    }
    return found;
}
bool choose_final(ft_store_t *s, ft_protocol_t protocol, const char *remote)
{
    char base[13] = {}, candidate[13] = {};
    if (protocol == ft_protocol_t::ZMODEM) {
        if (!ft_name_normalize(remote, base)) return error(s, EINVAL, "invalid UTF-8 remote basename");
        for (unsigned i = 0; i <= 99; ++i) {
            if (i && i % 32 == 0) vTaskDelay(1);
            if (!ft_name_collision_candidate(base, i, candidate)) return error(s, EINVAL, "invalid filename candidate");
            // Internal RX-TEMP is reserved even if the directory does not yet exist.
            const int present = ft_name_equal_ascii_case(candidate, "RX-TEMP") ? 1 :
                exists_case(s, FT_STORE_DIRECTORY, candidate);
            if (present < 0) return false;
            if (!present) { snprintf(s->final_name, sizeof(s->final_name), "%s", candidate); return true; }
        }
    } else {
        for (unsigned i = 1; i <= 9999; ++i) {
            if (i % 32 == 0) vTaskDelay(1);
            snprintf(candidate, sizeof(candidate), "DOWN%04u.BIN", i);
            const int present = exists_case(s, FT_STORE_DIRECTORY, candidate);
            if (present < 0) return false;
            if (!present) { snprintf(s->final_name, sizeof(s->final_name), "%s", candidate); return true; }
        }
    }
    return error(s, EEXIST, "NAME FULL");
}
bool sync_locked(ft_store_t *s)
{
    errno = 0;
    if (fsync(s->fd) != 0) return error(s, errno, "sync receive");
    s->bytes_since_sync = 0;
    s->last_sync_ms = now_ms();
    return true;
}
bool close_locked(ft_store_t *s)
{
    if (s->fd < 0) return !s->failed;
    const int fd = s->fd;
    s->fd = -1; // close consumes the descriptor even on failure; never retry it.
    errno = 0;
    if (close(fd) != 0) return error(s, errno, "close file");
    return !s->failed;
}
}

void ft_store_init(ft_store_t *s) { if (s) *s = ft_store_t{}; }

bool ft_store_begin_session(ft_store_t *s, uint32_t timeout_ms)
{
    if (!s) return false;
    if (s->session_active || s->fd >= 0) return error(s, EBUSY, "store already active");
    *s = ft_store_t{};
    if (!sd_dictionary_acquire_session(s, timeout_ms)) return error(s, EBUSY, "SD session occupied");
    s->session_active = true;
    s->logger_suspended = true;
    if (!sd_serial_log_drain_and_suspend_for_transfer(timeout_ms)) {
        error(s, ETIMEDOUT, "logger drain/sync failed or busy");
        // Drain may be inside SD I/O, or still own its FILE after a timeout.
        // Do not unmount it. Release lease and remove only our producer barrier.
        sd_dictionary_release_session(s);
        s->session_active = false;
        s->logger_suspended = false;
        sd_serial_log_resume_after_transfer();
        return false;
    }
    {
        IoLock lock;
        if (!lock.held) error(s, ETIMEDOUT, "mount lock");
        else if (sd_dictionary_mount_locked() != ESP_OK) error(s, ENODEV, "SD mount");
        else if (!directory_locked(s, FT_STORE_DIRECTORY)) {}
    }
    if (s->failed) { (void)ft_store_end_session(s); return false; }
    return true;
}

bool ft_store_open_send(ft_store_t *s, const char *base)
{
    if (!active(s)) return false;
    if (s->fd >= 0) return error(s, EBUSY, "file already open");
    if (!ft_name_validate_basename(base, 64)) return error(s, EINVAL, "invalid send basename");
    char path[160];
    if (!path_join(path, sizeof(path), FT_STORE_DIRECTORY, base)) return error(s, ENAMETOOLONG, "send filename");
    IoLock lock;
    if (!lock.held) return error(s, ETIMEDOUT, "open send lock");
    struct stat st = {};
    if (stat(path, &st) != 0) return error(s, errno, "stat send");
    if (!S_ISREG(st.st_mode)) return error(s, EINVAL, "send requires regular file");
    if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > FT_MAX_FILE_SIZE) return error(s, EFBIG, "send exceeds 2 GiB-1");
    int flags = O_RDONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    s->fd = open(path, flags);
    if (s->fd < 0) return error(s, errno, "open send");
    // Recheck the actual open object, not just the selection/stat snapshot.
    if (fstat(s->fd, &st) != 0) return error(s, errno, "fstat send");
    if (!S_ISREG(st.st_mode)) return error(s, EINVAL, "send opened non-regular file");
    if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) > FT_MAX_FILE_SIZE) return error(s, EFBIG, "send size changed beyond limit");
    s->size = static_cast<uint64_t>(st.st_size);
    s->position = 0;
    snprintf(s->final_name, sizeof(s->final_name), "%s", base);
    snprintf(s->original_name, sizeof(s->original_name), "%s", base);
    return true;
}

bool ft_store_begin_receive(ft_store_t *s, ft_protocol_t protocol, const char *remote,
                            bool hint_known, uint64_t hint)
{
    if (!active(s)) return false;
    if (s->fd >= 0) return error(s, EBUSY, "file already open");
    if (protocol != ft_protocol_t::XMODEM && protocol != ft_protocol_t::YMODEM && protocol != ft_protocol_t::ZMODEM)
        return error(s, EINVAL, "receive protocol");
    if (hint_known && hint > FT_MAX_FILE_SIZE) return error(s, EFBIG, "receive hint exceeds 2 GiB-1");
    if (remote && remote[0]) {
        if (!ft_name_validate_basename(remote, sizeof(s->original_name))) return error(s, EINVAL, "invalid remote basename");
        snprintf(s->original_name, sizeof(s->original_name), "%s", remote);
    } else if (protocol == ft_protocol_t::ZMODEM) return error(s, EINVAL, "ZMODEM requires filename");
    {
        IoLock lock;
        if (!lock.held) return error(s, ETIMEDOUT, "receive preparation lock");
        if (sd_dictionary_get_allocation_unit(&s->allocation_unit) != ESP_OK)
            return error(s, errno, "FAT allocation unit query");
        if (!directory_locked(s, FT_STORE_TEMP_DIRECTORY)) return false;
        // At least one cluster accounts for the newly created temporary entry.
        if (!space_locked(s, hint_known && hint ? hint : s->allocation_unit)) return false;
    }
    if (!choose_final(s, protocol, remote)) return false;
    for (unsigned i = 1; i <= 999999; ++i) {
        if (i % 32 == 0) vTaskDelay(1);
        char temp[13], path[128];
        snprintf(temp, sizeof(temp), "RX%06u.TMP", i);
        const int present = exists_case(s, FT_STORE_TEMP_DIRECTORY, temp);
        if (present < 0) return false;
        if (present) continue;
        if (!path_join(path, sizeof(path), FT_STORE_TEMP_DIRECTORY, temp)) return error(s, ENAMETOOLONG, "temporary filename");
        IoLock lock;
        if (!lock.held) return error(s, ETIMEDOUT, "create temporary lock");
        errno = 0;
        s->fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0664);
        if (s->fd < 0) {
            if (errno == EEXIST) continue;
            return error(s, errno, "exclusive create temporary");
        }
        snprintf(s->temporary_path, sizeof(s->temporary_path), "%s", path);
        s->receiving = true;
        s->position = s->size = 0;
        s->last_sync_ms = now_ms();
        return true;
    }
    return error(s, EEXIST, "TEMP NAME FULL");
}

ssize_t ft_store_read(ft_store_t *s, void *buffer, size_t length)
{
    if (!active(s)) return -1;
    if (s->fd < 0 || s->receiving || (!buffer && length)) { error(s, EINVAL, "read state/buffer"); return -1; }
    const uint64_t remaining = s->size - s->position;
    if (length > remaining) length = static_cast<size_t>(remaining);
    const size_t max_read = static_cast<size_t>(std::numeric_limits<ssize_t>::max());
    if (length > max_read) length = max_read;
    if (!length) return 0;
    IoLock lock;
    if (!lock.held) { error(s, ETIMEDOUT, "read lock"); return -1; }
    errno = 0;
    const ssize_t n = read(s->fd, buffer, length);
    if (n < 0 || n == 0) { error(s, errno, n == 0 ? "send source truncated" : "read send"); return -1; }
    s->position += static_cast<uint64_t>(n);
    return n;
}

bool ft_store_seek(ft_store_t *s, uint64_t position)
{
    if (!active(s)) return false;
    if (s->fd < 0 || s->receiving) return error(s, EINVAL, "seek send state");
    if (position > s->size || position > FT_MAX_FILE_SIZE) return error(s, EFBIG, "seek outside send file");
    IoLock lock;
    if (!lock.held) return error(s, ETIMEDOUT, "seek lock");
    errno = 0;
    const off_t result = lseek(s->fd, static_cast<off_t>(position), SEEK_SET);
    if (result < 0 || static_cast<uint64_t>(result) != position) return error(s, errno, "seek send");
    s->position = position;
    return true;
}

bool ft_store_write(ft_store_t *s, const void *buffer, size_t length)
{
    if (!active(s)) return false;
    if (s->fd < 0 || !s->receiving || (!buffer && length)) return error(s, EINVAL, "write receive state/buffer");
    if (s->position > FT_MAX_FILE_SIZE || length > FT_MAX_FILE_SIZE - s->position)
        return error(s, EFBIG, "receive exceeds 2 GiB-1");
    if (!length) return true;
    IoLock lock;
    if (!lock.held) return error(s, ETIMEDOUT, "write lock");
    // Conservative cluster-rounded check on every write, before consuming any
    // bytes. The hint does not reserve space or replace actual result checks.
    if (!space_locked(s, static_cast<uint64_t>(length))) return false;
    errno = 0;
    const ssize_t n = write(s->fd, buffer, length);
    const int code = errno;
    if (n > 0) { s->position += static_cast<uint64_t>(n); s->size = s->position; s->bytes_since_sync += static_cast<uint64_t>(n); }
    if (n < 0 || static_cast<size_t>(n) != length) return error(s, code ? code : ENOSPC, "short/failed receive write; tail may be incomplete");
    if (s->bytes_since_sync >= SYNC_BYTES || static_cast<uint32_t>(now_ms() - s->last_sync_ms) >= SYNC_MS)
        return sync_locked(s);
    return true;
}

bool ft_store_finish(ft_store_t *s)
{
    if (!active(s)) return false;
    if (s->fd < 0) return error(s, EINVAL, "finish requires open file");
    if (!s->receiving) return ft_store_close(s);
    {
        IoLock lock;
        if (!lock.held) return error(s, ETIMEDOUT, "finish lock");
        if (!sync_locked(s)) { (void)close_locked(s); return false; }
        if (!close_locked(s)) return false;
    }
    const int present = ft_name_equal_ascii_case(s->final_name, "RX-TEMP") ? 1 :
        exists_case(s, FT_STORE_DIRECTORY, s->final_name);
    if (present < 0) return false;
    if (present) return error(s, EEXIST, "final name appeared; refusing overwrite");
    char final_path[160];
    if (!path_join(final_path, sizeof(final_path), FT_STORE_DIRECTORY, s->final_name)) return error(s, ENAMETOOLONG, "final filename");
    IoLock lock;
    if (!lock.held) return error(s, ETIMEDOUT, "rename lock");
    // Application writers cannot race this check/rename: all obey the lease.
    // FAT VFS rejects an existing destination; do not depend on POSIX replace.
    struct stat st = {};
    errno = 0;
    if (stat(final_path, &st) == 0) return error(s, EEXIST, "final name occupied");
    if (errno != ENOENT) return error(s, errno, "final non-overwrite recheck");
    errno = 0;
    if (rename(s->temporary_path, final_path) != 0) return error(s, errno, "final rename");
    s->saved = true;
    snprintf(s->message, sizeof(s->message), "File saved");
    return true;
}

bool ft_store_close(ft_store_t *s)
{
    if (!s) return false;
    if (s->fd < 0) return !s->failed;
    // Cleanup may wait for current short SD I/O, but never serial traffic.
    IoLock lock(0);
    if (!lock.held) return error(s, ETIMEDOUT, "cleanup close lock");
    return close_locked(s);
}

bool ft_store_end_session(ft_store_t *s)
{
    if (!s) return false;
    // Failed begin_session already cleans its own lease/barrier. This call is
    // safe and idempotent even when the worker unconditionally ends preparation.
    (void)ft_store_close(s);
    if (s->fd >= 0) return false; // Never resume logger with an open transfer fd.
    if (s->session_active) {
        IoLock lock(0);
        if (!lock.held) return error(s, ETIMEDOUT, "session release lock");
        sd_dictionary_release_session(s);
        s->session_active = false;
        if (s->failed) sd_dictionary_unmount_locked();
    }
    if (s->logger_suspended) {
        s->logger_suspended = false;
        sd_serial_log_resume_after_transfer();
    }
    return !s->failed;
}

bool ft_store_list_page(size_t page, ft_file_t rows[FT_PAGE_SIZE], size_t *count,
                        bool *has_next, int *code, char *message, size_t message_capacity)
{
    ft_store_t s;
    DIR *dir = nullptr;
    size_t seen = 0;
    size_t inspected = 0;
    if (count) *count = 0;
    if (has_next) *has_next = false;
    if (rows) for (size_t i = 0; i < FT_PAGE_SIZE; ++i) rows[i] = ft_file_t{};
    if (!rows || !count || !has_next || page > SIZE_MAX / FT_PAGE_SIZE) error(&s, EINVAL, "invalid list page");
    else if (ft_store_begin_session(&s)) {
        {
            IoLock lock;
            if (!lock.held) error(&s, ETIMEDOUT, "list open lock");
            else if (!(dir = opendir(FT_STORE_DIRECTORY))) error(&s, errno, "list open directory");
        }
        const size_t skip = page * FT_PAGE_SIZE;
        while (dir && !s.failed) {
            if (inspected++ && inspected % 32 == 0) vTaskDelay(1);
            {
                IoLock lock;
                if (!lock.held) { error(&s, ETIMEDOUT, "list scan lock"); break; }
                errno = 0;
                struct dirent *entry = readdir(dir);
                if (!entry) { if (errno) error(&s, errno, "list read directory"); break; }
                if (!ft_name_validate_basename(entry->d_name, sizeof(rows[0].name))) continue;
                char path[160];
                if (!path_join(path, sizeof(path), FT_STORE_DIRECTORY, entry->d_name)) continue;
                struct stat st = {};
                if (stat(path, &st) != 0) { error(&s, errno, "list stat"); break; }
                if (!S_ISREG(st.st_mode) || st.st_size < 0 || static_cast<uint64_t>(st.st_size) > FT_MAX_FILE_SIZE) continue;
                if (seen++ < skip) continue;
                if (*count == FT_PAGE_SIZE) { *has_next = true; break; }
                memcpy(rows[*count].name, entry->d_name, strlen(entry->d_name) + 1);
                rows[*count].size = static_cast<uint64_t>(st.st_size);
                ++*count;
            }
        }
        if (dir) {
            IoLock lock(0);
            if (!lock.held || closedir(dir) != 0) error(&s, errno, "list close directory");
        }
        (void)ft_store_end_session(&s);
    }
    if (s.failed) { if (count) *count = 0; if (has_next) *has_next = false; }
    if (code) *code = s.system_errno;
    if (message && message_capacity) snprintf(message, message_capacity, "%s", s.message);
    return !s.failed;
}
