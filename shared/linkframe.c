/*
 * linkframe - implementation. See linkframe.h for the format and the rules.
 *
 * SPDX-License-Identifier: MIT
 */

#include "linkframe.h"

#include <string.h>

/* ---------------------------------------------------------------- checksum */

/*
 * ==========================================================================
 * THE DEFINITION, BIT BY BIT, KEPT AND NOT USED ON THE HOT PATH.
 * ==========================================================================
 *
 * This is what the checksum IS: polynomial 0x1021, taken a bit at a time.
 * The table below is an optimization of exactly this function and nothing
 * else, and `linkf_selftest` rebuilds the table from here and compares every
 * entry - so the table cannot drift from the polynomial without a selftest
 * failure. That is why this stays rather than being replaced.
 *
 * MEASURED 2026-12-01, which is why the table exists. Taken a bit at a time
 * this runs eight iterations and a branch per byte, and on the coprocessor
 * the received-frame path was costing 934 microseconds against a
 * 934-microsecond exchange - so it was dropping four received superframes in
 * five. The application processor's driver had already made the same move for
 * the exchange check field, and the two sides had opposite implementations of
 * the same arithmetic.
 */
/* ------------------------------------------------- check-field policy */

int linkf_rx_set_crc_policy(struct linkf_rx *rx, enum linkf_crc_policy p)
{
	if (rx == NULL) {
		return 0;
	}
	/*
	 * REFUSED, NOT CLAMPED. A value outside the three would otherwise
	 * land on whichever policy the clamp chose, and the caller would
	 * carry on believing it had asked for something else - which for
	 * this setting means believing frames are being checked when they
	 * are not.
	 */
	if (p != LINKF_CRC_MANDATORY && p != LINKF_CRC_OPTIONAL &&
	    p != LINKF_CRC_IGNORED) {
		return 0;
	}
	rx->crc_policy = (uint8_t)p;
	return 1;
}

enum linkf_crc_policy linkf_rx_crc_policy(const struct linkf_rx *rx)
{
	if (rx == NULL) {
		return LINKF_CRC_MANDATORY;
	}
	return (enum linkf_crc_policy)rx->crc_policy;
}

const char *linkf_crc_policy_name(enum linkf_crc_policy p)
{
	switch (p) {
	case LINKF_CRC_MANDATORY:
		return "mandatory";
	case LINKF_CRC_OPTIONAL:
		return "optional";
	case LINKF_CRC_IGNORED:
		return "ignored";
	default:
		return "unknown";
	}
}

uint16_t linkf_crc16_bitwise(uint16_t crc, const uint8_t *data, size_t len)
{
	size_t i;
	int bit;

	if (data == NULL) {
		return crc;
	}

	for (i = 0; i < len; i++) {
		crc ^= (uint16_t)((uint16_t)data[i] << 8);
		for (bit = 0; bit < 8; bit++) {
			if (crc & 0x8000u) {
				crc = (uint16_t)((uint16_t)(crc << 1) ^ 0x1021u);
			} else {
				crc = (uint16_t)(crc << 1);
			}
		}
	}
	return crc;
}

/*
 * One entry per leading byte, each the eight shifts above applied to
 * `n << 8`. In flash rather than built into memory at startup: it needs no
 * initialization call, so no user can reach the checksum before it is ready,
 * and nothing is spent on a table that never changes.
 *
 * It is not readable by eye, and it does not have to be. `linkf_selftest`
 * recomputes all 256 entries from `linkf_crc16_bitwise` and compares, so a
 * wrong digit here is a failing selftest rather than a checksum that agrees
 * with itself. `tools/crctable.py --check` asserts the same thing from
 * outside the build.
 */
/*
 * ======================================================================
 * PLACING THE HOT PATH IN THE TIGHTLY-COUPLED MEMORIES
 * ======================================================================
 *
 * Measured 2026-12-01: moving the framer's DATA to the data tightly-coupled
 * memory changed nothing at any ordinary clock, which was taken as evidence
 * that the cost is execution rather than waiting. That test left two of the
 * three paths in flash, reached through the caches:
 *
 *   the bytes being framed   data memory, zero wait state, no cache at all
 *   this table               read-only data in FLASH, through the data cache
 *   the code below           flash, through the instruction cache
 *
 * A cache serves a small working set well and these are small - sixteen
 * lines for the table, a few hundred bytes of loop - so the expectation is
 * that both are resident after the first pass and neither costs anything.
 * That is an expectation about a hit rate nothing here measures, though, and
 * a miss costs a flash access. Putting both in memory that cannot miss
 * removes the question rather than reasoning about it.
 *
 * KEPT PORTABLE, because this file is also compiled by the host compiler
 * for the frame tests, where these sections do not exist. An attribute
 * naming a section the host linker has never heard of does not warn, it
 * fails the link - and the host tests are what prove the framer.
 */
#if defined(__ZEPHYR__)
#include <zephyr/linker/section_tags.h>
#define LINKF_HOT_TEXT   __itcm_section
#define LINKF_HOT_RODATA __dtcm_data_section
#else
#define LINKF_HOT_TEXT
#define LINKF_HOT_RODATA
#endif

static const uint16_t linkf_crc_table[256] LINKF_HOT_RODATA = {
	0x0000u, 0x1021u, 0x2042u, 0x3063u, 0x4084u, 0x50A5u, 0x60C6u, 0x70E7u,
	0x8108u, 0x9129u, 0xA14Au, 0xB16Bu, 0xC18Cu, 0xD1ADu, 0xE1CEu, 0xF1EFu,
	0x1231u, 0x0210u, 0x3273u, 0x2252u, 0x52B5u, 0x4294u, 0x72F7u, 0x62D6u,
	0x9339u, 0x8318u, 0xB37Bu, 0xA35Au, 0xD3BDu, 0xC39Cu, 0xF3FFu, 0xE3DEu,
	0x2462u, 0x3443u, 0x0420u, 0x1401u, 0x64E6u, 0x74C7u, 0x44A4u, 0x5485u,
	0xA56Au, 0xB54Bu, 0x8528u, 0x9509u, 0xE5EEu, 0xF5CFu, 0xC5ACu, 0xD58Du,
	0x3653u, 0x2672u, 0x1611u, 0x0630u, 0x76D7u, 0x66F6u, 0x5695u, 0x46B4u,
	0xB75Bu, 0xA77Au, 0x9719u, 0x8738u, 0xF7DFu, 0xE7FEu, 0xD79Du, 0xC7BCu,
	0x48C4u, 0x58E5u, 0x6886u, 0x78A7u, 0x0840u, 0x1861u, 0x2802u, 0x3823u,
	0xC9CCu, 0xD9EDu, 0xE98Eu, 0xF9AFu, 0x8948u, 0x9969u, 0xA90Au, 0xB92Bu,
	0x5AF5u, 0x4AD4u, 0x7AB7u, 0x6A96u, 0x1A71u, 0x0A50u, 0x3A33u, 0x2A12u,
	0xDBFDu, 0xCBDCu, 0xFBBFu, 0xEB9Eu, 0x9B79u, 0x8B58u, 0xBB3Bu, 0xAB1Au,
	0x6CA6u, 0x7C87u, 0x4CE4u, 0x5CC5u, 0x2C22u, 0x3C03u, 0x0C60u, 0x1C41u,
	0xEDAEu, 0xFD8Fu, 0xCDECu, 0xDDCDu, 0xAD2Au, 0xBD0Bu, 0x8D68u, 0x9D49u,
	0x7E97u, 0x6EB6u, 0x5ED5u, 0x4EF4u, 0x3E13u, 0x2E32u, 0x1E51u, 0x0E70u,
	0xFF9Fu, 0xEFBEu, 0xDFDDu, 0xCFFCu, 0xBF1Bu, 0xAF3Au, 0x9F59u, 0x8F78u,
	0x9188u, 0x81A9u, 0xB1CAu, 0xA1EBu, 0xD10Cu, 0xC12Du, 0xF14Eu, 0xE16Fu,
	0x1080u, 0x00A1u, 0x30C2u, 0x20E3u, 0x5004u, 0x4025u, 0x7046u, 0x6067u,
	0x83B9u, 0x9398u, 0xA3FBu, 0xB3DAu, 0xC33Du, 0xD31Cu, 0xE37Fu, 0xF35Eu,
	0x02B1u, 0x1290u, 0x22F3u, 0x32D2u, 0x4235u, 0x5214u, 0x6277u, 0x7256u,
	0xB5EAu, 0xA5CBu, 0x95A8u, 0x8589u, 0xF56Eu, 0xE54Fu, 0xD52Cu, 0xC50Du,
	0x34E2u, 0x24C3u, 0x14A0u, 0x0481u, 0x7466u, 0x6447u, 0x5424u, 0x4405u,
	0xA7DBu, 0xB7FAu, 0x8799u, 0x97B8u, 0xE75Fu, 0xF77Eu, 0xC71Du, 0xD73Cu,
	0x26D3u, 0x36F2u, 0x0691u, 0x16B0u, 0x6657u, 0x7676u, 0x4615u, 0x5634u,
	0xD94Cu, 0xC96Du, 0xF90Eu, 0xE92Fu, 0x99C8u, 0x89E9u, 0xB98Au, 0xA9ABu,
	0x5844u, 0x4865u, 0x7806u, 0x6827u, 0x18C0u, 0x08E1u, 0x3882u, 0x28A3u,
	0xCB7Du, 0xDB5Cu, 0xEB3Fu, 0xFB1Eu, 0x8BF9u, 0x9BD8u, 0xABBBu, 0xBB9Au,
	0x4A75u, 0x5A54u, 0x6A37u, 0x7A16u, 0x0AF1u, 0x1AD0u, 0x2AB3u, 0x3A92u,
	0xFD2Eu, 0xED0Fu, 0xDD6Cu, 0xCD4Du, 0xBDAAu, 0xAD8Bu, 0x9DE8u, 0x8DC9u,
	0x7C26u, 0x6C07u, 0x5C64u, 0x4C45u, 0x3CA2u, 0x2C83u, 0x1CE0u, 0x0CC1u,
	0xEF1Fu, 0xFF3Eu, 0xCF5Du, 0xDF7Cu, 0xAF9Bu, 0xBFBAu, 0x8FD9u, 0x9FF8u,
	0x6E17u, 0x7E36u, 0x4E55u, 0x5E74u, 0x2E93u, 0x3EB2u, 0x0ED1u, 0x1EF0u,
};

uint16_t LINKF_HOT_TEXT linkf_crc16_update(uint16_t crc, const uint8_t *data,
                                            size_t len)
{
	size_t i;

	if (data == NULL) {
		return crc;
	}

	for (i = 0; i < len; i++) {
		crc = (uint16_t)((uint16_t)(crc << 8) ^
				 linkf_crc_table[(uint8_t)((crc >> 8) ^
							   data[i])]);
	}
	return crc;
}

uint16_t linkf_crc16(const uint8_t *data, size_t len)
{
	return linkf_crc16_update(0xFFFFu, data, len);
}

/* ------------------------------------------------------------------ encode */

size_t linkf_encoded_size(size_t payload_len)
{
	if (payload_len <= LINKF_SHORT_MAX) {
		return LINKF_OVERHEAD_SHORT + payload_len;
	}
	return LINKF_OVERHEAD_EXT + payload_len;
}

int linkf_encode(uint8_t type, const void *payload, size_t payload_len,
                 uint8_t *out, size_t out_cap, size_t *out_len)
{
	const uint8_t *p = (const uint8_t *)payload;
	size_t need;
	size_t n = 0;
	uint16_t crc;

	if (out == NULL) {
		return LINKF_E_ARG;
	}
	if (payload_len > 0u && p == NULL) {
		return LINKF_E_ARG;
	}
	/* A length that cannot be legal is an error, NOT something to clamp.
	 * Clamping would put a shorter payload on the wire with a length field
	 * agreeing with it and a correct check field, so the receiver accepts
	 * a well-formed frame carrying truncated data and has no way to know
	 * the sender meant to say more. The sender's own call returned
	 * success. Nobody on either end can detect it. */
	if (payload_len > LINKF_MAX_PAYLOAD) {
		return LINKF_E_TOO_LONG;
	}

	need = linkf_encoded_size(payload_len);
	if (out_cap < need) {
		return LINKF_E_NO_ROOM;
	}

	out[n++] = LINKF_SYNC0;
	out[n++] = LINKF_SYNC1;

	/* The checksum starts at the type byte: the synchronization bytes are
	 * fixed and so carry nothing worth protecting. */
	crc = 0xFFFFu;

	out[n++] = type;
	if (payload_len <= LINKF_SHORT_MAX) {
		out[n++] = (uint8_t)payload_len;
	} else {
		out[n++] = (uint8_t)LINKF_LEN_ESCAPE;
		out[n++] = (uint8_t)(payload_len & 0xFFu);
		out[n++] = (uint8_t)((payload_len >> 8) & 0xFFu);
	}
	/* Over the type and the length field exactly as transmitted. */
	crc = linkf_crc16_update(crc, &out[2], n - 2u);

	if (payload_len > 0u) {
		memcpy(&out[n], p, payload_len);
		crc = linkf_crc16_update(crc, &out[n], payload_len);
		n += payload_len;
	}

	out[n++] = (uint8_t)(crc & 0xFFu);
	out[n++] = (uint8_t)((crc >> 8) & 0xFFu);

	if (out_len != NULL) {
		*out_len = n;
	}
	return LINKF_OK;
}

/* ------------------------------------------------------------------ decode */

int linkf_rx_init(struct linkf_rx *rx, uint8_t *buf, size_t cap,
                  linkf_frame_fn cb, void *ctx)
{
	if (rx == NULL || buf == NULL) {
		return LINKF_E_ARG;
	}
	/* The parser holds one whole frame before delivering it, so a smaller
	 * buffer would make the largest legal frame undeliverable - and it
	 * would do so only when one eventually arrived. Refuse at init. */
	if (cap < LINKF_MAX_FRAME) {
		return LINKF_E_NO_ROOM;
	}

	/* This zero is also what sets the check-field policy to MANDATORY,
	 * because that value is zero. Nothing below has to say so, and a
	 * field added later and forgotten here would be strict rather than
	 * permissive - which is the direction a default should fail in.
	 */
	memset(rx, 0, sizeof(*rx));
	rx->buf = buf;
	rx->cap = cap;
	rx->len = 0;
	rx->cb = cb;
	rx->ctx = ctx;
	return LINKF_OK;
}

/* Drop the first n bytes, keeping the rest. Used for both the one-byte
 * resynchronization shift and for consuming a delivered frame. */
/*
 * ==========================================================================
 * A READ OFFSET RATHER THAN A MOVE. Why this is not a ring buffer.
 * ==========================================================================
 *
 * This used to `memmove` the remainder down on every consume - once per
 * resynchronization shift and once per frame delivered. With a payload
 * holding 33 frames that is 33 moves averaging half the buffer, measured as
 * roughly a sixth of the whole receive path.
 *
 * A ring buffer is the usual answer and was NOT taken, for one reason: a
 * frame that wraps is not contiguous, and `parse_front` hands the callback a
 * plain pointer into the payload. Every caller relies on that, so wrapping
 * would mean either copying each payload out or changing the callback to
 * take two segments. One reintroduces the copy; the other breaks every user.
 *
 * A read offset removes the same moves and keeps frames contiguous. `head`
 * is where the unparsed bytes begin and `len` is where they end, so
 * consuming is arithmetic. The buffer is squeezed down only when it fills,
 * which is once per bufferful rather than once per frame, and `compactions`
 * counts those so the saving is visible rather than asserted.
 */
static void LINKF_HOT_TEXT compact(struct linkf_rx *rx)
{
	if (rx->head == 0u) {
		return;
	}
	if (rx->len > rx->head) {
		memmove(rx->buf, rx->buf + rx->head, rx->len - rx->head);
		rx->len -= rx->head;
	} else {
		rx->len = 0u;
	}
	rx->head = 0u;
	rx->stats.compactions++;
}

static void LINKF_HOT_TEXT consume(struct linkf_rx *rx, size_t n)
{
	size_t avail = rx->len - rx->head;

	if (n >= avail) {
		/* Nothing held: reset both ends rather than leaving a head
		 * part way up a buffer with no bytes after it. */
		rx->head = 0u;
		rx->len = 0u;
		return;
	}
	rx->head += n;
}

/*
 * Try to parse one frame from the front of the buffer.
 *
 * Returns the number of bytes consumed, or 0 when more data is needed. The
 * caller loops until this returns 0.
 */
static size_t LINKF_HOT_TEXT parse_front(struct linkf_rx *rx)
{
	size_t hdr;
	size_t total;
	uint32_t payload_len;
	uint16_t want;
	uint16_t got;
	/* Both relative to the read offset: the unparsed bytes begin at `head`,
	 * so every index below is from there rather than from the allocation. */
	const uint8_t *b = rx->buf + rx->head;
	const size_t avail = rx->len - rx->head;

	/*
	 * HOW MANY HELD BYTES COULD MAKE THE NEXT ATTEMPT SUCCEED.
	 *
	 * Reset to the smallest useful value on entry and overwritten by each
	 * "not yet" return below with what that return was actually waiting
	 * for. The progress returns leave it at 2, because after a byte is
	 * shifted or a frame consumed the next candidate starts from nothing
	 * known.
	 *
	 * STATED AS A COUNT OF HELD BYTES, NOT AN INDEX, and that is what
	 * makes it survive `compact` - which moves the bytes down and changes
	 * every index but not how many are held.
	 */
	rx->need = 2u;
	rx->stats.parse_calls++;

	if (avail < 2u) {
		return 0;
	}

	/* Not a frame start. Advance ONE byte: a real frame may begin inside
	 * what we are looking at, and flushing would lose it. */
	if (b[0] != LINKF_SYNC0 || b[1] != LINKF_SYNC1) {
		rx->stats.resyncs++;
		consume(rx, 1);
		return (size_t)1u; /* progress was made; keep going */
	}

	if (avail < 4u) {
		rx->need = 4u;
		return 0;  /* need type and at least the short length */
	}

	if (b[3] != LINKF_LEN_ESCAPE) {
		payload_len = b[3];
		hdr = 4u;
	} else {
		if (avail < 6u) {
			rx->need = 6u;
			return 0;  /* need the 16-bit length */
		}
		payload_len = (uint32_t)b[4] | ((uint32_t)b[5] << 8);
		hdr = 6u;

		/* An extended length that could have been short is malformed:
		 * one length must have exactly one encoding, or the checksum
		 * covers a field two senders disagree about. */
		if (payload_len <= LINKF_SHORT_MAX) {
			rx->stats.bad_length++;
			rx->stats.resyncs++;
			consume(rx, 1);
			return (size_t)1u;
		}
	}

	if (payload_len > LINKF_MAX_PAYLOAD) {
		rx->stats.bad_length++;
		rx->stats.resyncs++;
		consume(rx, 1);
		return (size_t)1u;
	}

	total = hdr + payload_len + 2u;
	if (avail < total) {
		/*
		 * THE ONE THAT MATTERS. This is the return taken for every
		 * byte of a frame's body, and before `need` existed the feed
		 * loop asked again after each of them: 990 calls to deliver
		 * 33 frames, measured 2026-12-01, and about 40 cycles of
		 * preamble and length re-reading each time. The length is
		 * known here, so the next attempt can be deferred until the
		 * frame could actually be complete.
		 */
		rx->need = total;
		return 0;  /* the rest has not arrived yet */
	}

	if (rx->crc_policy == (uint8_t)LINKF_CRC_IGNORED) {
		/*
		 * Not computed at all, which is the whole saving. Counted, so
		 * a capture says how many frames crossed unexamined rather
		 * than looking like a clean run.
		 */
		rx->stats.crc_unchecked++;
	} else {
		want = linkf_crc16(&b[2], hdr - 2u + payload_len);
		got = (uint16_t)((uint16_t)b[total - 2u] |
				 ((uint16_t)b[total - 1u] << 8));

		if (want != got) {
			rx->stats.crc_errors++;
			if (rx->crc_policy == (uint8_t)LINKF_CRC_MANDATORY) {
				/* Shift one, do not flush: these bytes were
				 * not a frame, but a frame may start one byte
				 * further in. This is also what rejects a
				 * false preamble, which is why the other two
				 * policies give up synchronization as well as
				 * integrity.
				 */
				rx->stats.resyncs++;
				consume(rx, 1);
				return (size_t)1u;
			}
			/* OPTIONAL: the disagreement is recorded and the
			 * frame goes up anyway. */
			rx->stats.crc_accepted_bad++;
		}
	}

	rx->stats.frames++;
	if (rx->cb != NULL) {
		if (rx->cb(rx->ctx, b[2], &b[hdr], (uint16_t)payload_len) == 0) {
			/* The callback did not recognize the type. Counted, so
			 * that "we are ignoring something" is visible rather
			 * than looking like silence. */
			rx->stats.unknown_type++;
		}
	} else {
		rx->stats.unknown_type++;
	}

	consume(rx, total);
	return total;
}

void LINKF_HOT_TEXT linkf_rx_feed(struct linkf_rx *rx, const uint8_t *data,
                                   size_t len)
{
	size_t i = 0;

	if (rx == NULL || rx->buf == NULL) {
		return;
	}

	/*
	 * COPIED IN BLOCKS, NOT A BYTE AT A TIME, and `need` is what makes
	 * that safe rather than a guess.
	 *
	 * This was a byte loop because the parser had to be asked after each
	 * byte. It no longer does: `need` holds how many held bytes the last
	 * refusal was waiting for, and below that figure the parser is
	 * guaranteed to reach the same refusal. So the bytes up to it can be
	 * moved in one go and the parser asked once, which is the same
	 * decisions in the same order with the questions it cannot answer
	 * left unasked.
	 *
	 * WHY IT IS WORTH DOING, measured on 2026-12-02: the one buffer that
	 * cannot leave the bus-side memory is the exchange buffer, because
	 * the engine addresses it, and this loop read it one byte at a time
	 * while that engine was streaming the next exchange into the same
	 * memory. The frame layer's cost per byte varied three to eight fold
	 * with the combination of exchange length and link clock, while the
	 * parser was entered exactly 4.00 times per frame in every cell - the
	 * same instructions taking different times, which is contention and
	 * not control flow. A block copy makes a thirty-byte frame about
	 * seven wide accesses instead of thirty narrow ones.
	 *
	 * `memcpy` rather than a word loop by hand: the source is the
	 * exchange buffer offset by a four-byte header and the destination is
	 * wherever the previous frame left off, so the two are not reliably
	 * aligned to each other. An open-coded word loop would have to split
	 * every unaligned block into a head, a body and a tail, and getting
	 * that wrong reads or writes one byte outside the block - which the
	 * tests here would not catch, because both buffers have room after
	 * them.
	 */
	while (i < len) {
		size_t avail;
		size_t room;
		size_t want;
		size_t take;

		if (rx->len == rx->cap) {
			/*
			 * No room at the back. Squeeze down whatever the front
			 * has already released; that is the only move left in
			 * this path and it happens once per bufferful.
			 *
			 * With nothing released, the buffer is full of one
			 * candidate that cannot be a frame, so the front is
			 * shifted by one - rather than flushed, for the same
			 * reason as every other rejection here - and the
			 * squeeze then frees exactly that byte.
			 */
			if (rx->head == 0u) {
				rx->stats.resyncs++;
				rx->head = 1u;
			}
			compact(rx);

			/*
			 * AND FORGET WHAT WE WERE WAITING FOR. The front just
			 * moved, so the length `need` was read from is no
			 * longer at the front and the figure describes a
			 * header that is no longer there.
			 *
			 * THIS CANNOT CURRENTLY CHANGE THE OUTCOME, and the
			 * honest version of this comment says so. `linkf_rx_init`
			 * refuses a buffer below LINKF_MAX_FRAME, and a declared
			 * length above LINKF_MAX_PAYLOAD is rejected before
			 * `need` is ever set from it - so `need` is always at
			 * most the capacity, and this path runs only when the
			 * buffer is full, where the guard below would admit the
			 * attempt anyway. An earlier version of this comment
			 * claimed the line prevented a wedged stream; the test
			 * written to show that could not even be built, because
			 * the small buffer it needed is one the library will not
			 * accept.
			 *
			 * It is kept because it makes the invariant local. The
			 * reasoning above holds only by reading two checks in
			 * other functions, and a later change to either would
			 * reach this line as a silent deferral rather than as a
			 * refused init.
			 */
			rx->need = 2u;
		}

		avail = rx->len - rx->head;
		room = rx->cap - rx->len;

		/*
		 * How many more bytes before a parse could possibly succeed.
		 * One when the parser is already owed an attempt, which
		 * happens on entry and after a frame is consumed: that
		 * attempt runs below and sets `need` again.
		 */
		want = (rx->need > avail) ? (rx->need - avail) : 1u;

		take = len - i;
		if (take > want) {
			take = want;
		}
		if (take > room) {
			take = room;
		}

		memcpy(&rx->buf[rx->len], &data[i], take);
		rx->len += take;
		i += take;

		/*
		 * Ask only when the answer could have changed. `need` is what
		 * the last "not yet" was waiting for, so below it the attempt
		 * is guaranteed to reach the same return it reached before -
		 * the decisions are identical, they are just not re-asked.
		 */
		if ((rx->len - rx->head) < rx->need) {
			continue;
		}

		while (parse_front(rx) != 0u) {
			/* keep going while progress is being made */
		}
	}
}

void linkf_rx_idle(struct linkf_rx *rx)
{
	if (rx == NULL) {
		return;
	}
	/* Held bytes are those between the read offset and the end, not the
	 * whole allocation in use - the bytes below `head` were already given
	 * up and must not be counted as dropped a second time. */
	if (rx->len - rx->head == 0u) {
		return;
	}

	/* The ONE case where held bytes are discarded instead of shifted. The
	 * sender stopped mid-frame, so what is held is stale by definition and
	 * keeping it only delays the next good frame. */
	rx->stats.timeouts++;
	rx->stats.dropped_bytes += (uint32_t)(rx->len - rx->head);
	rx->head = 0u;
	rx->len = 0u;
	/* Nothing is held, so nothing is being waited for. */
	rx->need = 2u;
}
