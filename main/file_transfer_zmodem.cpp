// SPDX-License-Identifier: MIT
// Single-file storage/transport policy around the audited BSD classic core.
#include "file_transfer_protocol.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include "vendor_zmodem/classic_core.inc"

namespace {
using namespace tab5_zmodem;
constexpr uint32_t BYTE_IDLE_MS = 3000;
constexpr uint64_t NO_PROGRESS_MS = 30000;
constexpr uint64_t END_MS = 10000;
constexpr unsigned MAX_ERRORS = 10;
constexpr unsigned MAX_JUNK = 65536;

struct Session {
    ft_io_t& io;
    zmodem_t z;
    ft_result_t result;
    uint8_t packet[1024] = {};
    uint8_t tx[256] = {};
    size_t txlen = 0;
    uint64_t pos = 0, highwater = 0, total = 0;
    uint64_t last_progress = 0, end_deadline = 0, operation_deadline = 0;
    uint64_t no_progress_ms = NO_PROGRESS_MS;
    unsigned errors = 0, raw_count = 0, idle_headers = 0;
    bool connected = true, known = false, additional = false;
    bool receiving = false, opened = false, eof_confirmed = false;
    char remote[128] = {};

    explicit Session(ft_io_t& callbacks) : io(callbacks) {
        z.cbdata = this;
        z.send_byte = send_byte;
        z.recv_byte = recv_byte;
        z.is_connected = is_connected_cb;
        z.is_cancelled = is_cancelled_cb;
        z.flush = flush_cb;
        zmodem_build_rx_plain_tab(&z);
        last_progress = now();
        // 8N1 = 10 bits/byte; each payload byte may need a two-byte escape.
        // Include headers/CRC, three worst-case frame times and SD margin.
        const uint64_t baud = io.baud_rate ? io.baud_rate : 300;
        const uint64_t frame_ms = (uint64_t(2 * 1024 + 64) * 10000 + baud - 1) / baud;
        no_progress_ms = std::max<uint64_t>(NO_PROGRESS_MS, frame_ms * 3 + 10000);
    }
    uint64_t now() const { return io.now_ms(io.context); }
    bool cancelled() const { return io.cancelled && io.cancelled(io.context); }
    bool expired() const {
        const uint64_t n = now();
        return n - last_progress >= no_progress_ms
            || (end_deadline && n >= end_deadline)
            || (operation_deadline && n >= operation_deadline);
    }
    static bool is_connected_cb(void* p) { return static_cast<Session*>(p)->connected; }
    static bool is_cancelled_cb(void* p) { return static_cast<Session*>(p)->cancelled(); }
    static void flush_cb(void* p) { static_cast<Session*>(p)->flush(); }
    bool flush() {
        if (!connected) return false;
        if (txlen) {
            if (!io.write_bytes(io.context, tx, txlen)) connected = false;
            txlen = 0;
        }
        return connected;
    }
    static int send_byte(void* p, uint8_t b, unsigned) {
        Session& s = *static_cast<Session*>(p);
        if (!s.connected || s.cancelled() || s.expired()) return ABORTED;
        s.tx[s.txlen++] = b;
        if (s.txlen == sizeof(s.tx) && !s.flush()) return ABORTED;
        return SEND_SUCCESS;
    }
    static int recv_byte(void* p, unsigned) {
        Session& s = *static_cast<Session*>(p);
        if (!s.flush()) return ABORTED;
        const uint64_t start = s.now();
        // Callback reads are at most 100ms, so cancellation is responsive.
        while (s.connected && !s.cancelled() && !s.expired()) {
            if (s.now() - start >= BYTE_IDLE_MS) return TIMEOUT;
            int c = s.io.read_byte(s.io.context, 100);
            if (c >= 0) {
                if (c > 255 || ++s.raw_count > MAX_JUNK) return INVHDR;
                return c;
            }
            if (c == -2) { s.connected = false; return ABORTED; }
            if (c != -1) { s.connected = false; return ABORTED; }
        }
        return s.connected && !s.cancelled() ? TIMEOUT : ABORTED;
    }
    void operation() { operation_deadline = now() + no_progress_ms; raw_count = 0; }
    bool idle_control() { return ++idle_headers < MAX_ERRORS && !expired(); }
    int header() { operation(); return zmodem_recv_header(&z); }
    int data(size_t& length) {
        operation();
        unsigned n = 0;
        int type = INVALIDSUBPKT;
        int r = z.receive_32bit_data
            ? zmodem_recv_data32(&z, packet, sizeof(packet), &n, &type)
            : zmodem_recv_data16(&z, packet, sizeof(packet), &n, &type);
        length = n;
        return r;
    }
    bool header_out(int type, uint32_t position = 0, bool hex = true) {
        return zmodem_send_pos_header(&z, type, position, hex) == 0 && flush();
    }
    bool init_out() {
        // P0/P1 = 1024, F0 = CANFC32|ESCCTL. CANOVIO and CANFDX OFF.
        uint8_t h[5] = {ZRINIT, 0, 4, 0, ZF0_CANFC32 | ZF0_ESCCTL};
        return zmodem_send_hex_header(&z, h) == 0 && flush();
    }
    bool packet_out(const uint8_t* p, size_t n) {
        return zmodem_send_data_subpkt(&z, ZCRCW, const_cast<uint8_t*>(p), n) == 0 && flush();
    }
    bool retry() {
        ++result.retries;
        ++errors;
        return errors < MAX_ERRORS && connected && !cancelled() && !expired();
    }
    void progress() {
        result.bytes = pos;
        if (pos > highwater) { highwater = pos; errors = 0; idle_headers = 0; last_progress = now(); }
        if (receiving && known && pos > total) total = pos;
        if (io.progress) io.progress(io.context, pos, total, known, receiving,
                                    result.retries, "ZMODEM transfer");
    }
    void cancel_wire() {
        // Emergency cancel: 8 CAN followed by 10 backspaces. Direct, best effort;
        // never imply a confirmed termination from merely sending cancellation.
        txlen = 0;
        if (!connected) return;
        const uint8_t stop[] = {24,24,24,24,24,24,24,24,8,8,8,8,8,8,8,8,8,8};
        io.write_bytes(io.context, stop, sizeof(stop));
    }
    ft_result_t failure(const char* why, bool file_error = false) {
        result.bytes = pos;
        if (file_error && connected && !expired() && !cancelled()) header_out(ZFERR, uint32_t(pos));
        cancel_wire();
        result.success = false;
        result.clean_end = false;
        if (result.saved) result.message = additional
            ? "File saved; additional file skipped; session end unconfirmed"
            : "File saved; session end unconfirmed";
        else if (cancelled() || z.cancelled) result.message = "ZMODEM cancelled";
        else result.message = why;
        return result;
    }
    ft_result_t complete() {
        result.bytes = pos;
        result.clean_end = true;
        result.success = eof_confirmed && !additional;
        result.message = additional ? "File saved; additional file skipped"
            : (receiving ? "File saved; ZMODEM complete" : "ZMODEM send confirmed");
        return result;
    }
    bool sender_finish() {
        end_deadline = now() + END_MS;
        for (unsigned attempt = 0; attempt <= MAX_ERRORS && !expired(); ++attempt) {
            if (!header_out(ZFIN)) return false;
            int h = header();
            if (h == ZFIN) {
                const uint8_t oo[] = {'O','O'};
                // No protocol ACK exists for OO: successful TX after peer ZFIN
                // is the strongest termination confirmation classic sender has.
                return io.write_bytes(io.context, oo, sizeof(oo));
            }
            if (h == ABORTED || z.cancelled || !retry()) return false;
        }
        return false;
    }
    bool receiver_finish() {
        if (!end_deadline) end_deadline = now() + END_MS;
        if (!header_out(ZFIN)) return false;
        operation();
        // Do not consume the prompt following OO. Retransmitted ZFIN is handled
        // by the same parser after recognizing its leading '*'.
        unsigned os = 0;
        while (!expired() && connected && !cancelled()) {
            int c = zmodem_recv_raw(&z);
            if (c < 0) {
                if (c == ABORTED || !retry() || !header_out(ZFIN)) return false;
                operation();
                continue;
            }
            if (c == 'O') { if (++os == 2) return true; continue; }
            os = 0;
            if (c == ZPAD) {
                // Already consumed one pad; header parser accepts one or two.
                // Parse remaining framing explicitly to avoid input pushback.
                do { c = zmodem_recv_raw(&z); } while (c == ZPAD);
                if (c != ZDLE) { if (!retry()) return false; continue; }
                c = zmodem_rx(&z);
                bool ok = c == ZHEX && zmodem_recv_hex_header(&z);
                if (!ok || z.rxd_header[0] != ZFIN || !retry() || !header_out(ZFIN)) return false;
                operation();
            }
        }
        return false;
    }
    bool metadata(size_t n) {
        const void* end = std::memchr(packet, 0, n);
        if (!end) return false;
        size_t name_len = static_cast<const uint8_t*>(end) - packet;
        if (!name_len || name_len >= sizeof(remote)) return false;
        // Full UTF-8 and local naming/collision policy belongs to begin_receive.
        // Reject unsafe path/control bytes here BEFORE handing it to storage.
        for (size_t i = 0; i < name_len; ++i) {
            uint8_t c = packet[i];
            if (c < 32 || c == 127 || c == '/' || c == '\\' || c == ':') return false;
        }
        if ((name_len == 1 && packet[0] == '.')
            || (name_len == 2 && packet[0] == '.' && packet[1] == '.')) return false;
        std::memcpy(remote, packet, name_len); remote[name_len] = 0;
        total = 0; known = false;
        const size_t start = name_len + 1;
        if (start == n) return true; // optional metadata absent
        const uint8_t* meta_end = static_cast<const uint8_t*>(std::memchr(packet + start, 0, n - start));
        if (!meta_end) return false;
        size_t i = start;
        if (packet[i] == 0) return true;
        if (packet[i] < '0' || packet[i] > '9') return false;
        while (i < n && packet[i] >= '0' && packet[i] <= '9') {
            unsigned d = packet[i++] - '0';
            if (total > (FT_MAX_FILE_SIZE - d) / 10) return false;
            total = total * 10 + d;
        }
        if (i >= n || (packet[i] != ' ' && packet[i] != 0)) return false;
        known = true;
        return true;
    }

    ft_result_t receive() {
        receiving = true;
        if (!init_out()) return failure("ZMODEM transport failure");
        for (;;) {
            int h = header();
            if (h == ABORTED || cancelled() || z.cancelled || !connected || expired())
                return failure("ZMODEM timeout or disconnected");
            if (h == ZRQINIT) {
                if (!idle_control() || !init_out()) return failure("Repeated ZMODEM init or transport failure");
                continue;
            }
            if (h == ZSINIT) {
                if (!idle_control()) return failure("Repeated ZSINIT");
                if (z.rxd_header[ZF0] & ~ZF0_TESCCTL) return failure("Unsupported ZSINIT");
                size_t n;
                if (data(n) != ZCRCW || n > ZATTNLEN + 1 || !n || packet[n-1] != 0) {
                    if (!retry() || !header_out(ZNAK)) return failure("Invalid ZSINIT");
                } else if (!header_out(ZACK)) return failure("ZMODEM transport failure");
                continue; // Attention strings are NEVER executed/sent.
            }
            if (h == ZCOMMAND || h == ZSTDERR) return failure("Remote commands/extensions rejected");
            if (h == ZFILE) {
                const bool unsupported = (z.rxd_header[ZF0] != 0 && z.rxd_header[ZF0] != ZF0_ZCBIN)
                    || z.rxd_header[ZF2] != 0 || z.rxd_header[ZF3] != 0
                    || (z.rxd_header[ZF1] & ZF1_ZMMASK) == ZF1_ZMAPND;
                size_t n;
                int tail = data(n);
                if (tail != ZCRCW) {
                    if (!retry() || !header_out(ZNAK)) return failure("Invalid ZFILE packet");
                    continue;
                }
                if (result.saved) {
                    additional = true;
                    if (!end_deadline) end_deadline = now() + END_MS;
                    if (!retry() || !header_out(ZSKIP)) return failure("Additional file skipped");
                    continue;
                }
                if (unsupported) return failure("Unsupported ZFILE conversion/resume/extension");
                if (opened) {
                    // Retransmitted ZFILE after a lost ZRPOS must not reopen or
                    // append a second file. Accept only the identical filename.
                    size_t len = std::strlen(remote);
                    if (n <= len || std::memcmp(packet, remote, len + 1) != 0)
                        return failure("Second file before first EOF rejected");
                    if (!retry() || !header_out(ZRPOS, uint32_t(pos))) return failure("Repeated ZFILE");
                    continue;
                }
                if (!metadata(n)) return failure("Invalid ZMODEM name or size");
                if (!io.begin_receive(io.context, remote, true, total, known))
                    return failure("Cannot create receive file", true);
                opened = true;
                if (!header_out(ZRPOS, 0)) return failure("ZMODEM transport failure");
                progress();
                continue;
            }
            if (h == ZDATA && opened && !result.saved) {
                if (z.rxd_header_pos != pos) {
                    if (!retry() || !header_out(ZRPOS, uint32_t(pos))) return failure("ZDATA position mismatch");
                    continue; // scanner discards old in-flight bytes, bounded
                }
                for (;;) {
                    size_t n;
                    int tail = data(n);
                    if (tail < 0) {
                        if (tail == ABORTED || !connected || z.cancelled) return failure("ZMODEM disconnected");
                        if (tail == SUBPKTOVERFLOW) return failure("ZMODEM subpacket exceeds 1024 bytes");
                        if (!retry() || !header_out(ZRPOS, uint32_t(pos))) return failure("ZMODEM data CRC/timeout");
                        break;
                    }
                    if (!n && !idle_control()) return failure("Repeated empty ZMODEM data");
                    if (n > FT_MAX_FILE_SIZE - pos) return failure("ZMODEM file size limit", true);
                    // CRITICAL: CRC checked first, then SD write, then position,
                    // then ZACK. A false/short write NEVER receives an ACK.
                    if (n && !io.write_file(io.context, packet, n)) return failure("Receive write failed", true);
                    pos += n; z.ack_file_pos = uint32_t(pos); progress();
                    if ((tail == ZCRCW || tail == ZCRCQ) && !header_out(ZACK, uint32_t(pos)))
                        return failure("ZMODEM ACK transport failure");
                    if (tail == ZCRCW || tail == ZCRCE) break;
                    // Noncooperative streaming remains bounded by packet length,
                    // no-progress deadline and the external finite RX queue.
                }
                continue;
            }
            if (h == ZEOF && opened) {
                if (z.rxd_header_pos != pos) {
                    if (result.saved || !retry() || !header_out(ZRPOS, uint32_t(pos)))
                        return failure("ZEOF position mismatch");
                    continue;
                }
                if (!result.saved) {
                    if (!io.finish_receive(io.context)) return failure("Receive final save failed", true);
                    result.saved = true; eof_confirmed = true;
                    end_deadline = now() + END_MS;
                }
                // File sync/close/rename MUST succeed before the completion reply.
                if (!init_out()) return failure("Saved; completion reply failed");
                continue;
            }
            if (h == ZFIN) {
                if (!receiver_finish()) return failure("ZMODEM session end unconfirmed");
                if (!result.saved) { result.clean_end = true; result.message = "ZMODEM ended without a file"; return result; }
                return complete();
            }
            if (h == ZABORT || h == ZFERR || h == ZCAN) return failure("Peer aborted ZMODEM");
            if (!retry()) return failure("ZMODEM retry limit or timeout");
            if (!(opened && !result.saved ? header_out(ZRPOS, uint32_t(pos)) : init_out()))
                return failure("ZMODEM transport failure");
        }
    }

    ft_result_t send(const ft_request_t& request, uint64_t size) {
        total = size; known = true;
        const void* term = std::memchr(request.filename, 0, sizeof(request.filename));
        if (!term || !request.filename[0]) return failure("Invalid send filename");
        for (const char* p = request.filename; *p; ++p)
            if (uint8_t(*p) < 32 || uint8_t(*p) == 127 || *p == '/' || *p == '\\' || *p == ':')
                return failure("Invalid send filename");
        if (!header_out(ZRQINIT)) return failure("ZMODEM transport failure");
        int h;
        for (;;) {
            h = header();
            if (h == ZRINIT) break;
            if (h == ABORTED || z.cancelled || !retry() || !header_out(ZRQINIT))
                return failure("No ZMODEM receiver");
        }
        if (z.rxd_header[ZF0] & ZF0_ESC8) return failure("Unsupported ESC8 receiver");
        z.can_fcs_32 = (z.rxd_header[ZF0] & ZF0_CANFC32) != 0;
        // Always escape controls (also fixes legacy CR-after-@ protection).
        z.escape_ctrl_chars = true; zmodem_build_rx_plain_tab(&z);
        unsigned peer_buf = unsigned(z.rxd_header[1]) | (unsigned(z.rxd_header[2]) << 8);
        size_t block = peer_buf ? std::min<size_t>(peer_buf, sizeof(packet)) : sizeof(packet);
        uint8_t info[160] = {};
        int len = std::snprintf(reinterpret_cast<char*>(info), sizeof(info), "%s%c%llu 0 0 0 1 %llu",
            request.filename, 0, static_cast<unsigned long long>(size), static_cast<unsigned long long>(size));
        if (len < 0 || size_t(len) >= sizeof(info)) return failure("Send metadata too large");
        uint8_t file_header[5] = {ZFILE, 0, 0, 0, ZF0_ZCBIN};
        bool offer = true;
        for (;;) {
            if (offer && (zmodem_send_bin_header(&z, file_header) != 0 || !packet_out(info, size_t(len) + 1)))
                return failure("ZFILE send failed");
            h = header();
            // rz can emit an unsolicited ZRINIT plus its reply to our ZRQINIT.
            // Do not re-offer ZFILE merely because that queued reply arrived.
            if (h == ZRINIT) {
                if (!idle_control()) return failure("Repeated ZRINIT");
                offer = false; continue;
            }
            if (h == ZRPOS) {
                // This session always starts a new file. Nonzero first ZRPOS
                // would silently enable crash-resume; deliberately refuse it.
                if (z.rxd_header_pos != 0) return failure("Cross-session resume rejected");
                break;
            }
            if (h == ZSKIP || h == ZABORT || h == ZFERR || h == ZFIN) {
                bool clean = sender_finish();
                result.clean_end = clean; result.message = "Peer refused file"; return result;
            }
            if (h == ABORTED || z.cancelled || !retry()) return failure("ZFILE negotiation failed");
            offer = true;
        }
        if (!io.seek_file(io.context, 0)) return failure("Send seek failed", true);
        // Each data subpacket is a complete ZCRCW frame, followed by exact ACK.
        while (true) {
            if (cancelled() || expired()) return failure("ZMODEM send timeout");
            if (pos == total) {
                if (!header_out(ZEOF, uint32_t(pos))) return failure("ZEOF send failed");
                do { h = header(); } while (h == ZACK && z.rxd_header_pos <= pos && idle_control());
                if (h == ZRINIT) { eof_confirmed = true; break; }
            } else {
                size_t needed = std::min<uint64_t>(block, total - pos);
                size_t got = 0;
                while (got < needed) {
                    if (cancelled() || expired()) return failure("ZMODEM send cancelled/timeout");
                    int n = io.read_file(io.context, packet + got, needed - got);
                    if (n <= 0 || size_t(n) > needed - got) return failure("Send file read/size changed", true);
                    got += size_t(n);
                }
                if (!header_out(ZDATA, uint32_t(pos), false) || !packet_out(packet, got))
                    return failure("ZMODEM data send failed");
                // A delayed duplicate ACK is harmless; only ACK of this frame
                // advances position. Bound ignored responses by monotonic time.
                do { h = header(); } while (h == ZACK && z.rxd_header_pos <= pos && idle_control());
                if (h == ZACK && z.rxd_header_pos == pos + got) {
                    pos += got; progress(); continue;
                }
            }
            if (h == ZRPOS) {
                uint64_t requested = z.rxd_header_pos;
                // Peer can request any already transmitted position, including
                // the current packet's end when its ACK was lost.
                uint64_t sent_end = std::min<uint64_t>(total, pos + block);
                if (requested > sent_end || requested > FT_MAX_FILE_SIZE)
                    return failure("Invalid ZRPOS offset");
                if (!retry() || !io.seek_file(io.context, requested)) return failure("ZRPOS seek/retry failed", true);
                pos = requested; progress(); continue;
            }
            if (h == ZABORT || h == ZFERR || h == ZSKIP) {
                bool clean = sender_finish();
                result.clean_end = clean; result.bytes = pos; result.message = "Peer aborted file"; return result;
            }
            if (h == ABORTED || z.cancelled || !retry()) return failure("ZMODEM ACK/EOF retry limit");
            // Lost/stale ACK or garbled header: reread current segment. Receiver
            // responds ZRPOS(committed offset), never writes a duplicate packet.
            if (!io.seek_file(io.context, pos)) return failure("Send replay seek failed", true);
        }
        if (!sender_finish()) return failure("File acknowledged; session end unconfirmed");
        return complete();
    }
};
} // namespace

ft_result_t ft_run_zmodem(const ft_request_t& request, ft_io_t& io, uint64_t send_size) {
    ft_result_t invalid;
    if (!io.read_byte || !io.write_bytes || !io.now_ms
        || (request.direction == ft_direction_t::SEND && (!io.read_file || !io.seek_file))
        || (request.direction == ft_direction_t::RECEIVE
            && (!io.begin_receive || !io.write_file || !io.finish_receive))) {
        invalid.message = "Missing ZMODEM callback"; return invalid;
    }
    if (request.direction == ft_direction_t::SEND && send_size > FT_MAX_FILE_SIZE) {
        invalid.message = "ZMODEM file size limit"; return invalid;
    }
    // 1024 packet + 256 TX + core table: heap, never on the 8192-byte worker stack.
    std::unique_ptr<Session> s(new (std::nothrow) Session(io));
    if (!s) { invalid.message = "ZMODEM memory allocation failed"; return invalid; }
    return request.direction == ft_direction_t::SEND ? s->send(request, send_size) : s->receive();
}
