#pragma once
// SPDX-License-Identifier: MIT
#include "file_transfer_types.h"

// read_byte returns 0..255, -1 timeout, -2 cancelled/transport failure.
// All I/O callbacks are synchronous and run ONLY in the worker, never under LVGL.
struct ft_io_t {
    void *context = nullptr;
    int (*read_byte)(void *, uint32_t timeout_ms) = nullptr;
    bool (*write_bytes)(void *, const uint8_t *, size_t) = nullptr;
    int (*read_file)(void *, uint8_t *, size_t) = nullptr;
    bool (*seek_file)(void *, uint64_t) = nullptr;
    bool (*begin_receive)(void *, const char *remote_name, bool use_remote_name,
                          uint64_t size_hint, bool size_known) = nullptr;
    bool (*write_file)(void *, const uint8_t *, size_t) = nullptr;
    bool (*finish_receive)(void *) = nullptr;
    bool (*cancelled)(void *) = nullptr;
    uint64_t (*now_ms)(void *) = nullptr;
    void (*sleep_ms)(void *, uint32_t) = nullptr;
    void (*progress)(void *, uint64_t bytes, uint64_t total, bool total_known,
                     bool estimated, uint32_t retries, const char *message) = nullptr;
    void (*return_byte)(void *, uint8_t) = nullptr; // Preserve first post-protocol terminal byte.
    uint32_t baud_rate = 115200; // Deadline budget; UART is 8N1 (10 bits/byte).
};
struct ft_result_t {
    bool success = false;
    bool clean_end = false; // true only if protocol termination was established.
    bool saved = false;
    uint64_t bytes = 0;
    uint32_t retries = 0;
    const char *message = "Transfer failed";
};
ft_result_t ft_run_plain(const ft_request_t &, ft_io_t &, uint64_t send_size);
ft_result_t ft_run_xymodem(const ft_request_t &, ft_io_t &, uint64_t send_size);
ft_result_t ft_run_zmodem(const ft_request_t &, ft_io_t &, uint64_t send_size);
