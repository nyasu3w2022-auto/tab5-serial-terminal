// SPDX-License-Identifier: BSD-3-Clause
/*
 * Copyright 2001-2022 Georges Menie (www.menie.org)
 * Modified by Thuffir in 2019.
 * Copyright 2026 Tab5 serial terminal contributors.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 * 3. Neither the name of the copyright holder nor the names of its contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 *
 * Source reviewed: https://www.menie.org/georges/embedded/xmodem-gb2019.html
 * Protocol reference: https://techheap.packetizer.com/communications/modems/
 *                    xmodem-ymodem_reference.html
 * This is a new callback-based state machine, not a verbatim upstream import.
 * Menie/Thuffir's packet layout/checking and stop-and-wait approach were the
 * reference; upstream's void storage callbacks, truncation, unbounded flush,
 * modulo duplicate bug and missing YMODEM lifecycle preclude direct reuse.
 * The attribution/license is conservatively retained. CRC is a local bitwise
 * CRC-16/XMODEM implementation (poly 1021, init 0), not an imported crc16 library.
 */
#include "file_transfer_protocol.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
constexpr uint8_t SOH = 1, STX = 2, EOT = 4, ACK = 6;
constexpr uint8_t NAK = 0x15, CAN = 0x18, PAD = 0x1a, CRC_REQUEST = 'C';
constexpr uint32_t POLL_MS = 100, BYTE_MS = 1000, RESPONSE_MS = 3000;
constexpr uint32_t START_MS = 30000, STALL_MS = 120000, GRACE_MS = 3500;
constexpr unsigned MAX_RETRIES = 10;
constexpr int TIMEOUT = -1, IO_ERROR = -2, REMOTE_CANCEL = -3;
constexpr int BAD_FRAME = -4;

uint16_t crc16(const uint8_t *data, size_t size) {
    uint16_t value = 0;
    for (size_t i = 0; i < size; ++i) {
        value ^= static_cast<uint16_t>(data[i]) << 8;
        for (unsigned bit = 0; bit < 8; ++bit)
            value = static_cast<uint16_t>((value << 1) ^ ((value & 0x8000) ? 0x1021 : 0));
    }
    return value;
}

// Validate basename before passing untrusted metadata even for display-only use.
// UTF-8 is accepted only in its shortest, scalar-value encoding.
bool safe_name(const char *name, size_t length) {
    if (length == 0 || length > 128 || (length == 1 && name[0] == '.') ||
        (length == 2 && name[0] == '.' && name[1] == '.')) return false;
    for (size_t i = 0; i < length;) {
        const uint8_t c = static_cast<uint8_t>(name[i++]);
        if (c < 0x20 || c == 0x7f || c == '/' || c == '\\' || c == ':') return false;
        if (c < 0x80) continue;
        unsigned more;
        uint32_t value, minimum;
        if (c >= 0xc2 && c <= 0xdf) { more = 1; value = c & 0x1f; minimum = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { more = 2; value = c & 0x0f; minimum = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { more = 3; value = c & 7; minimum = 0x10000; }
        else return false;
        if (more > length - i) return false;
        while (more--) {
            const uint8_t next = static_cast<uint8_t>(name[i++]);
            if ((next & 0xc0) != 0x80) return false;
            value = (value << 6) | (next & 0x3f);
        }
        if (value < minimum || value > 0x10ffff ||
            (value >= 0xd800 && value <= 0xdfff) ||
            (value >= 0x80 && value <= 0x9f)) return false;
    }
    return true;
}

class Engine {
public:
    Engine(const ft_request_t &request, ft_io_t &callbacks, uint64_t size)
        : req(request), io(callbacks), y(request.protocol == ft_protocol_t::YMODEM),
          total(request.direction == ft_direction_t::SEND ? size : request.expected_size),
          known(request.direction == ft_direction_t::SEND || request.expected_size_known) {}

    ft_result_t run() {
        if (!io.read_byte || !io.write_bytes || !io.now_ms || !io.cancelled ||
            (req.direction == ft_direction_t::SEND && !io.read_file) ||
            (req.direction == ft_direction_t::RECEIVE &&
             (!io.begin_receive || !io.write_file || !io.finish_receive)))
            return fail("Missing X/YMODEM callbacks", false);
        if (known && total > FT_MAX_FILE_SIZE) return fail("File size exceeds limit", false);
        last_advance = now();
        report("Waiting for peer", true);
        if (stopped()) return fail("Transfer cancelled", false);
        return req.direction == ft_direction_t::SEND ? send() : receive();
    }

private:
    const ft_request_t &req;
    ft_io_t &io;
    bool y;
    uint64_t total;
    bool known;
    bool crc = true;
    ft_result_t result;
    // At most two 1K blocks; never allocate in proportion to remote size.
    uint8_t packet[1029] = {};
    uint8_t header[1024] = {};
    size_t block_size = 0, header_size = 0;
    char remote_name[129] = {};
    uint64_t last_advance = 0, last_report = 0;
    const char *status = "Waiting for peer";
    unsigned consecutive = 0;

    uint64_t now() const { return io.now_ms(io.context); }
    uint32_t response_budget() const {
        const uint64_t baud = io.baud_rate ? io.baud_rate : 115200;
        const uint64_t wire_ms = (static_cast<uint64_t>(block_size + 5) * 10000 + baud - 1) / baud;
        // Transport success may only enqueue TX, not drain the physical UART.
        return static_cast<uint32_t>(std::min<uint64_t>(UINT32_MAX, RESPONSE_MS + wire_ms * 2));
    }
    uint64_t frame_budget(size_t size) const {
        const uint64_t baud = io.baud_rate ? io.baud_rate : 115200;
        const uint64_t wire_ms = (static_cast<uint64_t>(size + 5) * 10000 + baud - 1) / baud;
        return std::max<uint64_t>(STALL_MS, wire_ms * 3 + 10000);
    }
    bool stopped() const { return io.cancelled(io.context); }
    void report(const char *message, bool force = false) {
        status = message;
        const uint64_t time = now();
        if (io.progress && (force || time - last_report >= 200)) {
            io.progress(io.context, result.bytes, total, known, false, result.retries, status);
            last_report = time;
        }
    }
    ft_result_t fail(const char *message, bool notify = true) {
        result.success = false;
        result.clean_end = false;
        result.message = message;
        if (notify && io.write_bytes) {
            const uint8_t cancel[] = {CAN, CAN, CAN};
            (void)io.write_bytes(io.context, cancel, sizeof(cancel));
        }
        if (io.now_ms) report(message, true);
        return result;
    }
    ft_result_t done() {
        result.success = true;
        result.clean_end = true;
        result.message = !y && req.direction == ft_direction_t::RECEIVE && !known
            ? "Saved; XMODEM padding may be included" : "Transfer complete";
        report(result.message, true);
        return result;
    }
    bool write(const uint8_t *data, size_t size) {
        return !stopped() && io.write_bytes(io.context, data, size);
    }
    bool control(uint8_t byte) { return write(&byte, 1); }
    bool retry() {
        if (result.retries != UINT32_MAX) ++result.retries;
        ++consecutive;
        report("Retrying", true);
        return consecutive < MAX_RETRIES && now() - last_advance < frame_budget(1024) && !stopped();
    }
    void advanced() {
        consecutive = 0;
        last_advance = now();
        report(crc ? "CRC16 transfer" : "Checksum transfer", true);
    }
    // Every transport read is finite and cancellation is polled at 100ms.
    // The local timeout budget also bounds mocks/drivers with nonadvancing clocks.
    int read(uint32_t timeout) {
        uint32_t budget = timeout;
        const uint64_t start = now();
        while (budget > 0) {
            if (stopped()) return IO_ERROR;
            const uint32_t slice = std::min(budget, POLL_MS);
            const int byte = io.read_byte(io.context, slice);
            if (stopped()) return IO_ERROR;
            report(status);
            if (byte >= 0 && byte <= 255) return byte;
            if (byte != TIMEOUT) return IO_ERROR;
            budget -= slice;
            if (now() - start >= timeout) break;
        }
        return TIMEOUT;
    }
    // CAN is interpreted only outside a frame, and only in a consecutive pair.
    int read_control(uint32_t timeout) {
        const int first = read(timeout);
        if (first != CAN) return first;
        const int second = read(BYTE_MS);
        return second == CAN ? REMOTE_CANCEL : second;
    }
    bool fatal(int byte) const { return byte == IO_ERROR || byte == REMOTE_CANCEL; }
    const char *input_error(int byte) const {
        return byte == REMOTE_CANCEL ? "Peer cancelled transfer" :
               stopped() ? "Transfer cancelled" : "Transport read failed";
    }
    // Read complete packet before interpreting any payload bytes. Complements,
    // integrity and sequence are independent; corrupt sequence never gets ACK.
    int frame(int first) {
        if (first != SOH && first != STX) return first;
        block_size = first == SOH ? 128 : 1024;
        packet[0] = static_cast<uint8_t>(first);
        const size_t length = block_size + (crc ? 5 : 4);
        const uint64_t start = now();
        for (size_t i = 1; i < length; ++i) {
            const int byte = read(BYTE_MS);
            if (byte == IO_ERROR) return byte;
            if (byte == TIMEOUT || now() - start >= frame_budget(block_size)) {
                // Only incomplete frames need draining; full bad CRC frames
                // already consumed their exact boundaries. No unbounded flush.
                for (unsigned n = 0; n < 2048 && now() - start < frame_budget(block_size); ++n) {
                    const int discarded = read(20);
                    if (discarded == IO_ERROR) return IO_ERROR;
                    if (discarded == TIMEOUT) break;
                }
                return BAD_FRAME;
            }
            packet[i] = static_cast<uint8_t>(byte);
        }
        if (static_cast<uint8_t>(packet[1] ^ packet[2]) != 0xff) return BAD_FRAME;
        if (crc) {
            const uint16_t got = static_cast<uint16_t>(packet[block_size + 3] << 8) |
                                 packet[block_size + 4];
            if (crc16(packet + 3, block_size) != got) return BAD_FRAME;
        } else {
            uint8_t sum = 0;
            for (size_t i = 0; i < block_size; ++i) sum = static_cast<uint8_t>(sum + packet[i + 3]);
            if (sum != packet[block_size + 3]) return BAD_FRAME;
        }
        return first;
    }
    void encode(uint8_t sequence, size_t size) {
        block_size = size;
        packet[0] = size == 1024 ? STX : SOH;
        packet[1] = sequence;
        packet[2] = static_cast<uint8_t>(~sequence);
        if (crc) {
            const uint16_t value = crc16(packet + 3, size);
            packet[size + 3] = static_cast<uint8_t>(value >> 8);
            packet[size + 4] = static_cast<uint8_t>(value);
        } else {
            uint8_t sum = 0;
            for (size_t i = 0; i < size; ++i) sum = static_cast<uint8_t>(sum + packet[i + 3]);
            packet[size + 3] = sum;
        }
    }
    bool send_packet() { return write(packet, block_size + (crc ? 5 : 4)); }

    // Each wait has both time and input-count bounds, including continuous noise.
    int await_request(bool allow_checksum) {
        const uint64_t start = now();
        for (unsigned i = 0; i < 4096 && now() - start < START_MS; ++i) {
            const int byte = read_control(RESPONSE_MS);
            if (fatal(byte)) return byte;
            if (byte == CRC_REQUEST || (allow_checksum && byte == NAK)) return byte;
            if (byte == TIMEOUT && !retry()) break;
        }
        return TIMEOUT;
    }
    int await_ack(bool first_data) {
        const uint64_t start = now();
        const uint32_t budget = response_budget();
        for (unsigned noise = 0; noise < 4096 && now() - start < budget; ++noise) {
            const int byte = read_control(budget);
            if (byte == ACK || byte == NAK || byte == TIMEOUT || fatal(byte)) return byte;
            if (byte == CRC_REQUEST && first_data) return NAK;
        }
        return TIMEOUT;
    }
    int transmit_block(bool first_data = false) {
        for (unsigned attempt = 0; attempt < MAX_RETRIES; ++attempt) {
            if (!send_packet()) return IO_ERROR;
            const int response = await_ack(first_data);
            if (response == ACK || fatal(response)) return response;
            if (!retry()) break;
        }
        return TIMEOUT;
    }
    // Lost header ACK or lost post-header C both cause the SAME block 0 to be
    // retransmitted. The receiver recognizes this until data block 1 starts.
    int transmit_header() {
        bool got_request = false;
        for (unsigned attempt = 0; attempt < MAX_RETRIES; ++attempt) {
            if (!send_packet()) return IO_ERROR;
            int response = TIMEOUT;
            const uint64_t ack_start = now();
            for (unsigned n = 0; n < 4096 && now() - ack_start < response_budget(); ++n) {
                response = read_control(response_budget());
                if (response == CRC_REQUEST) { got_request = true; continue; }
                if (response == ACK || response == NAK || response == TIMEOUT || fatal(response)) break;
            }
            if (fatal(response)) return response;
            if (response == ACK) {
                // rb may send C once after the original header, and only ACK
                // duplicate headers. Preserve that C if its preceding ACK was lost.
                if (got_request) return ACK;
                const uint64_t start = now();
                for (unsigned n = 0; n < 4096 && now() - start < RESPONSE_MS; ++n) {
                    const int next = read_control(RESPONSE_MS);
                    if (fatal(next)) return next;
                    if (next == CRC_REQUEST) return ACK;
                    if (next == TIMEOUT || next == NAK) break;
                }
            }
            if (!retry()) break;
        }
        return TIMEOUT;
    }
    int transmit_eot() {
        for (unsigned attempt = 0; attempt < MAX_RETRIES; ++attempt) {
            if (!control(EOT)) return IO_ERROR;
            const int response = await_ack(false);
            if (response == ACK || fatal(response)) return response;
            if (!retry()) break;
        }
        return TIMEOUT;
    }
    ft_result_t send() {
        const int start = await_request(!y);
        if (fatal(start)) return fail(input_error(start));
        if (start == TIMEOUT) return fail("Peer negotiation timed out");
        crc = start == CRC_REQUEST;
        advanced();
        if (!crc && req.block_1k) report("Peer requested checksum; using 128-byte blocks", true);
        if (y) {
            size_t name_length = 0;
            while (name_length < sizeof(req.filename) && req.filename[name_length]) ++name_length;
            if (name_length == sizeof(req.filename) || !safe_name(req.filename, name_length))
                return fail("Unsafe YMODEM filename");
            std::memset(packet + 3, 0, 128);
            std::memcpy(packet + 3, req.filename, name_length);
            const int count = std::snprintf(reinterpret_cast<char *>(packet + 4 + name_length),
                127 - name_length, "%llu", static_cast<unsigned long long>(total));
            if (count < 0 || static_cast<size_t>(count) >= 127 - name_length)
                return fail("YMODEM header exceeds limit");
            encode(0, 128);
            const int reply = transmit_header();
            if (reply != ACK) return fail(fatal(reply) ? input_error(reply) : "YMODEM header timed out");
            advanced();
        }
        uint8_t sequence = 1;
        while (result.bytes < total) {
            const size_t size = req.block_1k && crc ? 1024 : 128;
            const size_t count = static_cast<size_t>(std::min<uint64_t>(size, total - result.bytes));
            std::memset(packet + 3, PAD, size);
            size_t filled = 0;
            while (filled < count) {
                if (stopped()) return fail("Transfer cancelled");
                const int got = io.read_file(io.context, packet + 3 + filled, count - filled);
                if (got <= 0 || static_cast<size_t>(got) > count - filled)
                    return fail("Source file read failed or size changed");
                filled += static_cast<size_t>(got);
            }
            encode(sequence, size);
            const int reply = transmit_block(!y && result.bytes == 0);
            if (reply != ACK) return fail(fatal(reply) ? input_error(reply) : "Data ACK timed out");
            result.bytes += count;
            sequence = static_cast<uint8_t>(sequence + 1);
            advanced();
        }
        // Size obtained at Start must still agree with EOF (including empty files).
        uint8_t extra;
        if (stopped()) return fail("Transfer cancelled");
        if (io.read_file(io.context, &extra, 1) != 0)
            return fail("Source file read failed or size changed");
        int reply = transmit_eot();
        if (reply != ACK) return fail(fatal(reply) ? input_error(reply) : "EOT ACK timed out");
        advanced();
        if (y) {
            // ACK may arrive while C is lost. Repeated EOT makes the receiver
            // re-ACK and resend C without ever re-finalizing the saved file.
            for (unsigned attempt = 0; attempt < MAX_RETRIES; ++attempt) {
                const uint64_t start = now();
                reply = TIMEOUT;
                for (unsigned noise = 0; noise < 4096 && now() - start < RESPONSE_MS; ++noise) {
                    reply = read_control(RESPONSE_MS);
                    if (reply == CRC_REQUEST || reply == TIMEOUT || fatal(reply)) break;
                }
                if (reply == CRC_REQUEST || fatal(reply)) break;
                if (!retry()) { reply = TIMEOUT; break; }
                if (!control(EOT)) { reply = IO_ERROR; break; }
            }
            if (reply != CRC_REQUEST)
                return fail(fatal(reply) ? input_error(reply) : "YMODEM batch request timed out");
            std::memset(packet + 3, 0, 128);
            encode(0, 128);
            reply = transmit_block();
            if (reply != ACK) return fail(fatal(reply) ? input_error(reply) : "YMODEM batch ACK timed out");
        }
        return done();
    }

    bool metadata(bool &empty) {
        const uint8_t *data = packet + 3;
        size_t length = 0;
        while (length < block_size && data[length]) ++length;
        if (length == block_size || length > 128) return false;
        empty = length == 0;
        if (empty) return true;
        if (!safe_name(reinterpret_cast<const char *>(data), length)) return false;
        std::memcpy(remote_name, data, length);
        remote_name[length] = 0;
        size_t at = length + 1;
        if (at >= block_size || data[at] < '0' || data[at] > '9') return false;
        uint64_t size = 0;
        while (at < block_size && data[at] >= '0' && data[at] <= '9') {
            const unsigned digit = data[at++] - '0';
            if (size > (FT_MAX_FILE_SIZE - digit) / 10) return false;
            size = size * 10 + digit;
        }
        if (at == block_size || (data[at] != 0 && data[at] != ' ')) return false;
        total = size;
        known = true;
        return true;
    }
    bool duplicate_header() const {
        return packet[1] == 0 && block_size == header_size &&
               std::memcmp(header, packet + 3, header_size) == 0;
    }
    ft_result_t grace(bool empty_batch) {
        // A fixed deadline is not extended by duplicate traffic. On unknown
        // terminal bytes stop immediately, rather than draining the prompt.
        // Preserve the first non-protocol byte for normal terminal replay.
        const uint64_t start = now();
        uint32_t remaining = GRACE_MS;
        for (unsigned frames = 0; frames < MAX_RETRIES && remaining &&
             now() - start < GRACE_MS; ++frames) {
            const uint32_t wait = std::min(remaining, RESPONSE_MS);
            const uint64_t before = now();
            int byte = read_control(wait);
            const uint64_t elapsed = now() - before;
            remaining -= static_cast<uint32_t>(std::min<uint64_t>(remaining,
                elapsed ? elapsed : (byte == TIMEOUT ? wait : 1)));
            if (fatal(byte)) return fail(input_error(byte));
            if (byte == TIMEOUT) continue;
            if (!empty_batch && byte == EOT) {
                if (!retry() || !control(ACK)) return fail("Final ACK failed");
                continue;
            }
            if (empty_batch && (byte == SOH || byte == STX)) {
                byte = frame(byte);
                if (fatal(byte)) return fail(input_error(byte));
                if (byte == BAD_FRAME) {
                    if (!retry() || !control(NAK)) return fail("Batch retry failed");
                    continue;
                }
                if (packet[1] != 0 || packet[3] != 0)
                    return fail("First file saved; additional file refused");
                if (!retry() || !control(ACK)) return fail("Batch ACK failed");
                continue;
            }
            if (io.return_byte) io.return_byte(io.context, static_cast<uint8_t>(byte));
            break;
        }
        return done();
    }
    ft_result_t receive() {
        if (!y && !io.begin_receive(io.context, "", false, total, known))
            return fail("Cannot create receive file");
        unsigned requests = 0;
        const uint64_t start = now();
        int first = TIMEOUT;
        while (requests < MAX_RETRIES && now() - start < START_MS) {
            crc = y || req.crc_only || requests < 4;
            if (!control(crc ? CRC_REQUEST : NAK)) return fail("Negotiation write failed");
            first = read_control(RESPONSE_MS);
            if (fatal(first)) return fail(input_error(first));
            if (first == SOH || first == STX || (!y && first == EOT)) break;
            ++requests;
            if (!retry()) return fail("Peer negotiation timed out");
        }
        if (first != SOH && first != STX && first != EOT)
            return fail("Peer negotiation timed out");
        advanced();
        if (y) {
            for (;;) {
                const int decoded = frame(first);
                if (fatal(decoded)) return fail(input_error(decoded));
                if (decoded == SOH || decoded == STX) {
                    if (packet[1] != 0) return fail("Expected YMODEM block 0");
                    bool empty = false;
                    if (!metadata(empty)) return fail("Invalid YMODEM filename or required length");
                    if (empty) {
                        if (!control(ACK)) return fail("Batch ACK failed");
                        return grace(true);
                    }
                    std::memcpy(header, packet + 3, block_size);
                    header_size = block_size;
                    if (!io.begin_receive(io.context, remote_name, false, total, true))
                        return fail("Cannot create YMODEM receive file");
                    if (!control(ACK) || !control(CRC_REQUEST)) return fail("Header response failed");
                    advanced();
                    first = TIMEOUT;
                    break;
                }
                if (!retry() || !control(CRC_REQUEST)) return fail("YMODEM header retry limit");
                first = read_control(RESPONSE_MS);
                if (fatal(first)) return fail(input_error(first));
            }
        }
        uint8_t expected = 1;
        bool have_data = false, pending_eot = false;
        for (;;) {
            if (first == TIMEOUT) first = read_control(RESPONSE_MS);
            if (fatal(first)) return fail(input_error(first));
            const int decoded = frame(first);
            first = TIMEOUT;
            if (fatal(decoded)) return fail(input_error(decoded));
            if (decoded == EOT) {
                if (known && result.bytes != total) return fail("Receive size mismatch at EOT");
                if (y && !pending_eot) {
                    pending_eot = true;
                    if (!control(NAK)) return fail("EOT response failed");
                    continue;
                }
                report("Finalizing received file", true);
                if (stopped()) return fail("Transfer cancelled");
                if (!io.finish_receive(io.context)) return fail("Receive sync/close/rename failed");
                result.saved = true;
                if (!control(ACK)) return fail("File saved; final ACK failed");
                advanced();
                if (!y) return grace(false);
                return receive_batch_end();
            }
            if (decoded == SOH || decoded == STX) {
                if (y && !have_data && duplicate_header()) {
                    if (!retry() || !control(ACK) || !control(CRC_REQUEST))
                        return fail("YMODEM header duplicate retry limit");
                    continue;
                }
                if (have_data && packet[1] == static_cast<uint8_t>(expected - 1)) {
                    if (!retry() || !control(ACK)) return fail("Duplicate data retry limit");
                    continue;
                }
                if (packet[1] != expected) return fail("Unexpected data block number");
                if (pending_eot || (known && result.bytes == total))
                    return fail("Receive size mismatch: extra data block");
                const size_t count = known
                    ? static_cast<size_t>(std::min<uint64_t>(block_size, total - result.bytes)) : block_size;
                if (result.bytes > FT_MAX_FILE_SIZE - count) return fail("Receive exceeds file size limit");
                if (stopped()) return fail("Transfer cancelled");
                if (!io.write_file(io.context, packet + 3, count)) return fail("Receive file write failed");
                result.bytes += count;
                have_data = true;
                expected = static_cast<uint8_t>(expected + 1);
                if (!control(ACK)) return fail("Data ACK write failed");
                advanced();
                continue;
            }
            if (!retry()) return fail("Receive retry/no-progress limit");
            const uint8_t request = y && !have_data && !pending_eot ? CRC_REQUEST : NAK;
            if (!control(request)) return fail("Receive retry response failed");
        }
    }
    ft_result_t receive_batch_end() {
        if (!control(CRC_REQUEST)) return fail("File saved; batch request failed");
        for (unsigned attempt = 0; attempt < MAX_RETRIES; ++attempt) {
            const int byte = read_control(RESPONSE_MS);
            if (fatal(byte)) return fail(input_error(byte));
            const int decoded = frame(byte);
            if (fatal(decoded)) return fail(input_error(decoded));
            if (decoded == EOT) {
                if (!retry() || !control(ACK) || !control(CRC_REQUEST))
                    return fail("File saved; EOT retry limit");
                continue;
            }
            if (decoded == SOH || decoded == STX) {
                if (packet[1] != 0 || packet[3] != 0)
                    return fail("First file saved; additional file refused");
                if (!control(ACK)) return fail("File saved; batch ACK failed");
                advanced();
                return grace(true);
            }
            if (!retry() || !control(CRC_REQUEST)) return fail("File saved; batch end unconfirmed");
        }
        return fail("File saved; batch end unconfirmed");
    }
};
} // namespace

ft_result_t ft_run_xymodem(const ft_request_t &request, ft_io_t &io, uint64_t send_size) {
    if (request.protocol != ft_protocol_t::XMODEM && request.protocol != ft_protocol_t::YMODEM) {
        ft_result_t result;
        result.message = "Invalid X/YMODEM protocol";
        return result;
    }
    return Engine(request, io, send_size).run();
}
