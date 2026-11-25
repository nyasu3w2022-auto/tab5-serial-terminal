// SPDX-License-Identifier: MIT
#include "file_transfer_protocol.h"
#include <algorithm>

const char *ft_protocol_name(ft_protocol_t protocol)
{
    switch (protocol) {
    case ft_protocol_t::PLAIN: return "Plain";
    case ft_protocol_t::XMODEM: return "XMODEM";
    case ft_protocol_t::YMODEM: return "YMODEM";
    case ft_protocol_t::ZMODEM: return "ZMODEM";
    }
    return "Unknown";
}

ft_result_t ft_run_plain(const ft_request_t &request, ft_io_t &io, uint64_t send_size)
{
    ft_result_t result;
    if (request.direction != ft_direction_t::SEND || send_size > FT_MAX_FILE_SIZE) {
        result.message = "Plain is send-only";
        return result;
    }
    const uint64_t started = io.now_ms(io.context);
    uint8_t data[64];
    while (result.bytes < send_size) {
        if (io.cancelled(io.context)) { result.message = "Cancelled; peer save unconfirmed"; return result; }
        const size_t wanted = (size_t)std::min<uint64_t>(sizeof(data), send_size - result.bytes);
        const int n = io.read_file(io.context, data, wanted);
        if (n <= 0 || (size_t)n > wanted) { result.message = "SD read failed or source changed"; return result; }
        if (!io.write_bytes(io.context, data, (size_t)n)) {
            result.message = "TX failed; partial delivery possible (not retried)";
            return result;
        }
        result.bytes += (size_t)n;
        if (io.progress) io.progress(io.context, result.bytes, send_size, true, false, 0,
                                     "Sending raw bytes; peer save unconfirmed");
        if (request.plain_bytes_per_second) {
            const uint64_t due = started + result.bytes * 1000ULL / request.plain_bytes_per_second;
            while (io.now_ms(io.context) < due) {
                if (io.cancelled(io.context)) { result.message = "Cancelled; peer save unconfirmed"; return result; }
                const uint64_t left = due - io.now_ms(io.context);
                if (left > 0) io.sleep_ms(io.context, (uint32_t)std::min<uint64_t>(left, 20));
            }
        }
    }
    result.success = true;
    result.clean_end = true; // No receive-side protocol; coordinator discards raw echoes.
    result.message = "Bytes sent; peer save unconfirmed";
    return result;
}
