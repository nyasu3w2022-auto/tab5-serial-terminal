// SPDX-License-Identifier: MIT
// POSIX-only lrzsz interoperability helper; not part of firmware.
#include "../main/file_transfer_protocol.h"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace {
struct Peer {
    int file = -1;
    std::string final_path, temporary_path;
    uint64_t size = 0;
    unsigned begins = 0, finishes = 0;
    bool fail_write = false, fail_finish = false;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};
int read_byte(void *, uint32_t ms) {
    pollfd p{STDIN_FILENO, POLLIN, 0};
    int rc;
    do { rc = poll(&p, 1, static_cast<int>(ms)); } while (rc < 0 && errno == EINTR);
    if (rc == 0) return -1;
    if (rc < 0 || !(p.revents & POLLIN)) return -2;
    uint8_t b;
    ssize_t n;
    do { n = read(STDIN_FILENO, &b, 1); } while (n < 0 && errno == EINTR);
    return n == 1 ? b : -2;
}
bool write_bytes(void *, const uint8_t *data, size_t size) {
    size_t at = 0;
    while (at < size) {
        pollfd p{STDOUT_FILENO, POLLOUT, 0};
        int rc;
        do { rc = poll(&p, 1, 1000); } while (rc < 0 && errno == EINTR);
        if (rc <= 0 || !(p.revents & POLLOUT)) return false;
        const ssize_t n = write(STDOUT_FILENO, data + at, size - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += static_cast<size_t>(n);
    }
    return true;
}
} // namespace
int main(int argc, char **argv) {
    if (argc < 6) {
        std::fprintf(stderr, "Usage: peer x|y send|receive 128|1024 crc|compat path [expected-size]\n");
        return 2;
    }
    Peer peer;
    ft_request_t req;
    req.protocol = std::strcmp(argv[1], "y") == 0 ? ft_protocol_t::YMODEM : ft_protocol_t::XMODEM;
    req.direction = std::strcmp(argv[2], "send") == 0 ? ft_direction_t::SEND : ft_direction_t::RECEIVE;
    req.block_1k = std::strcmp(argv[3], "1024") == 0;
    req.crc_only = std::strcmp(argv[4], "crc") == 0;
    peer.final_path = argv[5];
    peer.temporary_path = peer.final_path + ".tmp";
    if (argc > 6) { req.expected_size_known = true; req.expected_size = std::strtoull(argv[6], nullptr, 10); }
    peer.fail_write = std::getenv("XY_FAIL_WRITE") != nullptr;
    peer.fail_finish = std::getenv("XY_FAIL_FINISH") != nullptr;
    if (req.direction == ft_direction_t::SEND) {
        peer.file = open(argv[5], O_RDONLY);
        struct stat st{};
        if (peer.file < 0 || fstat(peer.file, &st) || st.st_size < 0) return 2;
        peer.size = static_cast<uint64_t>(st.st_size);
        const char *base = std::strrchr(argv[5], '/');
        base = base ? base + 1 : argv[5];
        if (std::strlen(base) >= sizeof(req.filename)) return 2;
        std::strcpy(req.filename, base);
    }
    ft_io_t io;
    io.context = &peer;
    io.read_byte = read_byte;
    io.write_bytes = write_bytes;
    io.cancelled = [](void *) { return false; };
    io.now_ms = [](void *p) {
        const auto &v = *static_cast<Peer *>(p);
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - v.start).count());
    };
    io.sleep_ms = [](void *, uint32_t ms) { usleep(ms * 1000); };
    io.read_file = [](void *p, uint8_t *data, size_t size) {
        ssize_t n;
        do { n = read(static_cast<Peer *>(p)->file, data, size); } while (n < 0 && errno == EINTR);
        return static_cast<int>(n);
    };
    io.seek_file = [](void *p, uint64_t at) {
        return lseek(static_cast<Peer *>(p)->file, static_cast<off_t>(at), SEEK_SET) >= 0;
    };
    io.begin_receive = [](void *p, const char *name, bool use, uint64_t size, bool known) {
        auto &v = *static_cast<Peer *>(p);
        ++v.begins;
        std::fprintf(stderr, "begin name=%s use=%d size=%llu known=%d\n", name, use,
            static_cast<unsigned long long>(size), known);
        if (v.file >= 0) return false;
        v.file = open(v.temporary_path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        return v.file >= 0;
    };
    io.write_file = [](void *p, const uint8_t *data, size_t size) {
        auto &v = *static_cast<Peer *>(p);
        if (v.fail_write) return false;
        size_t at = 0;
        while (at < size) {
            const ssize_t n = write(v.file, data + at, size - at);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            at += static_cast<size_t>(n);
        }
        return true;
    };
    io.finish_receive = [](void *p) {
        auto &v = *static_cast<Peer *>(p);
        ++v.finishes;
        if (v.fail_finish || fsync(v.file) < 0) return false;
        const int fd = v.file;
        v.file = -1;
        if (close(fd) < 0) return false;
        // Dedicated test folders ensure no replacement; firmware uses SD-session checks.
        struct stat st{};
        if (stat(v.final_path.c_str(), &st) == 0) return false;
        return rename(v.temporary_path.c_str(), v.final_path.c_str()) == 0;
    };
    io.progress = [](void *, uint64_t, uint64_t, bool, bool, uint32_t, const char *) {};
    const auto result = ft_run_xymodem(req, io, peer.size);
    if (peer.file >= 0) close(peer.file);
    std::fprintf(stderr, "RESULT success=%d clean=%d saved=%d bytes=%llu retries=%u begin=%u finish=%u message=%s\n",
        result.success, result.clean_end, result.saved, static_cast<unsigned long long>(result.bytes),
        result.retries, peer.begins, peer.finishes, result.message);
    return result.success ? 0 : 1;
}
