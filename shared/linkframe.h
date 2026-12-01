/*
 * linkframe - self-delimiting frames for a byte pipe that has no message
 *             boundaries of its own.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHY THIS EXISTS. The channel to the application processor is a character
 * device: bytes in, bytes out, no record boundaries. Everything above it needs
 * messages. So the messages carry their own boundaries.
 *
 * PLATFORM-FREE, AND THAT IS A RULE RATHER THAN A DESCRIPTION. Standard C
 * only. No real-time operating system, no vendor library, no allocation, no
 * input or output of its own, and no clock. It cannot read a timer, which is
 * why the inter-frame timeout is something the CALLER reports by calling
 * linkf_rx_idle() - see the note on that function.
 *
 * ONE IMPLEMENTATION, THREE PLACES, AND THAT IS THE POINT. This same file
 * compiles unchanged for all of:
 *
 *   the Cortex-M7   acquisition and signal processing
 *   the Cortex-M4   hard real time
 *   the application processor's Linux side, as an ordinary object file
 *
 * A wire format implemented once cannot disagree with itself. Implemented
 * three times it eventually does, in a way that appears as a corrupt frame
 * from whichever end is not being debugged. So the Linux side links this
 * object rather than reimplementing the format - and the reason the rule
 * above is absolute is that the moment this file needs a vendor header, the
 * side that cannot supply it has to fork.
 *
 * There is a Python mirror in the host tooling, for test scripts and bench
 * work where linking C is a nuisance. It is deliberately NOT the reference:
 * its test suite cross-checks it against vectors produced by THIS code, so a
 * divergence is a test failure rather than a field mystery.
 *
 * THE WIRE FORMAT
 *
 *   short form      A5 5A | type | len        | payload | crc16
 *   extended form   A5 5A | type | FF | lo hi | payload | crc16
 *
 *   len is the payload length in bytes, and counts ONLY the payload - not the
 *   header and not the check field. A short length of 0xFF is not a length;
 *   it escapes to a 16-bit little-endian length in the two bytes that follow.
 *
 *   The check field is CRC-16/CCITT-FALSE, little-endian on the wire. It
 *   covers the type byte, the length field exactly as transmitted (one byte
 *   or three), and the payload. It does NOT cover the two synchronization
 *   bytes, which are fixed and therefore carry no information to protect.
 *
 * FOUR PROPERTIES, AND THEY ONLY WORK TOGETHER
 *
 *   1. The length is explicit, so a receiver can SKIP a frame type it does
 *      not know instead of being derailed by it. This is what lets a new
 *      message type be added without a flag day.
 *   2. Resynchronization advances exactly ONE byte. Never flush the buffer:
 *      a real frame can begin inside the bytes you just rejected, and
 *      throwing them away turns one corrupt frame into two lost ones.
 *   3. An inter-frame idle period bounds a partial frame, so a truncated
 *      transmission cannot wedge the parser until the next reboot.
 *   4. Unknown types are COUNTED. "We are ignoring something" has to be
 *      visible, or a version mismatch looks like silence.
 *
 * ON LENGTHS. The transport caps a single exchange at 1024 bytes, so the
 * largest frame is 1024 and the largest payload is that minus the extended
 * form's eight bytes of overhead. Both caps are checked on encode AND on
 * decode; a length that cannot fit is a protocol error, not something to
 * clamp into range.
 */

#ifndef LINKFRAME_H
#define LINKFRAME_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINKF_SYNC0        0xA5u
#define LINKF_SYNC1        0x5Au
#define LINKF_LEN_ESCAPE   0xFFu

/* The transport's own per-exchange ceiling. Everything else derives from it. */
#define LINKF_MAX_FRAME    1024u

/* sync(2) + type(1) + escape(1) + len16(2) + crc(2) */
#define LINKF_OVERHEAD_EXT 8u
/* sync(2) + type(1) + len8(1) + crc(2) */
#define LINKF_OVERHEAD_SHORT 6u

#define LINKF_MAX_PAYLOAD  (LINKF_MAX_FRAME - LINKF_OVERHEAD_EXT)  /* 1016 */
#define LINKF_SHORT_MAX    254u   /* 0xFF is the escape, so 0xFE is the most */

/* Return codes. Negative is failure, and each one names a distinct cause so
 * that a caller can report WHICH rule was broken rather than "bad frame". */
#define LINKF_OK            0
#define LINKF_E_TOO_LONG   (-1)   /* payload exceeds LINKF_MAX_PAYLOAD */
#define LINKF_E_NO_ROOM    (-2)   /* the destination buffer is too small */
#define LINKF_E_ARG        (-3)   /* a null pointer where one is required */

/* ---------------------------------------------------------------- checksum */

/*
 * CRC-16/CCITT-FALSE: polynomial 0x1021, initial value 0xFFFF, no input or
 * output reflection, no final exclusive-or.
 *
 * The standard check value for this variant is 0x29B1 over the nine bytes
 * "123456789", and linkf_selftest() asserts exactly that. A checksum without
 * a published test vector is a guess that agrees with itself.
 *
 * COMPUTED FROM A TABLE, one byte at a time, since 2026-12-01.
 * `linkf_crc16_bitwise` below is the same function taken a bit at a time and
 * is the DEFINITION the table is checked against - `linkf_selftest` rebuilds
 * all 256 entries from it and compares, so the table cannot drift from the
 * polynomial without a selftest failure. It is exported for that reason and
 * is not meant for ordinary use; it is eight times the work.
 */
uint16_t linkf_crc16(const uint8_t *data, size_t len);
uint16_t linkf_crc16_update(uint16_t crc, const uint8_t *data, size_t len);
uint16_t linkf_crc16_bitwise(uint16_t crc, const uint8_t *data, size_t len);

/* ------------------------------------------------------------------ encode */

/*
 * Build one frame into out[0 .. out_cap-1].
 *
 * Chooses the short form when the payload fits it, so that small frames stay
 * small. Writes the produced length through out_len on success.
 */
int linkf_encode(uint8_t type, const void *payload, size_t payload_len,
                 uint8_t *out, size_t out_cap, size_t *out_len);

/* How many bytes linkf_encode will produce for a payload of this size. */
size_t linkf_encoded_size(size_t payload_len);

/* ------------------------------------------------------------------ decode */

/*
 * Called for each complete frame whose check field verified.
 *
 * RETURN 1 IF YOU RECOGNIZED THE TYPE, 0 IF YOU DID NOT. The framer cannot
 * know which types mean something to this application, so it asks. Returning
 * 0 increments the unknown-type counter, which is what makes a version
 * mismatch visible instead of silent.
 */
typedef int (*linkf_frame_fn)(void *ctx, uint8_t type,
                              const uint8_t *payload, uint16_t payload_len);

struct linkf_stats {
	uint32_t frames;        /* complete frames with a good check field */
	uint32_t unknown_type;  /* of those, ones the callback did not claim */
	uint32_t crc_errors;    /* well-formed length, check field disagreed */
	uint32_t resyncs;       /* one-byte advances after a rejected position */
	uint32_t bad_length;    /* a length field that cannot be legal */
	uint32_t timeouts;      /* partial frames abandoned on an idle report */
	uint32_t dropped_bytes; /* bytes discarded by those timeouts */
};

struct linkf_rx {
	uint8_t *buf;
	size_t cap;
	size_t len;
	linkf_frame_fn cb;
	void *ctx;
	struct linkf_stats stats;
};

/*
 * buf must be at least LINKF_MAX_FRAME bytes, because the parser holds a
 * whole frame before delivering it. Passing less is rejected.
 */
int linkf_rx_init(struct linkf_rx *rx, uint8_t *buf, size_t cap,
                  linkf_frame_fn cb, void *ctx);

/* Feed received bytes. Complete frames are delivered through the callback
 * before this returns. Safe to call with any chunking, including one byte at
 * a time: a frame split across calls is reassembled. */
void linkf_rx_feed(struct linkf_rx *rx, const uint8_t *data, size_t len);

/*
 * Tell the parser that the inter-frame idle period has elapsed.
 *
 * THIS IS THE ONE PLACE A PARTIAL FRAME IS DISCARDED RATHER THAN SHIFTED, and
 * the distinction matters. A bad check field means the bytes might still
 * contain a real frame starting one position later, so those are shifted. An
 * idle gap means the sender genuinely stopped mid-frame, so the held bytes are
 * stale and keeping them would only delay the next good frame.
 *
 * The caller owns the clock and decides what "idle" means. The library does
 * not call a timer, because it is compiled for targets that disagree about
 * what one is.
 */
void linkf_rx_idle(struct linkf_rx *rx);

/* ---------------------------------------------------------------- selftest */

/*
 * Exercises the encoder, the decoder and the checksum against known vectors,
 * INCLUDING the cases that must fail: truncation, a corrupted check field, an
 * unknown type, a mid-frame resynchronization, and illegal lengths.
 *
 * Returns the number of failures, so zero is a pass. Writes nothing and
 * allocates nothing, so it is safe to call from firmware startup.
 */
int linkf_selftest(void);

/*
 * Names the FIRST failing case after linkf_selftest() returns non-zero, and
 * is NULL after a pass. A count tells you that something broke; this tells
 * you what, which is the difference between a useful failure and a puzzle.
 */
extern const char *linkf_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* LINKFRAME_H */
