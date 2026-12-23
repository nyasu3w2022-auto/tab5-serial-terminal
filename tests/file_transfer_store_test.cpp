// SPDX-License-Identifier: MIT
#include "main/file_transfer_store.h"
#include "main/sd_dictionary.h"
#include "main/sd_serial_log.h"
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include <set>
#include <fcntl.h>
#include <unistd.h>

static int lock_depth = 0;
static const void *lease = nullptr;
static bool suspended = false, drain_ok = true;
static uint64_t free_bytes = 128ULL * 1024 * 1024;
static uint64_t cluster = 32768;
static std::set<int> fds;
static unsigned unmounts = 0;
static int fail_write = 0, fail_sync = 0, fail_close = 0, fail_rename = 0;
static bool short_write = false;
bool sd_dictionary_lock(uint32_t) { ++lock_depth; return true; }
void sd_dictionary_unlock() { assert(lock_depth > 0); --lock_depth; }
bool sd_dictionary_acquire_session(const void *p, uint32_t) { if (lease) return false; lease = p; return true; }
void sd_dictionary_release_session(const void *p) { assert(fds.empty()); if (lease == p) lease = nullptr; }
bool sd_dictionary_session_owned_by(const void *p) { return lease == p; }
esp_err_t sd_dictionary_mount_locked() { assert(lock_depth > 0); return ESP_OK; }
void sd_dictionary_unmount_locked() { assert(lock_depth > 0); assert(!lease); ++unmounts; }
esp_err_t sd_dictionary_get_allocation_unit(uint64_t *out) { assert(lock_depth > 0); *out = cluster; return ESP_OK; }
esp_err_t sd_dictionary_get_space_info(uint64_t *total, uint64_t *free) { assert(lock_depth > 0); *total = 1024ULL * 1024 * 1024; *free = free_bytes; return ESP_OK; }
bool sd_serial_log_drain_and_suspend_for_transfer(uint32_t) { assert(lock_depth == 0); assert(lease); suspended = true; return drain_ok; }
void sd_serial_log_resume_after_transfer() { assert(!lease); assert(fds.empty()); assert(lock_depth == 0); suspended = false; }
extern "C" ssize_t __real_write(int, const void *, size_t);
extern "C" int __real_fsync(int);
extern "C" int __real_close(int);
extern "C" int __real_rename(const char *, const char *);
extern "C" int __real_open(const char *, int, ...);
extern "C" int __wrap_open(const char *path, int flags, mode_t mode) {
    assert(lock_depth > 0); assert(suspended);
    const int fd = __real_open(path, flags, mode);
    if (fd >= 0) fds.insert(fd);
    if (flags & O_CREAT) assert((flags & O_EXCL) && (flags & O_WRONLY));
    return fd;
}
extern "C" ssize_t __wrap_write(int fd, const void *p, size_t n) {
    assert(lock_depth > 0);
    if (fail_write) { errno = fail_write; return -1; }
    return __real_write(fd, p, short_write ? n / 2 : n);
}
extern "C" int __wrap_fsync(int fd) { assert(lock_depth > 0); if (fail_sync) { errno = fail_sync; return -1; } return __real_fsync(fd); }
extern "C" int __wrap_close(int fd) {
    assert(lock_depth > 0); fds.erase(fd);
    const int result = __real_close(fd);
    if (fail_close) { errno = fail_close; return -1; } return result;
}
extern "C" int __wrap_rename(const char *a, const char *b) { assert(lock_depth > 0); assert(fds.empty()); if (fail_rename) { errno = fail_rename; return -1; } return __real_rename(a, b); }
static void create(const std::string &name, const std::string &value = "x") { std::ofstream(std::string(FT_STORE_DIRECTORY) + "/" + name, std::ios::binary) << value; }
static void start_rx(ft_store_t &s, const char *name, ft_protocol_t protocol = ft_protocol_t::ZMODEM) {
    ft_store_init(&s); assert(ft_store_begin_session(&s));
    assert(ft_store_begin_receive(&s, protocol, name, false, 0));
}
static bool retained(const ft_store_t &s) { return std::filesystem::exists(s.temporary_path); }
int main()
{
    // The test only touches a private temporary directory through a temporary
    // /sd symlink. Refuse to run if /sd already exists, never remove user data.
    assert(!std::filesystem::exists("/sd"));
    char root[] = "/tmp/tab5-ft-store-XXXXXX"; assert(mkdtemp(root));
    std::filesystem::create_directory_symlink(root, "/sd");
    std::filesystem::create_directories(FT_STORE_DIRECTORY);
    ft_store_t s, second;
    drain_ok = false; assert(!ft_store_begin_session(&s)); assert(!lease && !suspended);
    assert(!ft_store_end_session(&s)); assert(!lease && !suspended); assert(unmounts == 0);
    drain_ok = true;
    assert(ft_store_begin_session(&s)); assert(!ft_store_begin_session(&second));
    (void)ft_store_end_session(&second); assert(lease == &s && suspended);
    assert(ft_store_end_session(&s)); assert(ft_store_end_session(&s));
    create("HELLO.BIN", std::string("\0\xff\x1a", 3));
    assert(ft_store_begin_session(&s)); assert(ft_store_open_send(&s, "HELLO.BIN"));
    assert(s.size == 3); unsigned char b[5] = {}; assert(ft_store_read(&s, b, 5) == 3);
    assert(b[0] == 0 && b[1] == 255 && b[2] == 26); assert(ft_store_read(&s, b, 1) == 0);
    assert(ft_store_seek(&s, 1)); assert(ft_store_read(&s, b, 1) == 1 && b[0] == 255);
    assert(ft_store_end_session(&s));
    create("TOOBIG.BIN");
    assert(truncate((std::string(FT_STORE_DIRECTORY) + "/TOOBIG.BIN").c_str(), FT_MAX_FILE_SIZE + 1) == 0);
    assert(ft_store_begin_session(&s)); assert(!ft_store_open_send(&s, "TOOBIG.BIN"));
    assert(s.system_errno == EFBIG); (void)ft_store_end_session(&s);
    std::filesystem::remove(std::string(FT_STORE_DIRECTORY) + "/TOOBIG.BIN");
    std::filesystem::create_directory(std::string(FT_STORE_DIRECTORY) + "/SUBDIR");
    assert(ft_store_begin_session(&s)); assert(!ft_store_open_send(&s, "SUBDIR")); (void)ft_store_end_session(&s);
    assert(ft_store_begin_session(&s)); assert(!ft_store_open_send(&s, "../HELLO.BIN")); (void)ft_store_end_session(&s);
    create("firmware.bin", "old");
    start_rx(s, "firmware_2026.bin"); assert(!strcmp(s.final_name, "FIRMWA01.BIN"));
    assert(ft_store_write(&s, "abcdef", 6)); assert(ft_store_finish(&s)); assert(s.saved && !retained(s));
    assert(ft_store_end_session(&s));
    start_rx(s, "RX-TEMP"); assert(!strcmp(s.final_name, "RX-TEM01")); (void)ft_store_end_session(&s); assert(retained(s));
    const std::string previous = s.temporary_path;
    start_rx(s, "next.tmp"); assert(previous != s.temporary_path); (void)ft_store_end_session(&s);
    assert(ft_store_begin_session(&s));
    assert(ft_store_begin_receive(&s, ft_protocol_t::ZMODEM, "estimate.bin", true, 1));
    assert(ft_store_write(&s, "longer than the estimate", 24)); // hint is not length limit
    assert(ft_store_finish(&s) && s.size == 24); assert(ft_store_end_session(&s));
    create("down0001.bin"); std::filesystem::create_directory(std::string(FT_STORE_DIRECTORY) + "/DOWN0002.BIN");
    start_rx(s, "remote.bin", ft_protocol_t::YMODEM); assert(!strcmp(s.final_name, "DOWN0003.BIN")); (void)ft_store_end_session(&s);
    start_rx(s, "short.bin"); short_write = true; assert(!ft_store_write(&s, "abcdef", 6)); short_write = false;
    assert(s.position == 3 && s.system_errno == ENOSPC); assert(!ft_store_finish(&s)); (void)ft_store_end_session(&s); assert(retained(s) && !s.saved);
    for (int code : {EIO, EROFS, ENOSPC}) {
        start_rx(s, "bad.bin"); fail_write = code; assert(!ft_store_write(&s, "abc", 3)); fail_write = 0;
        assert(s.system_errno == code); (void)ft_store_end_session(&s); assert(retained(s));
    }
    start_rx(s, "sync.bin"); assert(ft_store_write(&s, "abc", 3)); fail_sync = EIO;
    assert(!ft_store_finish(&s)); fail_sync = 0; assert(s.fd == -1); (void)ft_store_end_session(&s); assert(retained(s));
    start_rx(s, "close.bin"); fail_close = EIO; assert(!ft_store_finish(&s)); fail_close = 0;
    (void)ft_store_end_session(&s); assert(retained(s) && !s.saved);
    start_rx(s, "rename.bin"); fail_rename = EROFS; assert(!ft_store_finish(&s)); fail_rename = 0;
    (void)ft_store_end_session(&s); assert(retained(s) && !s.saved && s.system_errno == EROFS);
    start_rx(s, "race.bin"); create("race.BIN", "existing"); assert(!ft_store_finish(&s));
    (void)ft_store_end_session(&s); assert(retained(s) && s.system_errno == EEXIST);
    start_rx(s, "huge.bin"); s.position = FT_MAX_FILE_SIZE;
    assert(!ft_store_write(&s, "x", 1)); assert(s.system_errno == EFBIG); (void)ft_store_end_session(&s);
    free_bytes = 2ULL * 1024 * 1024 + cluster - 1;
    assert(ft_store_begin_session(&s)); assert(!ft_store_begin_receive(&s, ft_protocol_t::ZMODEM, "low.bin", true, 1));
    assert(s.system_errno == ENOSPC && s.fd < 0); (void)ft_store_end_session(&s);
    free_bytes = 128ULL * 1024 * 1024;
    start_rx(s, "grow.bin"); free_bytes = 2ULL * 1024 * 1024;
    assert(!ft_store_write(&s, "x", 1)); (void)ft_store_end_session(&s); assert(retained(s)); free_bytes = 128ULL * 1024 * 1024;
    create("ABCD.BIN");
    for (unsigned i = 1; i <= 99; ++i) { char n[13]; snprintf(n, sizeof(n), "ABCD%02u.BIN", i); create(n); }
    assert(ft_store_begin_session(&s)); assert(!ft_store_begin_receive(&s, ft_protocol_t::ZMODEM, "abcd.bin", false, 0));
    assert(strstr(s.message, "NAME FULL")); (void)ft_store_end_session(&s);
    ft_file_t rows[FT_PAGE_SIZE]; size_t count = 0; bool more = false; int code = -1;
    assert(ft_store_list_page(0, rows, &count, &more, &code)); assert(count == 5 && more && code == 0);
    assert(!lease && !suspended && fds.empty());
    for (size_t i = 0; i < count; ++i) assert(strcmp(rows[i].name, "RX-TEMP") && strcmp(rows[i].name, "SUBDIR"));
    assert(ft_store_list_page(10000, rows, &count, &more)); assert(count == 0 && !more);
    assert(!ft_store_list_page(SIZE_MAX, rows, &count, &more));
    std::filesystem::remove("/sd"); std::filesystem::remove_all(root);
    puts("file_transfer_store_test: PASS");
}
