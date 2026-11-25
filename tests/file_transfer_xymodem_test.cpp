// SPDX-License-Identifier: MIT
// Standalone C++17 scripted test; no ESP-IDF dependencies.
#include "../main/file_transfer_protocol.h"

#include <algorithm>
#include <cassert>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr uint8_t SOH = 1, STX = 2, EOT = 4, ACK = 6, NAK = 0x15, CAN = 0x18;
uint16_t crc(const uint8_t *data, size_t count) {
    uint16_t v = 0;
    for (size_t n = 0; n < count; ++n) {
        v ^= static_cast<uint16_t>(data[n]) << 8;
        for (unsigned b = 0; b < 8; ++b)
            v = static_cast<uint16_t>((v & 0x8000) ? (v << 1) ^ 0x1021 : v << 1);
    }
    return v;
}
std::vector<uint8_t> frame(uint8_t seq, const std::vector<uint8_t> &data,
                           size_t size = 128, bool checksum = false) {
    assert(size == 128 || size == 1024);
    std::vector<uint8_t> out(size + (checksum ? 4 : 5), 0x1a);
    out[0] = size == 128 ? SOH : STX;
    out[1] = seq;
    out[2] = static_cast<uint8_t>(~seq);
    std::copy_n(data.begin(), std::min(size, data.size()), out.begin() + 3);
    if (checksum) {
        uint8_t sum = 0;
        for (size_t i = 3; i < size + 3; ++i) sum = static_cast<uint8_t>(sum + out[i]);
        out[size + 3] = sum;
    } else {
        const uint16_t v = crc(out.data() + 3, size);
        out[size + 3] = static_cast<uint8_t>(v >> 8);
        out[size + 4] = static_cast<uint8_t>(v);
    }
    return out;
}
std::vector<uint8_t> header(const std::string &name, const std::string &length,
                            size_t size = 128) {
    std::vector<uint8_t> data(size, 0);
    assert(name.size() + length.size() + 2 <= size);
    std::copy(name.begin(), name.end(), data.begin());
    std::copy(length.begin(), length.end(), data.begin() + name.size() + 1);
    return frame(0, data, size);
}
std::vector<uint8_t> binary(size_t size) {
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; ++i) data[i] = static_cast<uint8_t>(i);
    if (size) data.back() = 0x1a;
    return data;
}
struct Mock {
    struct Event { uint64_t at; int byte; };
    std::deque<Event> input;
    std::vector<std::vector<uint8_t>> output;
    std::vector<uint8_t> source, saved, returned;
    size_t offset = 0, writes = 0, begins = 0, finishes = 0, reports = 0;
    uint64_t clock = 0, cursor = 0, announced_size = 0;
    bool fail_write = false, fail_finish = false, fail_begin = false;
    bool use_remote = true, announced_known = false, cancel = false;
    bool fail_transport_write = false;
    uint64_t cancel_at = UINT64_MAX;
    std::string name;
    std::function<void(Mock &, const std::vector<uint8_t> &)> on_write;
    void wait(uint64_t ms) { cursor = std::max(cursor, clock) + ms; }
    void push(int b) { input.push_back({std::max(cursor, clock), b}); }
    void push(const std::vector<uint8_t> &data) { for (const auto b : data) push(b); }
    size_t controls(uint8_t b) const {
        return static_cast<size_t>(std::count_if(output.begin(), output.end(), [b](const auto &v) {
            return v.size() == 1 && v[0] == b;
        }));
    }
    bool cancelled_on_wire() const {
        return std::any_of(output.begin(), output.end(), [](const auto &v) {
            return v.size() >= 2 && v[0] == CAN && v[1] == CAN;
        });
    }
    ft_io_t io() {
        ft_io_t callbacks;
        callbacks.context = this;
        callbacks.return_byte = [](void *p, uint8_t b) { static_cast<Mock *>(p)->returned.push_back(b); };
        callbacks.read_byte = [](void *p, uint32_t ms) {
            auto &m = *static_cast<Mock *>(p);
            assert(ms > 0 && ms <= 100);
            if (!m.input.empty() && m.input.front().at <= m.clock + ms) {
                m.clock = std::max(m.clock, m.input.front().at);
                const int b = m.input.front().byte;
                m.input.pop_front();
                return b;
            }
            m.clock += ms;
            return -1;
        };
        callbacks.write_bytes = [](void *p, const uint8_t *d, size_t n) {
            auto &m = *static_cast<Mock *>(p);
            assert(n <= 1029);
            m.output.emplace_back(d, d + n);
            if (m.on_write) m.on_write(m, m.output.back());
            return !m.fail_transport_write;
        };
        callbacks.read_file = [](void *p, uint8_t *d, size_t n) {
            auto &m = *static_cast<Mock *>(p);
            // Force short successful reads; the engine must assemble full data.
            const size_t count = std::min({n, m.source.size() - m.offset, size_t(17)});
            std::copy_n(m.source.begin() + m.offset, count, d);
            m.offset += count;
            return static_cast<int>(count);
        };
        callbacks.begin_receive = [](void *p, const char *name, bool use, uint64_t size, bool known) {
            auto &m = *static_cast<Mock *>(p);
            ++m.begins;
            m.name = name;
            m.use_remote = use;
            m.announced_size = size;
            m.announced_known = known;
            return !m.fail_begin;
        };
        callbacks.write_file = [](void *p, const uint8_t *d, size_t n) {
            auto &m = *static_cast<Mock *>(p);
            ++m.writes;
            if (m.fail_write) return false;
            m.saved.insert(m.saved.end(), d, d + n);
            return true;
        };
        callbacks.finish_receive = [](void *p) {
            auto &m = *static_cast<Mock *>(p);
            ++m.finishes;
            return !m.fail_finish;
        };
        callbacks.cancelled = [](void *p) {
            const auto &m = *static_cast<Mock *>(p);
            return m.cancel || m.clock >= m.cancel_at;
        };
        callbacks.now_ms = [](void *p) { return static_cast<Mock *>(p)->clock; };
        callbacks.sleep_ms = [](void *p, uint32_t ms) { static_cast<Mock *>(p)->clock += ms; };
        callbacks.progress = [](void *p, uint64_t, uint64_t, bool, bool estimated, uint32_t, const char *) {
            assert(!estimated);
            ++static_cast<Mock *>(p)->reports;
        };
        return callbacks;
    }
};
ft_request_t request(bool y = false, bool send = false) {
    ft_request_t req;
    req.protocol = y ? ft_protocol_t::YMODEM : ft_protocol_t::XMODEM;
    req.direction = send ? ft_direction_t::SEND : ft_direction_t::RECEIVE;
    std::strcpy(req.filename, "INPUT.BIN");
    return req;
}
ft_result_t run(Mock &m, ft_request_t req = request(), uint64_t size = 0) {
    auto io = m.io();
    return ft_run_xymodem(req, io, size);
}
void successful_receive(const ft_result_t &r, const Mock &m, size_t size) {
    if (!r.success || !r.clean_end || !r.saved || r.bytes != size)
        std::cerr << "Receive failure: " << r.message << " bytes=" << r.bytes
                  << " expected=" << size << " clock=" << m.clock << '\n';
    assert(r.success && r.clean_end && r.saved && r.bytes == size);
    assert(m.saved.size() == size && m.finishes == 1 && m.reports > 0);
}
void x_receive_cases() {
    assert(crc(reinterpret_cast<const uint8_t *>("123456789"), 9) == 0x31c3);
    for (const size_t n : {size_t(0), size_t(1), size_t(127), size_t(128), size_t(129),
                           size_t(1023), size_t(1024), size_t(1025)}) {
        for (const bool large : {false, true}) {
            Mock m;
            const auto data = binary(n);
            const size_t bs = large ? 1024 : 128;
            uint8_t seq = 1;
            for (size_t at = 0; at < n; at += bs)
                m.push(frame(seq++, std::vector<uint8_t>(data.begin() + at,
                    data.begin() + std::min(n, at + bs)), bs));
            m.push(EOT);
            auto req = request();
            req.expected_size_known = true;
            req.expected_size = n;
            successful_receive(run(m, req), m, n);
            assert(m.saved == data);
        }
    }
    // Unknown length preserves padding, including legitimate final 1A and 00.
    {
        Mock m;
        auto data = binary(128);
        data[126] = 0;
        m.push(frame(1, data)); m.push(EOT); m.push(EOT);
        const auto r = run(m);
        successful_receive(r, m, 128);
        assert(m.saved == data && r.retries == 1 && m.controls(ACK) == 3);
    }
    // Mixed SOH/STX, all byte values including payload CAN CAN/EOT.
    {
        Mock m;
        auto a = binary(128), b = binary(1024);
        a[0] = CAN; a[1] = CAN; a[2] = EOT;
        m.push(frame(1, a)); m.push(frame(2, b, 1024)); m.push(EOT);
        successful_receive(run(m), m, 1152);
        a.insert(a.end(), b.begin(), b.end()); assert(m.saved == a);
    }
    // 300baud, 8N1: a 1K frame takes >34s but no interbyte gap is 1s.
    {
        Mock m; const auto f = frame(1, binary(1024), 1024);
        for (const uint8_t b : f) { m.wait(34); m.push(b); }
        m.push(EOT);
        auto io = m.io(); io.baud_rate = 300;
        successful_receive(ft_run_xymodem(request(), io, 0), m, 1024);
        assert(m.clock > 34000 && m.reports > 100);
    }
    // FF -> 00 -> 01 and both FF/00 duplicates must not double write.
    {
        Mock m;
        for (unsigned i = 1; i <= 257; ++i) {
            const auto f = frame(static_cast<uint8_t>(i), binary(128));
            m.push(f);
            if (i == 255 || i == 256) m.push(f);
        }
        m.push(EOT);
        const auto r = run(m);
        successful_receive(r, m, 257 * 128);
        assert(m.writes == 257 && r.retries == 2);
    }
    // Corrupt CRC and complement must get NAK, never write/ACK.
    for (const bool complement : {false, true}) {
        Mock m; auto f = frame(1, binary(128)); auto bad = f;
        bad[complement ? 2 : 50] ^= 1;
        m.push(bad); m.push(f); m.push(f); m.push(EOT);
        const auto r = run(m);
        successful_receive(r, m, 128);
        assert(m.writes == 1 && m.controls(NAK) == 1 && r.retries == 2);
    }
    // CRC preference fallback is fixed once started.
    {
        Mock m; m.wait(12001); m.push(frame(1, binary(128), 128, true)); m.push(EOT);
        successful_receive(run(m), m, 128);
        assert(m.controls('C') == 4 && m.controls(NAK) == 1);
    }
    {
        Mock m; auto req = request(); req.crc_only = true;
        const auto r = run(m, req);
        assert(!r.success && !r.saved && m.controls(NAK) == 0 && m.clock <= 30000);
    }
    // Partial frame timeout is drained with a finite budget, then retransmitted.
    {
        Mock m; const auto f = frame(1, binary(128));
        m.push(std::vector<uint8_t>(f.begin(), f.begin() + 20));
        m.wait(1100); m.push(f); m.push(EOT);
        successful_receive(run(m), m, 128); assert(m.controls(NAK) == 1);
    }
    // Single CAN before a legitimate SOH is noise, but a pair outside is cancel.
    {
        Mock m; m.push(CAN); m.push(frame(1, binary(128))); m.push(EOT);
        successful_receive(run(m), m, 128);
    }
    {
        Mock m; m.push(CAN); m.push(CAN);
        const auto r = run(m);
        assert(!r.success && !r.clean_end && m.writes == 0);
    }
}
void receive_failures() {
    for (const unsigned mode : {0U, 1U, 2U, 3U}) {
        Mock m; auto req = request(); req.expected_size_known = true;
        req.expected_size = mode == 0 ? 129 : mode == 1 ? 0 : 128;
        if (mode != 0) m.push(frame(1, binary(128)));
        if (mode == 0) m.push(frame(1, binary(128)));
        if (mode == 2) m.push(frame(2, binary(128)));
        if (mode == 3) m.push(frame(3, binary(128)));
        m.push(EOT);
        const auto r = run(m, req);
        assert(!r.success && !r.saved && !r.clean_end && m.finishes == 0 && m.cancelled_on_wire());
    }
    {
        Mock m; m.push(frame(0, binary(128))); m.push(EOT);
        assert(!run(m).success && m.writes == 0 && m.controls(ACK) == 0);
    }
    {
        Mock m; m.fail_write = true; m.push(frame(1, binary(128))); m.push(EOT);
        const auto r = run(m);
        assert(!r.success && r.bytes == 0 && !r.saved && m.controls(ACK) == 0);
    }
    {
        Mock m; m.fail_finish = true; m.push(frame(1, binary(128))); m.push(EOT);
        const auto r = run(m);
        assert(!r.success && !r.saved && m.controls(ACK) == 1 && m.finishes == 1);
    }
    {
        Mock m; m.push(frame(1, binary(128))); m.push(EOT);
        m.on_write = [](Mock &self, const auto &out) {
            if (out.size() == 1 && out[0] == ACK && self.finishes) self.fail_transport_write = true;
        };
        const auto r = run(m);
        assert(!r.success && !r.clean_end && r.saved && r.bytes == 128);
    }
    {
        Mock m; m.cancel_at = 250;
        const auto r = run(m); assert(!r.success && m.clock <= 300 && m.cancelled_on_wire());
    }
    {
        Mock m; m.push(-2);
        assert(!run(m).success && m.clock == 0);
    }
    // Repeated complete CRC corruption and endless duplicates have bounded retries.
    for (const bool dup : {false, true}) {
        Mock m; const auto f = frame(1, binary(128));
        if (dup) m.push(f);
        auto bad = f; bad[20] ^= 1;
        for (unsigned n = 0; n < 20; ++n) m.push(dup ? f : bad);
        const auto r = run(m);
        assert(!r.success && r.retries == 10 && m.writes == (dup ? 1 : 0));
    }
    // Continuous header noise does not depend solely on clock advancing.
    {
        Mock m; for (unsigned n = 0; n < 5000; ++n) m.push('!');
        assert(!run(m).success);
    }
}
void y_receive_cases() {
    for (const size_t n : {size_t(0), size_t(1), size_t(128), size_t(1025)}) {
        Mock m; const auto data = binary(n); const auto h = header("remote.bin", std::to_string(n));
        m.push(h); m.push(h); // Header ACK/C loss.
        uint8_t seq = 1;
        for (size_t at = 0; at < n; at += 1024) {
            const auto f = frame(seq++, std::vector<uint8_t>(data.begin() + at,
                data.begin() + std::min(n, at + 1024)), 1024);
            m.push(f); m.push(f);
        }
        m.push(EOT); m.push(EOT); m.push(EOT);
        const auto end = header("", ""); m.push(end); m.push(end);
        const auto r = run(m, request(true));
        successful_receive(r, m, n);
        assert(m.saved == data && m.begins == 1 && m.name == "remote.bin" && !m.use_remote);
        assert(m.announced_known && m.announced_size == n);
        assert(m.controls(NAK) == 1 && r.retries >= 3);
    }
    // Valid 1K metadata, UTF-8 basename and 128-byte data are supported.
    {
        Mock m; m.push(header("日本語.bin", "1 0 0", 1024));
        m.push(frame(1, {0x1a})); m.push(EOT); m.push(EOT); m.push(header("", ""));
        successful_receive(run(m, request(true)), m, 1);
    }
    // No files in batch is a clean protocol end but saved must stay false.
    {
        Mock m; m.push(header("", "")); m.push(header("", ""));
        const auto r = run(m, request(true));
        assert(r.success && r.clean_end && !r.saved && m.begins == 0 && m.finishes == 0);
    }
    // Required decimal length: malformed, missing, overflow and traversal refuse.
    for (const auto &length : {std::string(""), std::string("-1"), std::string("1x"),
          std::string("2147483648"), std::string("99999999999999999999999999999999999")}) {
        Mock m; m.push(header("remote.bin", length));
        const auto r = run(m, request(true));
        assert(!r.success && !r.saved && m.controls(ACK) == 0 && m.begins == 0);
    }
    for (const auto &name : {std::string(".."), std::string("."), std::string("a/b"),
          std::string("a\\b"), std::string("a:b"), std::string("bad\nname"),
          std::string("\xc0\xaf", 2), std::string("\xed\xa0\x80", 3), std::string(129, 'a')}) {
        Mock m; m.push(header(name, "0", 1024));
        assert(!run(m, request(true)).success && m.begins == 0 && m.controls(ACK) == 0);
    }
    // Maximum bounded metadata name, and early EOT.
    {
        Mock m; m.push(header(std::string(128, 'a'), "0", 1024));
        m.push(EOT); m.push(EOT); m.push(header("", ""));
        successful_receive(run(m, request(true)), m, 0);
    }
    {
        Mock m; m.push(header("remote.bin", "129")); m.push(frame(1, binary(128))); m.push(EOT);
        assert(!run(m, request(true)).success && m.finishes == 0);
    }
    // First file remains finalized even if second file or missing batch terminator.
    for (const bool second : {false, true}) {
        Mock m; m.push(header("first.bin", "1")); m.push(frame(1, {42})); m.push(EOT); m.push(EOT);
        if (second) m.push(header("second.bin", "1"));
        const auto r = run(m, request(true));
        assert(!r.success && !r.clean_end && r.saved && r.bytes == 1);
        assert(m.begins == 1 && m.finishes == 1 && m.cancelled_on_wire());
    }
    // SD failure after header cannot be ACKed as data; finalization failure cannot final ACK.
    for (const bool finishing : {false, true}) {
        Mock m; m.fail_write = !finishing; m.fail_finish = finishing;
        m.push(header("remote.bin", "1")); m.push(frame(1, {42})); m.push(EOT); m.push(EOT);
        assert(!run(m, request(true)).success && m.controls(ACK) == (finishing ? 2 : 1));
    }
}
void send_cases() {
    for (const bool y : {false, true}) for (const bool large : {false, true})
        for (const bool checksum : {false, true}) {
            if (y && checksum) continue;
            for (const size_t n : {size_t(0), size_t(1), size_t(128), size_t(1025)}) {
                Mock m; m.source = binary(n); m.push(checksum ? NAK : 'C');
                bool first_data = true, first_eot = true;
                std::vector<std::vector<uint8_t>> accepted;
                m.on_write = [&](Mock &self, const auto &out) {
                    if (out.size() > 3 && (out[0] == SOH || out[0] == STX)) {
                        const size_t bs = out[0] == SOH ? 128 : 1024;
                        assert(bs == ((large && !checksum && (!y || out[1] != 0)) ? 1024 : 128));
                        if (y && out[1] == 0 && out[3] != 0) {
                            assert(std::strcmp(reinterpret_cast<const char *>(out.data() + 3), "INPUT.BIN") == 0);
                            const char *len = reinterpret_cast<const char *>(out.data() + 3 + std::strlen("INPUT.BIN") + 1);
                            assert(std::stoull(len) == n);
                            self.push(ACK); self.push('C'); return;
                        }
                        if (y && out[1] == 0 && out[3] == 0) { self.push(ACK); return; }
                        // Request retransmission once; identical encoded packet must be reused.
                        if (first_data) { first_data = false; accepted.push_back(out); self.push(NAK); }
                        else {
                            if (accepted.size() == 1 && self.offset <= (large ? 1024 : 128)) assert(accepted[0] == out);
                            accepted.push_back(out); self.push(ACK);
                        }
                    } else if (out.size() == 1 && out[0] == EOT) {
                        if (first_eot) { first_eot = false; self.push(NAK); }
                        else { self.push(ACK); if (y) self.push('C'); }
                    }
                };
                auto req = request(y, true); req.block_1k = large;
                const auto r = run(m, req, n);
                assert(r.success && r.clean_end && !r.saved && r.bytes == n && m.offset == n);
                assert(r.retries == (n ? 2 : 1));
            }
    }
    // XMODEM accepts a single-ACK EOT peer, and handles initial repeated C.
    {
        Mock m; m.source = {0, 0x1a}; m.push('C'); unsigned sends = 0;
        m.on_write = [&](Mock &self, const auto &out) {
            if (out.size() > 3) { ++sends; self.push(sends == 1 ? 'C' : ACK); }
            else if (out[0] == EOT) self.push(ACK);
        };
        const auto r = run(m, request(false, true), 2);
        assert(r.success && r.bytes == 2 && sends == 2);
    }
    // TX callbacks may enqueue rather than drain: ACK needs wire-time budget.
    {
        Mock m; m.source = binary(1024); m.push('C');
        m.on_write = [](Mock &self, const auto &out) {
            if (out.size() > 3) { self.wait(35000); self.push(ACK); }
            else if (out[0] == EOT) self.push(ACK);
        };
        auto req = request(false, true); req.block_1k = true;
        auto io = m.io(); io.baud_rate = 300;
        const auto r = ft_run_xymodem(req, io, m.source.size());
        assert(r.success && r.retries == 0 && r.bytes == 1024 && m.clock >= 35000);
    }
    // Lost header ACK, lost C, and lost empty block ACK exercise distinct retries.
    {
        Mock m; m.source = {0x1a}; m.push('C'); unsigned headers = 0, endings = 0;
        m.on_write = [&](Mock &self, const auto &out) {
            if (out.size() > 3 && out[1] == 0 && out[3]) {
                ++headers;
                if (headers == 1) self.push(ACK); // Post-header C dropped.
                else if (headers == 2) self.push('C'); // Header ACK dropped.
                else { self.push(ACK); self.push('C'); }
            } else if (out.size() > 3 && out[1] == 0) {
                if (++endings > 1) self.push(ACK);
            } else if (out.size() > 3) self.push(ACK);
            else if (out[0] == EOT) { self.push(ACK); self.push('C'); }
        };
        const auto r = run(m, request(true, true), 1);
        assert(r.success && headers == 3 && endings == 2 && r.retries == 3);
    }
    // lrzsz rb sends C only once: lost initial ACK, duplicate header ACK-only.
    {
        Mock m; m.push('C'); unsigned headers = 0;
        m.on_write = [&](Mock &self, const auto &out) {
            if (out.size() > 3 && out[1] == 0 && out[3]) {
                self.push(++headers == 1 ? 'C' : ACK);
            } else if (out.size() > 3) self.push(ACK);
            else if (out[0] == EOT) { self.push(ACK); self.push('C'); }
        };
        const auto r = run(m, request(true, true), 0);
        assert(r.success && headers == 2 && r.retries == 1);
    }
    // Lost EOT ACK or post-EOT C must retransmit EOT, never the file data.
    for (const bool lost_ack : {false, true}) {
        Mock m; m.source = {0x1a}; m.push('C'); unsigned eots = 0;
        m.on_write = [&](Mock &self, const auto &out) {
            if (out.size() > 3 && out[1] == 0 && out[3]) {
                self.push(ACK); self.push('C');
            } else if (out.size() > 3) self.push(ACK);
            else if (out[0] == EOT) {
                if (++eots == 1) {
                    if (lost_ack) self.push('C');
                    else self.push(ACK);
                } else { self.push(ACK); self.push('C'); }
            }
        };
        const auto r = run(m, request(true, true), 1);
        assert(r.success && eots == 2 && r.retries == 1);
    }
    // The transmitter's block number wraps without advancing on retransmit.
    {
        Mock m; m.source = binary(257 * 128); m.push('C'); unsigned sequence = 1;
        m.on_write = [&](Mock &self, const auto &out) {
            if (out.size() > 3) {
                assert(out[1] == static_cast<uint8_t>(sequence++));
                self.push(ACK);
            } else if (out[0] == EOT) self.push(ACK);
        };
        const auto r = run(m, request(false, true), m.source.size());
        assert(r.success && sequence == 258 && r.bytes == m.source.size());
    }
    // Source shrunk, grew, error, never-ACK and remote cancellation are failures.
    for (unsigned mode = 0; mode < 4; ++mode) {
        Mock m; m.source = binary(mode == 0 ? 0 : mode == 1 ? 2 : 1); m.push('C');
        m.on_write = [mode](Mock &self, const auto &out) {
            if (out.size() > 3 && mode < 2) self.push(ACK);
            if (out.size() > 3 && mode == 3) { self.push(CAN); self.push(CAN); }
        };
        const auto r = run(m, request(false, true), 1);
        assert(!r.success && !r.clean_end && !r.saved && m.cancelled_on_wire());
    }
    {
        Mock m; m.push('G'); const auto r = run(m, request(true, true), 0);
        assert(!r.success && m.clock <= 30000); // no YMODEM-g/checksum negotiation
    }
}
} // namespace
int main() {
    for (const bool y : {false, true}) {
        Mock m;
        if (y) m.push(header("INPUT.BIN", "128"));
        m.push(frame(1, binary(128))); m.push(EOT);
        if (y) { m.push(EOT); m.push(header("", "")); }
        const std::vector<uint8_t> prompt = {'u','s','e','r','@','h','o','s','t',':','$',' '};
        m.push(prompt);
        const auto r = run(m, request(y));
        assert(r.success && r.clean_end && m.returned.size() == 1 && m.returned[0] == 'u');
        auto restored = m.returned;
        for (const auto &event : m.input) restored.push_back(static_cast<uint8_t>(event.byte));
        assert(restored == prompt);
    }

    x_receive_cases(); std::cout << "XMODEM receive cases passed\n";
    receive_failures(); std::cout << "Receive failure cases passed\n";
    y_receive_cases(); std::cout << "YMODEM receive cases passed\n";
    send_cases(); std::cout << "Send cases passed\n";
    std::cout << "X/YMODEM scripted tests passed\n";
}
