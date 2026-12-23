#pragma once
// SPDX-License-Identifier: MIT
#include <stddef.h>
#include <stdint.h>

enum class ft_protocol_t : uint8_t { PLAIN, XMODEM, YMODEM, ZMODEM };
enum class ft_direction_t : uint8_t { SEND, RECEIVE };
enum class ft_phase_t : uint8_t { IDLE, PREPARING, WAITING, TRANSFERRING, SAVING, RECOVERY, COMPLETE, FAILED };
constexpr uint64_t FT_MAX_FILE_SIZE = 2147483647ULL;
constexpr size_t FT_PAGE_SIZE = 5;
struct ft_request_t {
    ft_direction_t direction = ft_direction_t::SEND;
    ft_protocol_t protocol = ft_protocol_t::ZMODEM;
    char filename[64] = {};
    bool block_1k = false;
    bool crc_only = false;
    bool expected_size_known = false;
    uint64_t expected_size = 0;
    uint32_t plain_bytes_per_second = 0;
};
struct ft_file_t { char name[64] = {}; uint64_t size = 0; };
struct ft_snapshot_t {
    ft_phase_t phase = ft_phase_t::IDLE;
    ft_protocol_t protocol = ft_protocol_t::ZMODEM;
    ft_direction_t direction = ft_direction_t::SEND;
    uint64_t transferred = 0;
    uint64_t total = 0;
    uint32_t retries = 0;
    uint32_t elapsed_ms = 0;
    bool total_known = false;
    bool total_estimate = false;
    bool saved = false;
    bool busy = false;
    bool recovery = false;
    bool auto_receive = false;
    char original_name[128] = {};
    char final_name[64] = {};
    char temporary_path[128] = {};
    char message[192] = {};
};
const char *ft_protocol_name(ft_protocol_t protocol);
