/*
 * linkframe selftest - in its own translation unit so firmware that does not
 * want it simply does not link it.
 *
 * SPDX-License-Identifier: MIT
 *
 * HALF OF THESE CASES EXIST TO SHOW THE PARSER STILL REFUSES THINGS. A frame
 * library tested only with good frames is a library tested with the one input
 * that was never in doubt. The cases marked MUST-REJECT below are the ones
 * that matter: truncation, a corrupted check field, an unknown type, a
 * mid-frame resynchronization and illegal lengths.
 *
 * No allocation, no input or output, no clock. Safe to call from startup.
 */

#include "linkframe.h"

#include <string.h>

const char *linkf_selftest_failed_case = NULL;

/* Collected by the receive callback so a test can inspect what arrived. */
struct seen {
	int count;
	int unknown_returns;   /* how many times we answered "not mine" */
	uint8_t type;
	uint16_t len;
	uint8_t payload[LINKF_MAX_PAYLOAD];
};

/* Type 0x01 is "known" for the purposes of these tests; everything else is
 * deliberately not, so the unknown-type counter can be exercised. */
static int on_frame(void *ctx, uint8_t type, const uint8_t *payload,
                    uint16_t payload_len)
{
	struct seen *s = (struct seen *)ctx;

	s->count++;
	s->type = type;
	s->len = payload_len;
	if (payload_len > 0u && payload_len <= LINKF_MAX_PAYLOAD) {
		memcpy(s->payload, payload, payload_len);
	}
	if (type == 0x01u) {
		return 1;
	}
	s->unknown_returns++;
	return 0;
}

#define CHECK(cond, name)                      \
	do {                                   \
		if (!(cond)) {                 \
			if (linkf_selftest_failed_case == NULL) { \
				linkf_selftest_failed_case = (name); \
			}                      \
			fails++;               \
		}                              \
	} while (0)

int linkf_selftest(void)
{
	static uint8_t rxbuf[LINKF_MAX_FRAME];
	static uint8_t frame[LINKF_MAX_FRAME];
	static uint8_t big[LINKF_MAX_PAYLOAD];
	static struct seen seen;
	struct linkf_rx rx;
	size_t n;
	size_t i;
	int fails = 0;
	int rc;

	linkf_selftest_failed_case = NULL;

	/*
	 * ---- the read offset, at the boundaries that exercise it -------
	 *
	 * THESE EXIST BECAUSE THE REST OF THIS SELFTEST DOES NOT REACH THE
	 * NEW CODE. Replacing the per-consume move with a read offset put
	 * three paths in: squeezing the buffer down when it fills, resyncing
	 * when it fills with nothing released, and resetting both ends when
	 * the last held byte is consumed. None of them runs until the buffer
	 * actually fills, which no other case here does - so a pass without
	 * them would be a statement about the cases, not the change.
	 */
	{
		static uint8_t obuf[LINKF_MAX_FRAME];
		struct linkf_rx orx;
		uint8_t oframe[LINKF_MAX_FRAME];
		uint8_t junk[LINKF_MAX_FRAME];
		size_t flen;
		size_t k;

		CHECK(linkf_encode(0x01u, "after", 5, oframe, sizeof(oframe),
				   &flen) == LINKF_OK,
		      "offset: a frame to find encodes");

		/* Bytes that contain no preamble anywhere, so the parser can
		 * never match and the buffer must fill. */
		for (k = 0; k < sizeof(junk); k++) {
			junk[k] = 0x11u;
		}

		CHECK(linkf_rx_init(&orx, obuf, sizeof(obuf), NULL, NULL) ==
		      LINKF_OK, "offset: state initializes");
		CHECK(orx.head == 0u, "offset: the read offset starts at zero");

		/* More than a bufferful, so the full path runs many times. */
		linkf_rx_feed(&orx, junk, sizeof(junk));
		linkf_rx_feed(&orx, junk, sizeof(junk) / 2u);
		CHECK(orx.stats.resyncs > 0u,
		      "offset: a buffer full of unparseable bytes resyncs");
		CHECK(orx.stats.compactions > 0u,
		      "offset: and squeezes the held bytes down to make room");
		CHECK(orx.len <= orx.cap,
		      "offset: the write end never passes the allocation");
		CHECK(orx.head <= orx.len,
		      "offset: and the read offset never passes the write end");

		/* The frame must still be found after all of that. */
		linkf_rx_feed(&orx, oframe, flen);
		CHECK(orx.stats.frames == 1u,
		      "offset: a frame after a bufferful of junk is found");

		/* Consuming the last held byte must reset both ends, or the
		 * offset walks up a buffer with nothing after it. */
		CHECK(orx.head == 0u && orx.len == 0u,
		      "offset: taking the last byte resets both ends");

		/* Many frames back to back in one feed: this is the case the
		 * change exists for, where the old code moved the remainder
		 * once per frame. */
		CHECK(linkf_rx_init(&orx, obuf, sizeof(obuf), NULL, NULL) ==
		      LINKF_OK, "offset: state re-initializes");
		for (k = 0; k < 20u; k++) {
			linkf_rx_feed(&orx, oframe, flen);
		}
		CHECK(orx.stats.frames == 20u,
		      "offset: twenty frames in a row are all delivered");
		CHECK(orx.stats.compactions == 0u,
		      "offset: and none of them needed the buffer squeezed");
	}

	/* ---- the check-field policy, all three, both ways -------------- */
	{
		static uint8_t pbuf[LINKF_MAX_FRAME];
		struct linkf_rx prx;
		uint8_t good[LINKF_MAX_FRAME];
		uint8_t bad[LINKF_MAX_FRAME];
		size_t glen;
		static const struct {
			enum linkf_crc_policy p;
			const char *name;
			uint32_t want_frames_bad;
			uint32_t want_errors_bad;
		} cases[] = {
			/* A corrupted frame: delivered or not, counted or
			 * not. The good frame must be delivered under all
			 * three, which is checked separately below. */
			{ LINKF_CRC_MANDATORY, "mandatory", 0u, 1u },
			{ LINKF_CRC_OPTIONAL,  "optional",  1u, 1u },
			{ LINKF_CRC_IGNORED,   "ignored",   1u, 0u },
		};
		size_t c;

		CHECK(linkf_encode(0x01u, "payload", 7, good, sizeof(good),
				   &glen) == LINKF_OK,
		      "policy: a frame to corrupt encodes");

		CHECK(linkf_crc_policy_name(LINKF_CRC_MANDATORY)[0] == 'm' &&
		      linkf_crc_policy_name(LINKF_CRC_IGNORED)[0] == 'i',
		      "policy names come back");

		for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
			/* The good frame, under this policy. */
			CHECK(linkf_rx_init(&prx, pbuf, sizeof(pbuf), NULL,
					    NULL) == LINKF_OK,
			      "policy: receive state initializes");
			CHECK(linkf_rx_crc_policy(&prx) ==
			      LINKF_CRC_MANDATORY,
			      "policy: the default is mandatory");
			CHECK(linkf_rx_set_crc_policy(&prx, cases[c].p) == 1,
			      "policy: a legal policy is taken");
			linkf_rx_feed(&prx, good, glen);
			CHECK(prx.stats.frames == 1u,
			      "policy: a good frame is delivered under all "
			      "three");
			CHECK(prx.stats.crc_errors == 0u,
			      "policy: and counts no error");

			/* The same frame with one payload byte flipped, so
			 * the field no longer matches what follows it. */
			memcpy(bad, good, glen);
			bad[glen - 3u] ^= 0x01u;

			CHECK(linkf_rx_init(&prx, pbuf, sizeof(pbuf), NULL,
					    NULL) == LINKF_OK,
			      "policy: receive state re-initializes");
			(void)linkf_rx_set_crc_policy(&prx, cases[c].p);
			linkf_rx_feed(&prx, bad, glen);
			CHECK(prx.stats.frames == cases[c].want_frames_bad,
			      "policy: a corrupted frame is delivered only "
			      "where the policy says so");
			CHECK(prx.stats.crc_errors ==
			      cases[c].want_errors_bad,
			      "policy: and the disagreement is counted only "
			      "where the field was computed");
		}

		/* The two counters that say WHY a frame was delivered. */
		CHECK(linkf_rx_init(&prx, pbuf, sizeof(pbuf), NULL, NULL) ==
		      LINKF_OK, "policy: state for the counter check");
		(void)linkf_rx_set_crc_policy(&prx, LINKF_CRC_OPTIONAL);
		memcpy(bad, good, glen);
		bad[glen - 3u] ^= 0x01u;
		linkf_rx_feed(&prx, bad, glen);
		CHECK(prx.stats.crc_accepted_bad == 1u,
		      "policy: optional records what it accepted anyway");
		CHECK(prx.stats.crc_unchecked == 0u,
		      "policy: and does not claim it skipped the check");

		CHECK(linkf_rx_init(&prx, pbuf, sizeof(pbuf), NULL, NULL) ==
		      LINKF_OK, "policy: state for the ignored counter");
		(void)linkf_rx_set_crc_policy(&prx, LINKF_CRC_IGNORED);
		linkf_rx_feed(&prx, bad, glen);
		CHECK(prx.stats.crc_unchecked == 1u,
		      "policy: ignored records that it did not look");
		CHECK(prx.stats.crc_accepted_bad == 0u,
		      "policy: and does not claim it accepted a bad one");

		/* A value that is not a policy must be refused, so a caller
		 * cannot end up strict while believing it is permissive or
		 * the other way about. */
		CHECK(linkf_rx_set_crc_policy(&prx, (enum linkf_crc_policy)7)
		      == 0, "policy: an unknown value is refused");
		CHECK(linkf_rx_crc_policy(&prx) == LINKF_CRC_IGNORED,
		      "policy: and the refusal leaves the old one in force");
	}

	/* ---- the checksum, against its published vector ---------------- */
	CHECK(linkf_crc16((const uint8_t *)"123456789", 9) == 0x29B1u,
	      "crc16 standard check value 0x29B1");

	/*
	 * ---- and the table against the polynomial it stands for --------
	 *
	 * THE TABLE IS 256 NUMBERS NOBODY CAN READ. The published vector
	 * above exercises nine of its entries, so on its own it would let
	 * most of the table be wrong. This recomputes every entry from
	 * `linkf_crc16_bitwise`, which is the definition, and compares.
	 *
	 * Then the two implementations are compared over multi-byte input as
	 * well, because a table can be right entry by entry and still be
	 * indexed wrongly - which is a different mistake and would survive
	 * the per-entry check.
	 */
	for (i = 0; i < 256u; i++) {
		uint8_t one = (uint8_t)i;
		uint16_t from_table = linkf_crc16_update(0u, &one, 1);
		uint16_t from_poly = linkf_crc16_bitwise(0u, &one, 1);

		if (from_table != from_poly) {
			linkf_selftest_failed_case =
				"the table disagrees with the polynomial";
			fails++;
			break;
		}
	}
	CHECK(linkf_crc16_bitwise(0xFFFFu, (const uint8_t *)"123456789", 9) ==
	      0x29B1u, "the bitwise definition gives the published value too");
	{
		uint8_t run[64];
		size_t k;

		for (k = 0; k < sizeof(run); k++) {
			run[k] = (uint8_t)(k * 7u + 1u);
		}
		CHECK(linkf_crc16_update(0xFFFFu, run, sizeof(run)) ==
		      linkf_crc16_bitwise(0xFFFFu, run, sizeof(run)),
		      "table and polynomial agree over a 64-byte run");
		CHECK(linkf_crc16_update(0x1234u, run, 17) ==
		      linkf_crc16_bitwise(0x1234u, run, 17),
		      "and from a seed that is not the initial value");
	}

	/* ---- a short frame, round trip --------------------------------- */
	rc = linkf_encode(0x01u, "hello", 5, frame, sizeof(frame), &n);
	CHECK(rc == LINKF_OK, "encode short returns ok");
	CHECK(n == LINKF_OVERHEAD_SHORT + 5u, "encode short length");
	CHECK(frame[0] == LINKF_SYNC0 && frame[1] == LINKF_SYNC1,
	      "encode writes the sync bytes");
	CHECK(frame[3] == 5u, "encode writes the short length inline");

	memset(&seen, 0, sizeof(seen));
	CHECK(linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen) == LINKF_OK,
	      "rx_init accepts a full-size buffer");
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 1, "short frame delivered");
	CHECK(seen.type == 0x01u && seen.len == 5u, "short frame type and length");
	CHECK(memcmp(seen.payload, "hello", 5) == 0, "short frame payload");
	CHECK(rx.stats.frames == 1u && rx.stats.crc_errors == 0u,
	      "short frame leaves clean counters");

	/* ---- fed ONE BYTE AT A TIME, which is the real transport ------- */
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	for (i = 0; i < n; i++) {
		linkf_rx_feed(&rx, &frame[i], 1);
	}
	CHECK(seen.count == 1, "frame reassembled from single bytes");

	/* ---- an extended frame, and the boundary either side of it ----- */
	for (i = 0; i < sizeof(big); i++) {
		big[i] = (uint8_t)(i & 0xFFu);
	}

	CHECK(linkf_encoded_size(LINKF_SHORT_MAX) == LINKF_OVERHEAD_SHORT + LINKF_SHORT_MAX,
	      "254 bytes still uses the short form");
	CHECK(linkf_encoded_size(LINKF_SHORT_MAX + 1u) == LINKF_OVERHEAD_EXT + LINKF_SHORT_MAX + 1u,
	      "255 bytes escapes to the extended form");

	rc = linkf_encode(0x01u, big, 300, frame, sizeof(frame), &n);
	CHECK(rc == LINKF_OK, "encode extended returns ok");
	CHECK(frame[3] == LINKF_LEN_ESCAPE, "extended frame uses the escape");
	CHECK(frame[4] == (uint8_t)(300u & 0xFFu) && frame[5] == (uint8_t)(300u >> 8),
	      "extended length is little-endian");
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 1 && seen.len == 300u, "extended frame delivered");
	CHECK(memcmp(seen.payload, big, 300) == 0, "extended frame payload");

	/* ---- the largest legal payload, and one byte past it ----------- */
	rc = linkf_encode(0x01u, big, LINKF_MAX_PAYLOAD, frame, sizeof(frame), &n);
	CHECK(rc == LINKF_OK, "the largest legal payload encodes");
	CHECK(n == LINKF_MAX_FRAME, "the largest frame is exactly the cap");
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 1 && seen.len == LINKF_MAX_PAYLOAD,
	      "the largest frame survives a round trip");

	/* MUST-REJECT: one byte over the cap */
	rc = linkf_encode(0x01u, big, LINKF_MAX_PAYLOAD + 1u, frame, sizeof(frame), &n);
	CHECK(rc == LINKF_E_TOO_LONG, "MUST REJECT a payload past the cap");

	/* MUST-REJECT: a destination too small to hold the frame */
	rc = linkf_encode(0x01u, "hello", 5, frame, 4, &n);
	CHECK(rc == LINKF_E_NO_ROOM, "MUST REJECT a destination with no room");

	/* MUST-REJECT: a receive buffer too small for the largest frame */
	CHECK(linkf_rx_init(&rx, rxbuf, LINKF_MAX_FRAME - 1u, on_frame, &seen)
	      == LINKF_E_NO_ROOM,
	      "MUST REJECT an undersized receive buffer at init");

	/* ---- MUST-REJECT: truncation ----------------------------------- */
	linkf_encode(0x01u, "hello", 5, frame, sizeof(frame), &n);
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n - 1u);          /* everything but the last byte */
	CHECK(seen.count == 0, "MUST REJECT: a truncated frame is not delivered");
	CHECK(rx.stats.frames == 0u, "truncated frame is not counted as a frame");
	/* and the idle report is what frees the parser, rather than a reboot */
	linkf_rx_idle(&rx);
	CHECK(rx.stats.timeouts == 1u, "an idle report abandons the partial frame");
	CHECK(rx.stats.dropped_bytes == (uint32_t)(n - 1u),
	      "the abandoned bytes are counted");
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 1, "the next good frame arrives after a timeout");

	/* ---- MUST-REJECT: a corrupted check field ---------------------- */
	linkf_encode(0x01u, "hello", 5, frame, sizeof(frame), &n);
	frame[n - 1u] ^= 0xFFu;
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 0, "MUST REJECT: a bad check field is not delivered");
	CHECK(rx.stats.crc_errors >= 1u, "a bad check field is counted");

	/* ---- MUST-REJECT: a corrupted payload ------------------------- */
	linkf_encode(0x01u, "hello", 5, frame, sizeof(frame), &n);
	frame[5] ^= 0x01u;                           /* flip one payload bit */
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 0, "MUST REJECT: a one-bit payload flip is caught");

	/* ---- an unknown type is DELIVERED but COUNTED ------------------ */
	/* It must be delivered, because the length makes it skippable and the
	 * stream must stay in sync. It must be counted, because silence is how
	 * a version mismatch hides. */
	linkf_encode(0x7Eu, "xyz", 3, frame, sizeof(frame), &n);
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 1, "an unknown type still reaches the callback");
	CHECK(rx.stats.unknown_type == 1u, "an unknown type is counted");
	CHECK(rx.stats.frames == 1u, "an unknown type is still a valid frame");

	/* and the stream survives it: a good frame right after is found */
	linkf_encode(0x01u, "ok", 2, frame, sizeof(frame), &n);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 2 && seen.type == 0x01u,
	      "the stream stays in sync across an unknown type");

	/* ---- MUST-REJECT: garbage before a frame, resync by one byte --- */
	{
		static uint8_t noisy[64];
		size_t pos = 0;

		/* Leading junk that includes a false sync start, so the parser
		 * has to reject a position that looked promising. */
		noisy[pos++] = 0x00u;
		noisy[pos++] = LINKF_SYNC0;   /* sync0 not followed by sync1 */
		noisy[pos++] = 0x11u;
		noisy[pos++] = LINKF_SYNC0;
		noisy[pos++] = LINKF_SYNC1;   /* a real-looking start... */
		noisy[pos++] = 0x01u;         /* ...with a length that will not verify */
		noisy[pos++] = 0x02u;
		noisy[pos++] = 0xDEu;
		noisy[pos++] = 0xADu;
		noisy[pos++] = 0x00u;
		noisy[pos++] = 0x00u;

		linkf_encode(0x01u, "tail", 4, frame, sizeof(frame), &n);
		memcpy(&noisy[pos], frame, n);
		pos += n;

		memset(&seen, 0, sizeof(seen));
		linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
		linkf_rx_feed(&rx, noisy, pos);
		CHECK(seen.count == 1, "a frame after garbage is still found");
		CHECK(seen.len == 4u && memcmp(seen.payload, "tail", 4) == 0,
		      "the frame found after garbage is intact");
		CHECK(rx.stats.resyncs >= 1u, "resynchronizing is counted");
	}

	/* ---- MUST-REJECT: a frame hidden INSIDE a rejected one --------- */
	/* This is the case that the one-byte shift exists for. A whole valid
	 * frame is placed inside what looks like the payload of a longer bad
	 * one. Flushing on rejection would lose it; shifting by one finds it. */
	{
		static uint8_t nested[128];
		size_t pos = 0;

		nested[pos++] = LINKF_SYNC0;
		nested[pos++] = LINKF_SYNC1;
		nested[pos++] = 0x01u;    /* type */
		nested[pos++] = 40u;      /* claims 40 bytes that will not verify */

		linkf_encode(0x01u, "inner", 5, frame, sizeof(frame), &n);
		memcpy(&nested[pos], frame, n);
		pos += n;
		/* pad so the outer claimed length is satisfied and fails its check */
		while (pos < 4u + 40u + 2u) {
			nested[pos++] = 0x00u;
		}

		memset(&seen, 0, sizeof(seen));
		linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
		linkf_rx_feed(&rx, nested, pos);
		CHECK(seen.count >= 1, "MUST FIND a good frame nested in a bad one");
		CHECK(rx.stats.crc_errors >= 1u, "the enclosing bad frame was rejected");
	}

	/* ---- MUST-REJECT: an extended length that should have been short */
	{
		static uint8_t illegal[16];
		uint16_t crc;
		size_t pos = 0;

		illegal[pos++] = LINKF_SYNC0;
		illegal[pos++] = LINKF_SYNC1;
		illegal[pos++] = 0x01u;
		illegal[pos++] = LINKF_LEN_ESCAPE;
		illegal[pos++] = 0x02u;   /* 2 bytes, which the short form must carry */
		illegal[pos++] = 0x00u;
		illegal[pos++] = 0xAAu;
		illegal[pos++] = 0xBBu;
		crc = linkf_crc16(&illegal[2], 6);
		illegal[pos++] = (uint8_t)(crc & 0xFFu);
		illegal[pos++] = (uint8_t)(crc >> 8);

		memset(&seen, 0, sizeof(seen));
		linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
		linkf_rx_feed(&rx, illegal, pos);
		/* The check field is correct, so only the length rule catches it.
		 * One length must have exactly one encoding. */
		CHECK(seen.count == 0,
		      "MUST REJECT an extended length that fits the short form");
		CHECK(rx.stats.bad_length >= 1u, "the illegal length is counted");
	}

	/* ---- a zero-length payload is legal --------------------------- */
	rc = linkf_encode(0x01u, NULL, 0, frame, sizeof(frame), &n);
	CHECK(rc == LINKF_OK, "a zero-length payload encodes");
	memset(&seen, 0, sizeof(seen));
	linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
	linkf_rx_feed(&rx, frame, n);
	CHECK(seen.count == 1 && seen.len == 0u, "a zero-length payload round trips");

	/* ---- back-to-back frames in one feed -------------------------- */
	{
		static uint8_t pair[64];
		size_t a;
		size_t b;

		linkf_encode(0x01u, "one", 3, pair, sizeof(pair), &a);
		linkf_encode(0x01u, "two", 3, &pair[a], sizeof(pair) - a, &b);
		memset(&seen, 0, sizeof(seen));
		linkf_rx_init(&rx, rxbuf, sizeof(rxbuf), on_frame, &seen);
		linkf_rx_feed(&rx, pair, a + b);
		CHECK(seen.count == 2, "two frames in one feed both arrive");
		CHECK(memcmp(seen.payload, "two", 3) == 0, "the second is the last seen");
	}

	return fails;
}
