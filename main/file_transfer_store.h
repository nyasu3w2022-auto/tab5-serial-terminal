#pragma once
// SPDX-License-Identifier: MIT
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "file_transfer_types.h"

constexpr const char *FT_STORE_DIRECTORY = "/sd/TAB5-XFR";
constexpr const char *FT_STORE_TEMP_DIRECTORY = "/sd/TAB5-XFR/RX-TEMP";
// Single-worker-owned state. Initialize with ft_store_init before first use.
// Diagnostic/name fields survive close/end_session, including retained partials.
struct ft_store_t {
    int fd = -1;
    bool session_active = false;
    bool logger_suspended = false;
    bool receiving = false;
    bool saved = false;
    bool failed = false;
    uint64_t size = 0;
    uint64_t position = 0;
    uint64_t bytes_since_sync = 0;
    uint32_t last_sync_ms = 0;
    uint64_t allocation_unit = 0;
    char final_name[64] = {};
    char temporary_path[128] = {};
    char original_name[128] = {};
    int system_errno = 0;
    char message[192] = {};
};
void ft_store_init(ft_store_t *store);
// Acquires a logical SD lease, rejects concurrent dictionary/transfers, drains
// and suspends the logger without changing persistent enable/NVS settings.
// No SD mutex is held while waiting for the logger or serial traffic.
bool ft_store_begin_session(ft_store_t *store, uint32_t timeout_ms = 3000);
bool ft_store_open_send(ft_store_t *store, const char *basename);
// X/Y use DOWN0001..9999.BIN. Z requires a validated UTF-8 remote basename.
// size_hint is capacity estimation, NOT an enforced receive length.
bool ft_store_begin_receive(ft_store_t *store, ft_protocol_t protocol,
                            const char *remote_name, bool size_hint_known,
                            uint64_t size_hint);
// read: >=0 byte count (0 EOF), -1 error. write is all-or-error: false even
// after a short write; position records actual bytes; never ACK false.
ssize_t ft_store_read(ft_store_t *store, void *buffer, size_t length);
bool ft_store_seek(ft_store_t *store, uint64_t position);
bool ft_store_write(ft_store_t *store, const void *buffer, size_t length);
// Receive: fsync, close, non-overwrite recheck, rename; true only if saved.
bool ft_store_finish(ft_store_t *store);
// Abort/cleanup never deletes a partial. close/end preserve first failure.
bool ft_store_close(ft_store_t *store);
// Closes all files, releases lease, invalidates mount after media errors,
// then resumes logger. Must be called for every successful begin_session.
bool ft_store_end_session(ft_store_t *store);
// Zero-based 5-row page, root regular files only, excludes RX-TEMP directory.
// A transient lease/drain is completely released and directory closed before
// return. No directory or logger suspension survives a UI wait.
bool ft_store_list_page(size_t page, ft_file_t rows[FT_PAGE_SIZE], size_t *count,
                        bool *has_next, int *system_errno = nullptr,
                        char *message = nullptr, size_t message_capacity = 0);
