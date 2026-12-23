#!/usr/bin/env python3
"""Reproduce the BSD low-level extraction; upstream inputs are fetched separately.
Usage: python3 tests/file_transfer_zmodem_vendor.py /tmp/tab5-sync-zmodem.c /tmp/tab5-sync-zmodem.h
No CRC or platform dependencies from Synchronet are copied.
"""
from pathlib import Path
import hashlib
import re
import sys
root = Path(__file__).resolve().parents[1]
c = Path(sys.argv[1]).read_text()
h = Path(sys.argv[2]).read_text()
assert hashlib.sha256(c.encode()).hexdigest() == 'a9ae09a60b5b34d7add66a1f04c7a841a865bbc02c23ad94e2faebc3f64739fa'
assert hashlib.sha256(h.encode()).hexdigest() == 'd9167ce9b2472984eb8e7d41c86d1182b8281da6dae8fd8e323f86372bf4c976'
notice = c[:c.index('/* zmodem.c */')]
constants = h[h.index('#define ZBLOCKLEN'):h.index('typedef struct')]
# Only fixed header/packet primitive ranges; retain upstream comments/credit.
def section(start, end):
    return c[c.index(start):c.index(end)]
body = section('#if defined(_MSC_VER)', 'int zmodem_send_data(zmodem_t*')
body += section('int zmodem_send_pos_header(', 'int zmodem_send_zabort(')
body += section('int zmodem_rx(', 'int zmodem_recv_data(zmodem_t*')
body += section('int zmodem_recv_nibble(', '/*\n * receive any style header')
body = body.replace('char* xdigit', 'const char* xdigit').replace('register unsigned char*', 'unsigned char*')
body = body.replace('int result;\n\n\tif (zmodem_end_of_frame', 'int result = 0;\n\n\tif (zmodem_end_of_frame')
# The adapter owns committed offset. No primitive may acknowledge or advance it.
body = body.replace('\tzm->ack_file_pos += *len;\n', '')
# Bulk APIs were coupled to excluded LGPL CRC helpers: keep ordinary byte path.
a = body.index('\t\t/* Bulk fast path:')
b = body.index('\n\t\tc = zmodem_rx(zm);', a)
body = body[:a] + body[b:]
a = body.index('\twhile (l >= 4)')
b = body.index('\twhile (l > 0)', a)
body = body[:a] + body[b:]
body = body.replace('\tunsigned i;\n', '')
# No signed shift of a timeout, and no escaped end-marker in a CRC/header byte.
for prefix, indent in [('rxd_crc', '\t'), ('rxd_crc ', '\t')]:
    pass
body = re.sub(r'\trxd_crc  = zmodem_rx\(zm\);\n\trxd_crc \|= zmodem_rx\(zm\) << 8;\n\trxd_crc \|= zmodem_rx\(zm\) << 16;\n\trxd_crc \|= zmodem_rx\(zm\) << 24;', '\trxd_crc = 0;\n\tfor (unsigned shift = 0; shift < 32; shift += 8) {\n\t\tc = zmodem_rx(zm);\n\t\tif (c < 0 || c > 255) return FALSE;\n\t\trxd_crc |= uint32_t(c) << shift;\n\t}', body, count=0)
# In data receiver FALSE would look like bad packet; use negative error instead.
a = body.index('int zmodem_recv_data32(')
b = body.index('int zmodem_recv_data16(', a)
body = body[:a] + body[a:b].replace('return FALSE;', 'return CRCFAILED;') + body[b:]
body = body.replace('\trxd_crc  = zmodem_rx(zm) << 8;\n\trxd_crc |= zmodem_rx(zm);', '\tc = zmodem_rx(zm);\n\tif (c < 0 || c > 255) return FALSE;\n\trxd_crc = uint16_t(c) << 8;\n\tc = zmodem_rx(zm);\n\tif (c < 0 || c > 255) return FALSE;\n\trxd_crc |= uint16_t(c);')
# All low-level header/CRC bytes must be real bytes, not ZDLE frame markers.
body = body.replace('if (c < 0) {\n\t\t\tlprintf', 'if (c < 0 || c > 255) {\n\t\t\tlprintf')
a = body.index('BOOL zmodem_recv_bin32_header(')
body = body[:a] + body[a:].replace('if (c < 0)', 'if (c < 0 || c > 255)')
a = body.index('int zmodem_recv_data16(')
b = body.index('int zmodem_recv_nibble(', a)
part = body[a:b].replace('if (c < 0)\n\t\treturn c;', 'if (c < 0 || c > 255)\n\t\treturn CRCFAILED;')
body = body[:a] + part + body[b:]
body = body.replace('c = STRIPPED_PARITY(c);', 'if (c > 255) return INVHDR;\n\tc = STRIPPED_PARITY(c);')
preamble = '''// Derived from Synchronet zmodem.c/.h, commit
// 1a4f7d945537498aaae578f753d27ff110cb5daf. BSD-2-Clause.
// Tab5 changes: fixed headers only, bounded callback I/O, no stdio/platform/
// command/resume APIs, no premature ACK/offset mutation, checked CRC bytes.
// Included only by file_transfer_zmodem.cpp (not a separate translation unit).
namespace tab5_zmodem {
using uchar = unsigned char;
using ulong = unsigned long;
using BOOL = bool;
constexpr bool TRUE = true, FALSE = false;
constexpr int XON = 0x11, XOFF = 0x13;
constexpr int TIMEOUT = -1, INVHDR = -2, ABORTED = -3;
constexpr int SUBPKTOVERFLOW = -4, CRCFAILED = -5, INVALIDSUBPKT = -6;
constexpr int ZDLEESC = 0x8000, SEND_SUCCESS = 0, HDRLEN = 5;
constexpr int LOG_ERR = 0, LOG_DEBUG = 0, LOG_WARNING = 0, LOG_NOTICE = 0;
#define SET_PARITY(c) ((c) | 0x80)
#define STRIPPED_PARITY(c) ((c) & 0x7f)
'''
struct = '''
struct zmodem_t {
    void* cbdata = nullptr;
    int (*send_byte)(void*, uint8_t, unsigned) = nullptr;
    int (*recv_byte)(void*, unsigned) = nullptr;
    bool (*is_connected)(void*) = nullptr;
    bool (*is_cancelled)(void*) = nullptr;
    void (*flush)(void*) = nullptr;
    bool cancelled = false, escape_ctrl_chars = true, escape_telnet_iac = false;
    bool frame_in_transit = false, can_fcs_32 = true, want_fcs_16 = false;
    bool receive_32bit_data = false;
    unsigned send_timeout = 3;
    uint8_t rx_plain_tab[256] = {};
    uint8_t rxd_header[5] = {};
    uint32_t ack_file_pos = 0, rxd_header_pos = 0;
    uint64_t current_file_pos = 0;
    unsigned n_cans = 0;
    int last_sent = 0, rxd_header_len = 0;
};
static int lprintf(zmodem_t*, int, const char*, ...) { return 0; }
static const char* chr(int) { return ""; }
static bool is_connected(zmodem_t* zm) { return zm->is_connected(zm->cbdata); }
static bool is_cancelled(zmodem_t* zm) {
    return zm->cancelled || zm->is_cancelled(zm->cbdata);
}
static void zmodem_flush(zmodem_t* zm) { zm->flush(zm->cbdata); }
static void zmodem_build_rx_plain_tab(zmodem_t* zm) {
    for (unsigned c = 0; c < 256; ++c) {
        zm->rx_plain_tab[c] = c != ZDLE && c != XON && c != (XON | 0x80)
            && c != XOFF && c != (XOFF | 0x80)
            && !(zm->escape_ctrl_chars && (c & 0x60) == 0);
    }
}
// Independently implemented bitwise polynomial division; no upstream hash
// code, tables, macros or LGPL dependencies. CRC16 is direct-input CCITT.
static uint16_t ucrc16(uint8_t b, uint16_t crc) {
    crc ^= uint16_t(b) << 8;
    for (unsigned i = 0; i < 8; ++i)
        crc = uint16_t((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    return crc;
}
static uint32_t ucrc32(uint8_t b, uint32_t crc) {
    crc ^= b;
    for (unsigned i = 0; i < 8; ++i)
        crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    return crc;
}
static int zmodem_recv_raw(zmodem_t* zm) {
    if (is_cancelled(zm) || !is_connected(zm)) return ABORTED;
    int c = zm->recv_byte(zm->cbdata, 3);
    if (c < 0) return c == -1 ? TIMEOUT : ABORTED;
    if (c == ZDLE) {
        if (++zm->n_cans >= 5) { zm->cancelled = true; return ABORTED; }
    } else zm->n_cans = 0;
    return c;
}
'''
tail = '''
// Header-only parser: unlike upstream it NEVER consumes or ACKs ZFILE,
// ZSINIT, ZCOMMAND data, and cannot access the local filesystem.
static int zmodem_recv_header(zmodem_t* zm) {
    for (;;) {
        int c = zmodem_recv_raw(zm);
        if (c < 0) return c;
        if (STRIPPED_PARITY(c) != ZPAD) continue;
        do { c = zmodem_recv_raw(zm); } while (c >= 0 && STRIPPED_PARITY(c) == ZPAD);
        if (c < 0) return c;
        if (STRIPPED_PARITY(c) != ZDLE) continue;
        c = zmodem_rx(zm);
        if (c < 0) return c;
        bool good;
        switch (c) {
            case ZBIN: good = zmodem_recv_bin16_header(zm); zm->receive_32bit_data = false; break;
            case ZHEX: good = zmodem_recv_hex_header(zm); zm->receive_32bit_data = false; break;
            case ZBIN32: good = zmodem_recv_bin32_header(zm); zm->receive_32bit_data = true; break;
            default: return INVHDR; // no variable/RLE/TCP extensions
        }
        if (!good) return is_cancelled(zm) || !is_connected(zm) ? ABORTED : INVHDR;
        zm->rxd_header_pos = uint32_t(zm->rxd_header[1])
            | (uint32_t(zm->rxd_header[2]) << 8)
            | (uint32_t(zm->rxd_header[3]) << 16)
            | (uint32_t(zm->rxd_header[4]) << 24);
        return zm->rxd_header[0];
    }
}
#undef SET_PARITY
#undef STRIPPED_PARITY
} // namespace tab5_zmodem
'''
out = root / 'main/vendor_zmodem/classic_core.inc'
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(notice + preamble + constants + struct + body + tail)
licenses = root / 'licenses'
licenses.mkdir(exist_ok=True)
(licenses / 'ZMODEM-BSD-2-Clause.txt').write_text(notice)
print(out, 'generated')
