/*
 * Copyright (c) 2003-2026 Rob Swindell
 * Copyright (c) 2005-2026 Stephen Hurd
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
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
 */

/*
 * Special thanks to Jacques Mattheij, formerly of Mattheij Computer Service,
 * and original author of zmtx/zmrx.
 */

// Derived from Synchronet zmodem.c/.h, commit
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
#define ZBLOCKLEN   1024        /* "true" Zmodem max subpacket length */

#define ZMAXHLEN    0x10        /* maximum header information length */
#define ZMAXSPLEN   0x400       /* maximum subpacket length */


#define ZPAD        0x2a        /* pad character; begins frames */
#define ZDLE        0x18        /* ctrl-x zmodem escape */
#define ZDLEE       0x58        /* escaped ZDLE */

#define ZBIN        0x41        /* binary frame indicator (CRC16) */
#define ZHEX        0x42        /* hex frame indicator */
#define ZBIN32      0x43        /* binary frame indicator (CRC32) */
#define ZBINR32     0x44        /* run length encoded binary frame (CRC32) */

#define ZVBIN       0x61        /* binary frame indicator (CRC16) */
#define ZVHEX       0x62        /* hex frame indicator */
#define ZVBIN32     0x63        /* binary frame indicator (CRC32) */
#define ZVBINR32    0x64        /* run length encoded binary frame (CRC32) */

#define ZRESC       0x7e        /* run length encoding flag / escape character */

/*
 * zmodem frame types
 */

#define ZRQINIT     0x00        /* request receive init (s->r) */
#define ZRINIT      0x01        /* receive init (r->s) */
#define ZSINIT      0x02        /* send init sequence (optional) (s->r) */
#define ZACK        0x03        /* ack to ZRQINIT ZRINIT or ZSINIT (s<->r) */
#define ZFILE       0x04        /* file name (s->r) */
#define ZSKIP       0x05        /* skip this file (r->s) */
#define ZNAK        0x06        /* last packet was corrupted (?) */
#define ZABORT      0x07        /* abort batch transfers (?) */
#define ZFIN        0x08        /* finish session (s<->r) */
#define ZRPOS       0x09        /* resume data transmission here (r->s) */
#define ZDATA       0x0a        /* data packet(s) follow (s->r) */
#define ZEOF        0x0b        /* end of file reached (s->r) */
#define ZFERR       0x0c        /* fatal read or write error detected (?) */
#define ZCRC        0x0d        /* request for file CRC and response (?) */
#define ZCHALLENGE  0x0e        /* security challenge (r->s) */
#define ZCOMPL      0x0f        /* request is complete (?) */
#define ZCAN        0x10        /* pseudo frame;
	                               other end cancelled session with 5* CAN */
#define ZFREECNT    0x11        /* request free bytes on file system (s->r) */
#define ZCOMMAND    0x12        /* issue command (s->r) */
#define ZSTDERR     0x13        /* output data to stderr (??) */

/*
 * ZDLE sequences
 */

#define ZCRCE       0x68        /* CRC next, frame ends, header packet follows */
#define ZCRCG       0x69        /* CRC next, frame continues nonstop */
#define ZCRCQ       0x6a        /* CRC next, frame continuous, ZACK expected */
#define ZCRCW       0x6b        /* CRC next, frame ends,       ZACK expected */
#define ZRUB0       0x6c        /* translate to rubout 0x7f */
#define ZRUB1       0x6d        /* translate to rubout 0xff */

/*
 * frame specific data.
 * entries are prefixed with their location in the header array.
 */

/*
 * Byte positions within header array
 */

#define FTYPE 0                 /* frame type */

#define ZF0 4                   /* First flags byte */
#define ZF1 3
#define ZF2 2
#define ZF3 1

#define ZP0 1                   /* Low order 8 bits of position */
#define ZP1 2
#define ZP2 3
#define ZP3 4                   /* High order 8 bits of file position */

/*
 * ZRINIT frame
 * zmodem receiver capability flags
 */

#define ZF0_CANFDX      0x01    /* Receiver can send and receive true full duplex */
#define ZF0_CANOVIO     0x02    /* receiver can receive data during disk I/O */
#define ZF0_CANBRK      0x04    /* receiver can send a break signal */
/* Bit 0x08 is contested: lrzsz and this header call it CANCRY (decrypt), but
   Forsberg's own rzsz calls it CANRLE, "receiver can decode RLE", and his DSZ
   sets it on every connection meaning exactly that.  We neither set nor honour
   it under either reading. */
#define ZF0_CANCRY      0x08    /* aka CANRLE -- see above; not implemented */
#define ZF0_CANLZW      0x10    /* Receiver can uncompress DONT USE */
#define ZF0_CANFC32     0x20    /* Receiver can use 32 bit Frame Check */
#define ZF0_ESCCTL      0x40    /* Receiver expects ctl chars to be escaped */
#define ZF0_ESC8        0x80    /* Receiver expects 8th bit to be escaped */

#define ZF1_CANVHDR     0x01    /* Variable headers OK */

/*
 * ZSINIT frame
 * zmodem sender capability
 */

#define ZF0_TESCCTL     0x40    /* Transmitter expects ctl chars to be escaped */
#define ZF0_TESC8       0x80    /* Transmitter expects 8th bit to be escaped */

#define ZATTNLEN        0x20    /* Max length of attention string */
#define ALTCOFF         ZF1     /* Offset to alternate canit string, 0 if not used */

/*
 * ZFILE frame
 */

/*
 * Conversion options one of these in ZF0
 */

#define ZF0_ZCBIN       1       /* Binary transfer - inhibit conversion */
#define ZF0_ZCNL        2       /* Convert NL to local end of line convention */
#define ZF0_ZCRESUM     3       /* Resume interrupted file transfer */

/*
 * Management include options, one of these ored in ZF1
 */

#define ZF1_ZMSKNOLOC   0x80    /* Skip file if not present at rx */
#define ZF1_ZMMASK      0x1f    /* Mask for the choices below */
#define ZF1_ZMNEWL      1       /* Transfer if source newer or longer */
#define ZF1_ZMCRC       2       /* Transfer if different file CRC or length */
#define ZF1_ZMAPND      3       /* Append contents to existing file (if any) */
#define ZF1_ZMCLOB      4       /* Replace existing file */
#define ZF1_ZMNEW       5       /* Transfer if source newer */
#define ZF1_ZMDIFF      6       /* Transfer if dates or lengths different */
#define ZF1_ZMPROT      7       /* Protect destination file */
#define ZF1_ZMCHNG      8       /* Change filename if destination exists */

/*
 * Transport options, one of these in ZF2
 */

#define ZF2_ZTNOR       0       /* no compression */
#define ZF2_ZTLZW       1       /* Lempel-Ziv compression */
#define ZF2_ZTRLE       3       /* Run Length encoding */

/*
 * Extended options for ZF3, bit encoded
 */

#define ZF3_ZCANVHDR    0x01    /* Variable headers OK */
                                /* Receiver window size override */
#define ZF3_ZRWOVR      0x04    /* byte position for receive window override/256 */
#define ZF3_ZXSPARS     0x40    /* encoding for sparse file operations */

/*
 * ZCOMMAND frame
 */

#define ZF0_ZCACK1      0x01    /* Acknowledge, then do command */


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
#if defined(_MSC_VER)
	#define ZMODEM_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
	#define ZMODEM_NOINLINE __attribute__((noinline))
#else
	#define ZMODEM_NOINLINE
#endif

static ZMODEM_NOINLINE int zmodem_send_raw_error(zmodem_t* zm, int result)
{
	lprintf(zm, LOG_ERR, "zmodem_send_raw ERROR: %d", result);
	return result;
}

static inline int zmodem_send_raw_fast(zmodem_t* zm, unsigned char ch)
{
	int result = zm->send_byte(zm->cbdata, ch, zm->send_timeout);

	if (result != SEND_SUCCESS)
		return zmodem_send_raw_error(zm, result);
	zm->last_sent = ch;
	return result;
}

/* Returns 0 on success */
int zmodem_send_raw(zmodem_t* zm, unsigned char ch)
{
	return zmodem_send_raw_fast(zm, ch);
}

/*
 * transmit a character ZDLE escaped
 */

int zmodem_send_esc(zmodem_t* zm, unsigned char c)
{
	int result;

	if ((result = zmodem_send_raw(zm, ZDLE)) != SEND_SUCCESS) {
		lprintf(zm, LOG_ERR, "%s ERROR: %d", __FUNCTION__, result);
		return result;
	}
	/*
	 * exclusive or; not an or so ZDLE becomes ZDLEE
	 */
	return zmodem_send_raw(zm, (uchar)(c ^ 0x40));
}

/*
 * transmit a character; ZDLE escaping if appropriate
 */

enum zmodem_tx_class {
	ZMODEM_TX_NORMAL        = 0,
	ZMODEM_TX_ESCAPE_ALWAYS = 1 << 0,
	ZMODEM_TX_ESCAPE_CTRL   = 1 << 1,
	ZMODEM_TX_ESCAPE_IAC    = 1 << 3,
};

/*
 * Classify bytes without a data-dependent decision tree.  Each byte has
 * exactly one class bit; zmodem_tx() masks that class against the escape
 * modes active for the current session and previous byte.
 */
#define TXN ZMODEM_TX_NORMAL
#define TXA ZMODEM_TX_ESCAPE_ALWAYS
#define TXC ZMODEM_TX_ESCAPE_CTRL
#define TXI ZMODEM_TX_ESCAPE_IAC
static const unsigned char zmodem_tx_classes[256] = {
	/* 00 */ TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC,
	/* 10 */ TXA, TXA, TXC, TXA, TXC, TXC, TXC, TXC, TXA, TXC, TXC, TXC, TXC, TXC, TXC, TXC,
	/* 20 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* 30 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* 40 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* 50 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* 60 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* 70 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* 80 */ TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC,
	/* 90 */ TXA, TXA, TXC, TXA, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC, TXC,
	/* A0 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* B0 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* C0 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* D0 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* E0 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN,
	/* F0 */ TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXN, TXI,
};
#undef TXN
#undef TXA
#undef TXC
#undef TXI

/*
 * The escape modes remain fixed throughout a data subpacket, so a data sender
 * computes this mask once and reuses it for every byte.
 */
static inline unsigned zmodem_tx_active(const zmodem_t* zm)
{
	unsigned escape_ctrl = !!zm->escape_ctrl_chars;

	return ZMODEM_TX_ESCAPE_ALWAYS
	    | (escape_ctrl * ZMODEM_TX_ESCAPE_CTRL)
	    | (!!zm->escape_telnet_iac * ZMODEM_TX_ESCAPE_IAC);
}

static ZMODEM_NOINLINE int zmodem_tx_non_normal(zmodem_t* zm, unsigned char c, unsigned action)
{
	int result;

	if (action == ZMODEM_TX_ESCAPE_IAC) {
		if ((result = zmodem_send_raw_fast(zm, ZDLE)) != SEND_SUCCESS)
			return result;
		return zmodem_send_raw_fast(zm, ZRUB1);
	}
	return zmodem_send_esc(zm, c);
}
#undef ZMODEM_NOINLINE

static inline int zmodem_tx_masked(zmodem_t* zm, unsigned char c, unsigned active)
{
	unsigned action = zmodem_tx_classes[c] & active;

	if (action != ZMODEM_TX_NORMAL)
		return zmodem_tx_non_normal(zm, c, action);
	return zmodem_send_raw_fast(zm, c);
}

int zmodem_tx(zmodem_t* zm, unsigned char c)
{
	return zmodem_tx_masked(zm, c, zmodem_tx_active(zm));
}

/**********************************************/
/* Output single byte as two hex ASCII digits */
/**********************************************/
int zmodem_send_hex(zmodem_t* zm, uchar val)
{
	const char* xdigit = "0123456789abcdef";
	int   result;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__ " %02X",val);

	if ((result = zmodem_send_raw(zm, xdigit[val >> 4])) != SEND_SUCCESS)
		return result;
	return zmodem_send_raw(zm, xdigit[val & 0xf]);
}

int zmodem_send_padded_zdle(zmodem_t* zm)
{
	int result;

	if ((result = zmodem_send_raw(zm, ZPAD)) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_send_raw(zm, ZPAD)) != SEND_SUCCESS)
		return result;
	return zmodem_send_raw(zm, ZDLE);
}

/*
 * transmit a hex header.
 * these routines use tx_raw because we're sure that all the
 * characters are not to be escaped.
 */
int zmodem_send_hex_header(zmodem_t* zm, unsigned char * p)
{
	int                i;
	int                result;
	uchar              type = *p;
	unsigned short int crc;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__ " %s", chr(type));

	if ((result = zmodem_send_padded_zdle(zm)) != SEND_SUCCESS)
		return result;

	if ((result = zmodem_send_raw(zm, ZHEX)) != SEND_SUCCESS)
		return result;

	/*
	 * initialise the crc
	 */

	crc = 0;

	/*
	 * transmit the header
	 */

	for (i = 0; i < HDRLEN; i++) {
		if ((result = zmodem_send_hex(zm, *p)) != SEND_SUCCESS)
			return result;
		crc = ucrc16(*p, crc);
		p++;
	}

	/*
	 * update the crc as though it were zero
	 */

	/*
	 * transmit the crc
	 */

	if ((result = zmodem_send_hex(zm, (uchar)(crc >> 8))) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_send_hex(zm, (uchar)(crc & 0xff))) != SEND_SUCCESS)
		return result;

	/*
	 * end of line sequence
	 */

	if ((result = zmodem_send_raw(zm, '\r')) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_send_raw(zm, '\n')) != SEND_SUCCESS)  /* FDSZ sends 0x8a instead of 0x0a */
		return result;

	if (type != ZACK && type != ZFIN)
		result = zmodem_send_raw(zm, XON);

	zmodem_flush(zm);

	return result;
}

/*
 * Send ZMODEM binary header hdr
 */

int zmodem_send_bin32_header(zmodem_t* zm, unsigned char * p)
{
	int      i;
	int      result;
	uint32_t crc;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__ " %s", chr(*p));

	if ((result = zmodem_send_padded_zdle(zm)) != SEND_SUCCESS)
		return result;

	if ((result = zmodem_send_raw(zm, ZBIN32)) != SEND_SUCCESS)
		return result;

	crc = 0xffffffffL;

	for (i = 0; i < HDRLEN; i++) {
		crc = ucrc32(*p, crc);
		if ((result = zmodem_tx(zm, *p++)) != SEND_SUCCESS)
			return result;
	}

	crc = ~crc;

	if ((result = zmodem_tx(zm, (uchar)((crc) & 0xff))) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_tx(zm, (uchar)((crc >>  8) & 0xff))) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_tx(zm, (uchar)((crc >> 16) & 0xff))) != SEND_SUCCESS)
		return result;
	return zmodem_tx(zm, (uchar)((crc >> 24) & 0xff));
}

int zmodem_send_bin16_header(zmodem_t* zm, unsigned char * p)
{
	int          i;
	int          result;
	unsigned int crc;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__ " %s", chr(*p));

	if ((result = zmodem_send_padded_zdle(zm)) != SEND_SUCCESS)
		return result;

	if ((result = zmodem_send_raw(zm, ZBIN)) != SEND_SUCCESS)
		return result;

	crc = 0;

	for (i = 0; i < HDRLEN; i++) {
		crc = ucrc16(*p, crc);
		if ((result = zmodem_tx(zm, *p++)) != SEND_SUCCESS)
			return result;
	}

	if ((result = zmodem_tx(zm, (uchar)(crc >> 8))) != SEND_SUCCESS)
		return result;
	return zmodem_tx(zm, (uchar)(crc & 0xff));
}


/*
 * transmit a header using either hex 16 bit crc or binary 32 bit crc
 * depending on the receivers capabilities
 * we dont bother with variable length headers. I dont really see their
 * advantage and they would clutter the code unneccesarily
 */

int zmodem_send_bin_header(zmodem_t* zm, unsigned char * p)
{
	if (zm->can_fcs_32 && !zm->want_fcs_16)
		return zmodem_send_bin32_header(zm, p);
	return zmodem_send_bin16_header(zm, p);
}

/*
 * data subpacket transmission
 */

int zmodem_send_data32(zmodem_t* zm, uchar subpkt_type, unsigned char * p, size_t l)
{
	int      result;
	uint32_t crc;
	unsigned active;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__ " %s (%u bytes)", chr(subpkt_type), l);

	active = zmodem_tx_active(zm);
	crc    = 0xffffffffl;

	while (l > 0) {
		crc = ucrc32(*p, crc);
		if ((result = zmodem_tx_masked(zm, *p++, active)) != SEND_SUCCESS)
			return result;
		l--;
	}

	crc = ucrc32(subpkt_type, crc);

	if ((result = zmodem_send_raw(zm, ZDLE)) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_send_raw(zm, subpkt_type)) != SEND_SUCCESS)
		return result;

	crc = ~crc;

	if ((result = zmodem_tx_masked(zm, (uchar) ((crc) & 0xff), active)) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_tx_masked(zm, (uchar) ((crc >> 8) & 0xff), active)) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_tx_masked(zm, (uchar) ((crc >> 16) & 0xff), active)) != SEND_SUCCESS)
		return result;
	return zmodem_tx_masked(zm, (uchar) ((crc >> 24) & 0xff), active);
}

int zmodem_send_data16(zmodem_t* zm, uchar subpkt_type, unsigned char * p, size_t l)
{
	int            result;
	unsigned short crc;
	unsigned       active;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__ " %s (%u bytes)", chr(subpkt_type), l);

	active = zmodem_tx_active(zm);
	crc    = 0;

	while (l > 0) {
		crc = ucrc16(*p, crc);
		if ((result = zmodem_tx_masked(zm, *p++, active)) != SEND_SUCCESS)
			return result;
		l--;
	}

	crc = ucrc16(subpkt_type, crc);

	if ((result = zmodem_send_raw(zm, ZDLE)) != SEND_SUCCESS)
		return result;
	if ((result = zmodem_send_raw(zm, subpkt_type)) != SEND_SUCCESS)
		return result;

	if ((result = zmodem_tx_masked(zm, (uchar)(crc >> 8), active)) != SEND_SUCCESS)
		return result;
	return zmodem_tx_masked(zm, (uchar)(crc & 0xff), active);
}

BOOL zmodem_end_of_frame(int subpkt_type)
{
	return subpkt_type == ZCRCW || subpkt_type == ZCRCE;
}

/*
 * send a data subpacket using crc 16 or crc 32 as desired by the receiver
 */

int zmodem_send_data_subpkt(zmodem_t* zm, uchar subpkt_type, unsigned char* data, size_t len)
{
	int result = 0;

	if (zmodem_end_of_frame(subpkt_type))
		zm->frame_in_transit = FALSE;
	else    /* other subpacket (mid-frame) */
		zm->frame_in_transit = TRUE;

	if (!zm->want_fcs_16 && zm->can_fcs_32) {
		if ((result = zmodem_send_data32(zm, subpkt_type, data, len)) != SEND_SUCCESS)
			return result;
	}
	else {
		if ((result = zmodem_send_data16(zm, subpkt_type, data, len)) != SEND_SUCCESS)
			return result;
	}

	if (subpkt_type == ZCRCW)
		result = zmodem_send_raw(zm, XON);

	zmodem_flush(zm);

	return result;
}

int zmodem_send_pos_header(zmodem_t* zm, int type, uint32_t pos, BOOL hex)
{
	uchar header[5];

	lprintf(zm, LOG_DEBUG, "%lu %s %s", (ulong)pos, __FUNCTION__, chr(type));
	header[0]   = type;
	header[ZP0] = (uchar) (pos        & 0xff);
	header[ZP1] = (uchar)((pos >>  8) & 0xff);
	header[ZP2] = (uchar)((pos >> 16) & 0xff);
	header[ZP3] = (uchar)((pos >> 24) & 0xff);

	if (hex)
		return zmodem_send_hex_header(zm, header);
	else
		return zmodem_send_bin_header(zm, header);
}

int zmodem_send_ack(zmodem_t* zm, uint32_t pos)
{
	return zmodem_send_pos_header(zm, ZACK, pos, /* Hex? */ TRUE);
}

int zmodem_send_zfin(zmodem_t* zm)
{
	unsigned char zfin_header[] = { ZFIN, 0, 0, 0, 0 };

	lprintf(zm, LOG_NOTICE, "Finishing Session (Sending ZFIN)");
	return zmodem_send_hex_header(zm, zfin_header);
}

int zmodem_rx(zmodem_t* zm)
{
	int c;

	/*
	 * outer loop for ever so for sure something valid
	 * will come in; a timeout will occur or a session abort
	 * will be received.
	 */

	while (is_connected(zm) && !is_cancelled(zm)) {

		do {
			c = zmodem_recv_raw(zm);
			if (c >= 0 && zm->rx_plain_tab[c])
				return c;           /* the common case, by a wide margin */
			switch (c) {
				case ZDLE:
					break;
				case XON:
				case XON | 0x80:
				case XOFF:
				case XOFF | 0x80:
					lprintf(zm, LOG_WARNING, "%lu Dropping flow ctrl char: %s"
					        , (ulong)zm->current_file_pos, chr(c));
					continue;
				default:
					if (c < 0)
						return c;
					/*
					 * if all control characters should be escaped and
					 * this one wasn't then its spurious and should be dropped.
					 */
					if (zm->escape_ctrl_chars && (c >= 0) && (c & 0x60) == 0) {
						lprintf(zm, LOG_WARNING, "%lu Dropping unescaped ctrl char: %s"
						        , (ulong)zm->current_file_pos, chr(c));
						continue;
					}
					/*
					 * normal character; return it.
					 */
					return c;
			}
			break;
		} while (!is_cancelled(zm));

		/*
		 * ZDLE encoded sequence or session abort.
		 * (or something illegal; then back to the top)
		 */

		while (!is_cancelled(zm)) {

			switch (c = zmodem_recv_raw(zm)) {
				case XON:
				case XON | 0x80:
				case XOFF:
				case XOFF | 0x80:
				case ZDLE:
					lprintf(zm, LOG_WARNING, "%lu Dropping escaped flow ctrl char: %s"
					        , (ulong)zm->current_file_pos, chr(c));
					continue;
				/*
				 * these four are really nasty.
				 * for convenience we just change them into
				 * special characters by setting a bit outside the
				 * first 8. that way they can be recognized and still
				 * be processed as characters by the rest of the code.
				 */
				case ZCRCE:
				case ZCRCG:
				case ZCRCQ:
				case ZCRCW:
//					lprintf(zm,LOG_DEBUG, "%lu Encoding data subpacket type: %s", (ulong)zm->current_file_pos, chr(c));
					return c | ZDLEESC;
				case ZRUB0:
					return 0x7f;
				case ZRUB1:
					return 0xff;
				default:
					if (c < 0)
						return c;

					if (zm->escape_ctrl_chars && (c & 0x60) == 0) {
						/*
						 * a not escaped control character; probably
						 * something from a network. just drop it.
						 */
						lprintf(zm, LOG_WARNING, "%lu Dropping unescaped ctrl char: %s"
						        , (ulong)zm->current_file_pos, chr(c));
						continue;
					}
					/*
					 * legitimate escape sequence.
					 * rebuild the original and return it.
					 */
					if ((c & 0x60) == 0x40) {
						return c ^ 0x40;
					}
					lprintf(zm, LOG_WARNING, "%lu Illegal sequence: ZDLE %s"
					        , (ulong)zm->current_file_pos, chr(c));
					break;
			}
			break;
		}
	}

	/*
	 * not reached (unless canceled).
	 */

	return ABORTED;
}

/*
 * receive a data subpacket as dictated by the last received header.
 * return 2 with correct packet and end of frame
 * return 1 with correct packet frame continues
 * return 0 with incorrect frame.
 * return TIMEOUT with a timeout
 * if an acknowledgment is requested it is generated automatically
 * here.
 */

/*
 * data subpacket reception
 */

int zmodem_recv_data32(zmodem_t* zm, unsigned char * p, unsigned maxlen, unsigned* len, int* type)
{
	int      c;
	uint32_t rxd_crc;
	uint32_t crc;
	int      subpkt_type;

//	lprintf(zm,LOG_DEBUG, __FUNCTION___);

	*type = INVALIDSUBPKT;
	crc = 0xffffffffl;

	do {

		c = zmodem_rx(zm);

		if (c < 0)
			return c;

		if (c > 0xff)
			break;

		if (*len >= maxlen) {
			lprintf(zm, LOG_ERR, "%lu Subpacket OVERFLOW (%u >= %u)", (ulong)zm->ack_file_pos, *len, maxlen);
			return SUBPKTOVERFLOW;
		}
		crc = ucrc32(c, crc);
		*p++ = c;
		(*len)++;
	} while (1);

	subpkt_type = c & 0xff;
	*type = subpkt_type;

	crc = ucrc32(subpkt_type, crc);

	crc = ~crc;

	rxd_crc = 0;
	for (unsigned shift = 0; shift < 32; shift += 8) {
		c = zmodem_rx(zm);
		if (c < 0 || c > 255) return CRCFAILED;
		rxd_crc |= uint32_t(c) << shift;
	}

	if (rxd_crc != crc) {
		lprintf(zm, LOG_DEBUG, "%lu %s CRC ERROR (%08X, expected: %08X) Bytes=%u, subpacket type=%s"
		        , (ulong)zm->ack_file_pos, __FUNCTION__, rxd_crc, crc, *len, chr(subpkt_type));
		return CRCFAILED;
	}
//	lprintf(zm,LOG_DEBUG, "%lu %s GOOD CRC: %08lX (Bytes=%u, subpacket type=%s)"
//		,(ulong)zm->ack_file_pos, __FUNCTION__, crc, *len, chr(subpkt_type));


	return subpkt_type;
}

int zmodem_recv_data16(zmodem_t* zm, unsigned char* p, unsigned maxlen, unsigned* len, int* type)
{
	int            c;
	int            subpkt_type;
	unsigned short crc;
	unsigned short rxd_crc;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__);

	crc = 0;
	*type = INVALIDSUBPKT;

	do {
		c = zmodem_rx(zm);

		if (c < 0)
			return c;

		if (c > 0xff)
			break;

		if (*len >= maxlen)
			return SUBPKTOVERFLOW;
		crc = ucrc16(c, crc);
		*p++ = c;
		(*len)++;
	} while (1);

	subpkt_type = c & 0xff;
	*type = subpkt_type;

	crc = ucrc16(subpkt_type, crc);

	c = zmodem_rx(zm);
	if (c < 0 || c > 255)
		return CRCFAILED;
	rxd_crc  = c << 8;
	c = zmodem_rx(zm);
	if (c < 0 || c > 255)
		return CRCFAILED;
	rxd_crc |= c;

	if (rxd_crc != crc) {
		lprintf(zm, LOG_DEBUG, "%lu %s CRC ERROR (%04hX, expected: %04hX) Bytes=%u, subpacket type=%s"
		        , (ulong)zm->ack_file_pos, __FUNCTION__, rxd_crc, crc, *len, chr(subpkt_type));
		return CRCFAILED;
	}
//	lprintf(zm,LOG_DEBUG, "%lu %s GOOD CRC: %04hX (Bytes=%d, subpacket type=%s)"
//		,(ulong)zm->ack_file_pos, __FUNCTION__, crc, *len, chr(subpkt_type));


	return subpkt_type;
}

int zmodem_recv_nibble(zmodem_t* zm)
{
	int c;

	c = zmodem_rx(zm);

	if (c < 0)
		return c;

	if (c > 255) return INVHDR;
	c = STRIPPED_PARITY(c);
	if (c > '9') {
		if (c < 'a' || c > 'f') {
			/*
			 * illegal hex; different than expected.
			 * we might as well time out.
			 */
			return -1;
		}

		c -= 'a' - 10;
	}
	else {
		if (c < '0') {
			/*
			 * illegal hex; different than expected.
			 * we might as well time out.
			 */
			return -1;
		}
		c -= '0';
	}

	return c;
}

int zmodem_recv_hex(zmodem_t* zm)
{
	int n1;
	int n0;
	int ret;

	n1 = zmodem_recv_nibble(zm);
	if (n1 < 0)
		return n1;
	n0 = zmodem_recv_nibble(zm);
	if (n0 < 0)
		return n0;

	// coverity[overflow:SUPPRESS]
	ret = (n1 << 4) | n0;

//	lprintf(zm,LOG_DEBUG, __FUNCTION__ " returning: 0x%02X", ret);

	return ret;
}

/*
 * receive routines for each of the six different styles of header.
 * each of these leaves zm->rxd_header_len set to 0 if the end result is
 * not a valid header.
 */

BOOL zmodem_recv_bin16_header(zmodem_t* zm)
{
	int                c;
	int                n;
	unsigned short int crc;
	unsigned short int rxd_crc;

//	lprintf(zm ,LOG_DEBUG, __FUNCTION__);

	crc = 0;

	for (n = 0; n < HDRLEN; n++) {
		c = zmodem_rx(zm);
		if (c < 0 || c > 255) {
			lprintf(zm, LOG_WARNING, "%lu %s ERROR: %s"
			        , (ulong)zm->current_file_pos, __FUNCTION__, chr(c));
			return FALSE;
		}
		crc = ucrc16(c, crc);
		zm->rxd_header[n] = c;
	}

	c = zmodem_rx(zm);
	if (c < 0 || c > 255) return FALSE;
	rxd_crc = uint16_t(c) << 8;
	c = zmodem_rx(zm);
	if (c < 0 || c > 255) return FALSE;
	rxd_crc |= uint16_t(c);

	if (rxd_crc != crc) {
		lprintf(zm, LOG_WARNING, "%lu %s CRC ERROR: 0x%hX, expected: 0x%hX"
		        , (ulong)zm->ack_file_pos, __FUNCTION__, rxd_crc, crc);
		return FALSE;
	}
//	lprintf(zm,LOG_DEBUG, "%lu %s GOOD CRC: %04hX", __FUNCTION__
//		,(ulong)zm->ack_file_pos, __FUNCTION__, crc);

	zm->rxd_header_len = n;

	return TRUE;
}

/* Read one byte of the CR/LF sequence that terminates a hex header.  That
   terminator is framing, not data: it is sent unescaped even when ESCCTL has
   been negotiated -- a hex header is built from printable characters plus
   CR/LF precisely so it survives a control-character-hostile link.  So it must
   NOT go through zmodem_rx(), whose ESCCTL filter would drop it as an
   unescaped control character and leave the header unterminated (a receiver
   configured with EscapeCtrlChars would then time out on every hex header).
   Flow-control bytes are skipped here the way zmodem_rx() skips them. */
static int zmodem_recv_hex_eol(zmodem_t* zm)
{
	int c;

	do {
		c = zmodem_recv_raw(zm);
	} while (c == XON || c == (XON | 0x80) || c == XOFF || c == (XOFF | 0x80));
	return c;
}

BOOL zmodem_recv_hex_header(zmodem_t* zm)
{
	int                c;
	int                i;
	unsigned short int crc = 0;
	unsigned short int rxd_crc;

//	lprintf(zm, LOG_DEBUG, __FUNCTION__);

	for (i = 0; i < HDRLEN; i++) {
		c = zmodem_recv_hex(zm);
		if (c < 0)
			return FALSE;
		crc = ucrc16(c, crc);

		zm->rxd_header[i] = c;
	}

	/*
	 * receive the crc
	 */

	c = zmodem_recv_hex(zm);

	if (c < 0)
		return FALSE;

	rxd_crc = c << 8;

	c = zmodem_recv_hex(zm);

	if (c < 0)
		return FALSE;

	rxd_crc |= c;

	if (rxd_crc == crc) {
//		lprintf(zm,LOG_DEBUG, "%s GOOD CRC: %04hX", __FUNCTION__, crc);
		zm->rxd_header_len = i;
	}
	else {
		lprintf(zm, LOG_WARNING, "%s CRC ERROR: 0x%hX, expected: 0x%hX"
		        , __FUNCTION__, rxd_crc, crc);
		return FALSE;
	}

	/*
	 * drop the end of line sequence after a hex header
	 */
	c = zmodem_recv_hex_eol(zm);
	if (c == '\r' || c == SET_PARITY('\r')) { // CR with Even Parity (Tera Term's ZMODEM sends this)
		/*
		 * both bytes are expected when the first received is a CR
		 */
		c = zmodem_recv_hex_eol(zm);  /* drop LF */
	}
	if (c != '\n' && c != SET_PARITY('\n')) { // LF with Odd Parity
		lprintf(zm, LOG_ERR, "%s HEX header not terminated with LF: %s"
		        , __FUNCTION__, chr(c));
		return FALSE;
	}

	return TRUE;
}

BOOL zmodem_recv_bin32_header(zmodem_t* zm)
{
	int      c;
	int      n;
	uint32_t crc;
	uint32_t rxd_crc;

//	lprintf(zm,LOG_DEBUG,"recv_bin32_header");

	crc = 0xffffffffL;

	for (n = 0; n < HDRLEN; n++) {
		c = zmodem_rx(zm);
		if (c < 0 || c > 255)
			return FALSE;
		crc = ucrc32(c, crc);
		zm->rxd_header[n] = c;
	}

	crc = ~crc;

	rxd_crc = 0;
	for (unsigned shift = 0; shift < 32; shift += 8) {
		c = zmodem_rx(zm);
		if (c < 0 || c > 255) return FALSE;
		rxd_crc |= uint32_t(c) << shift;
	}

	if (rxd_crc != crc) {
		lprintf(zm, LOG_WARNING, "%lu %s CRC ERROR (%08X, expected: %08X)"
		        , (ulong)zm->ack_file_pos, __FUNCTION__, rxd_crc, crc);
		return FALSE;
	}
//	lprintf(zm,LOG_DEBUG, "%lu %s GOOD CRC: %08lX", (ulong)zm->ack_file_pos, __FUNCTION__, crc);

	zm->rxd_header_len = n;
	return TRUE;
}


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
