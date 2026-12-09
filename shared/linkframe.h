/*
 * linkframe - self-delimiting frames for a byte pipe that has no message
 *             boundaries of its own.
 *
 * SPDX-License-Identifier: MIT
 *
 * PLATFORM-FREE: standard C only - no operating system, vendor library,
 * allocation, input or output, or clock. The same file builds for the
 * Cortex-M7, the Cortex-M4 and the Linux side; a vendor header forks it.
 *
 *   short form      A5 5A | type | len        | payload | crc16
 *   extended form   A5 5A | type | FF | lo hi | payload | crc16
 *
 * len counts only the payload; 0xFF escapes to a 16-bit little-endian
 * length. The check is CRC-16/CCITT-FALSE, little-endian, over the type, the
 * length field as sent and the payload - not the sync bytes. Resync advances
 * ONE byte, never a flush; unknown types are counted. Frames cap at 1024
 * bytes, checked on encode and decode.
 * See docs/notes/shared/linkframe.md, "Why the format looks like this".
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

/*
 * WHAT EACH END DOES ABOUT THE CHECK FIELD, chosen per processor.
 *
 * The field is ALWAYS sent and ALWAYS computed by the sender; only the
 * receiver's policy is settable, so all nine pairings interoperate.
 * MANDATORY IS ZERO, so a zeroed structure is strict.
 *
 * IGNORED gives up resynchronization as well as integrity: the check is what
 * rejects a false `A5 5A` preamble inside payload data. Safe on a transport
 * that delivers whole frames, unsafe on a byte stream.
 * See docs/notes/shared/linkframe.md, "The check-field policy".
 */
enum linkf_crc_policy {
	/* Verify, and refuse a frame whose field disagrees. */
	LINKF_CRC_MANDATORY = 0,
	/* Verify, count the disagreement, and deliver the frame anyway.
	 * For a transport whose own integrity is already covered - which is
	 * the case here, where the exchange carries a hardware check - this
	 * keeps the error count as evidence without discarding data for it.
	 */
	LINKF_CRC_OPTIONAL = 1,
	/* Do not verify. The cheapest, and it gives up resynchronization as
	 * well as integrity - see above.
	 */
	LINKF_CRC_IGNORED = 2,
};

struct linkf_stats {
	/* Frames DELIVERED to the callback. Under OPTIONAL that includes the
	 * ones also counted in `crc_accepted_bad`.
	 * See docs/notes/shared/linkframe.md, "What the frames counter counts".
	 */
	uint32_t frames;
	uint32_t unknown_type;  /* of those, ones the callback did not claim */
	uint32_t crc_errors;    /* well-formed length, check field disagreed */
	uint32_t resyncs;       /* one-byte advances after a rejected position */
	uint32_t bad_length;    /* a length field that cannot be legal */
	uint32_t timeouts;      /* partial frames abandoned on an idle report */
	uint32_t dropped_bytes; /* bytes discarded by those timeouts */
	/* Delivered despite a disagreeing check field, which only OPTIONAL
	 * can produce. The number to watch when running that way: it is the
	 * data that would have been refused under MANDATORY.
	 */
	uint32_t crc_accepted_bad;
	/* Delivered without the field being computed at all, which only
	 * IGNORED can produce. Kept apart from the above so "we chose not to
	 * look" and "we looked and accepted it anyway" are different numbers.
	 */
	uint32_t crc_unchecked;
	/* Times the held bytes were squeezed down to make room at the back,
	 * about once per bufferful.
	 * See docs/notes/shared/linkframe.md, "Why compactions are counted".
	 */
	uint32_t compactions;

	/*
	 * How many times the parser was actually entered. Expected is about
	 * two per frame; far above that means the deferral is not holding.
	 * See docs/notes/shared/linkframe.md, "What parse_calls settles".
	 */
	uint32_t parse_calls;
};

struct linkf_rx {
	uint8_t *buf;
	size_t cap;
	/* The unparsed bytes are buf[head .. len). `head` exists so consuming
	 * a frame is arithmetic rather than a move; see the note above
	 * `compact` in linkframe.c for why this is not a ring buffer.
	 */
	size_t len;
	size_t head;

	/*
	 * How many held bytes the parser is waiting for before another
	 * attempt could do anything. Held bytes, not an index, so it is
	 * unaffected by the squeeze that moves them down. Zero is as safe as
	 * two: the parser resets this on every entry.
	 * See docs/notes/shared/linkframe.md, "Why the parser records need".
	 */
	size_t need;
	linkf_frame_fn cb;
	void *ctx;
	/* One of enum linkf_crc_policy. Zero is MANDATORY, so a structure
	 * that was never told is strict.
	 */
	uint8_t crc_policy;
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
 * Choose what this end does about the check field. Returns 1 when the policy
 * was taken and 0 when it was refused, which happens for a value that is not
 * one of the three - refused rather than clamped, because a clamp would pick
 * a policy nobody asked for and the caller would never know which.
 */
int linkf_rx_set_crc_policy(struct linkf_rx *rx, enum linkf_crc_policy p);
enum linkf_crc_policy linkf_rx_crc_policy(const struct linkf_rx *rx);

/* For reports: "mandatory", "optional", "ignored", or "unknown". */
const char *linkf_crc_policy_name(enum linkf_crc_policy p);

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
