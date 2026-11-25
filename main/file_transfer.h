#pragma once
// SPDX-License-Identifier: MIT
#include "file_transfer_types.h"

// Main task is the ONLY consumer of the shared transport RX ring.
bool file_transfer_init();
bool file_transfer_start(const ft_request_t &request);
void file_transfer_cancel();
bool file_transfer_owns_serial();
bool file_transfer_is_busy();
bool file_transfer_in_recovery();
void file_transfer_confirm_peer_stopped();
void file_transfer_get_snapshot(ft_snapshot_t *snapshot);
// Input routed by main while transfer owns the serial stream. Nonblocking.
void file_transfer_feed_rx(const uint8_t *data, size_t length);
// Terminal-mode auto detector: returns bytes consumed; remaining input belongs
// to a newly started transfer. Uses emit callback to replay non-matching bytes.
size_t file_transfer_auto_feed(const uint8_t *data, size_t length, bool eligible,
                              void (*emit)(const uint8_t *, size_t));
void file_transfer_service(void (*emit)(const uint8_t *, size_t));
bool file_transfer_get_auto_receive();
void file_transfer_set_auto_receive(bool enabled);
// Worker-serviced page listing, no SD access under UI/LVGL locks.
void file_transfer_request_page(size_t page);
bool file_transfer_take_page(ft_file_t *files, size_t *count, bool *has_next,
                             size_t *page, char *error, size_t error_capacity);
