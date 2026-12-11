/*
 * x8h7 selftest.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE CASES THAT MATTER ARE THE MALFORMED ONES. This protocol has a checksum
 * over its superframe length and nothing over its contents, so the subframe
 * sizes arrive unprotected. A parser that trusts them reads past its buffer
 * on input from a peer that is a different version - or a peer that is wrong.
 * Those cases are marked below and are most of this file.
 *
 * One case exists for a limit that is easy to read past: the document allows
 * a 2048-byte superframe and the other end truncates at 1024, so a superframe
 * legal by the document is unusable in practice. The builder refuses at 1024.
 */

#include "x8h7.h"

#include <string.h>

const char *x8h7_selftest_failed_case = NULL;

struct seen {
	int count;
	uint8_t periph[8];
	uint8_t opcode[8];
	uint16_t len[8];
	uint8_t first_byte[8];
	int unknown_returns;
};

static struct seen s;

static int on_sub(void *ctx, uint8_t periph, uint8_t opcode,
                  const uint8_t *data, uint16_t len)
{
	(void)ctx;

	if (s.count < 8) {
		s.periph[s.count] = periph;
		s.opcode[s.count] = opcode;
		s.len[s.count] = len;
		s.first_byte[s.count] = (len > 0u && data != NULL) ? data[0] : 0u;
	}
	s.count++;

	/* The byte pipe is the only peripheral this firmware claims. */
	if (periph == X8H7_PERIPH_UI || periph == X8H7_PERIPH_H7) {
		return 1;
	}
	s.unknown_returns++;
	return 0;
}

#define CHECK(cond, name)                                      \
	do {                                                   \
		if (!(cond)) {                                 \
			if (x8h7_selftest_failed_case == NULL) { \
				x8h7_selftest_failed_case = (name); \
			}                                      \
			fails++;                               \
		}                                              \
	} while (0)

/*
 * The exchange size these cases build against, NAMED HERE rather than taken
 * from the ceiling (which the link never runs at) or the boot default (which
 * would move the suite's coverage with a configuration choice). It is a
 * length the link really runs at, and the one every recorded result used.
 *
 * Five cases in this file fail at either length; they are the stale ceiling
 * checks on the open list, not a consequence of the length.
 *
 * See docs/notes/shared/x8h7_selftest.md, "The selftest exchange size".
 */
#define SELFTEST_FRAME ((uint16_t)X8H7_SUPERFRAME_ONE_FRAME)

/* The harness's buffer, one constant so `buf` and `big` cannot differ. */
#define SELFTEST_BUF   ((size_t)SELFTEST_FRAME + 64u)

int x8h7_selftest(void)
{
	/*
	 * `big` IS AS LARGE AS `buf`, AND IT WAS SMALLER.
	 *
	 * The ceiling cases below add the largest subframe that fits, and they
	 * expressed that as the declared-length cap - 65524 bytes. `big` held
	 * 1024, so those calls read 65524 bytes out of a 1024-byte array and
	 * handed the result to the builder. Undefined behavior in a selftest,
	 * which is the one place it can be mistaken for a measurement.
	 *
	 * It passed while the cap and this harness's frame coincided. Sizing
	 * both buffers from one constant means the largest subframe the cases
	 * can ask for is one `big` actually holds, whatever that constant
	 * becomes.
	 */
	static uint8_t buf[SELFTEST_BUF];
	static uint8_t big[SELFTEST_BUF];

	/*
	 * The payload region this harness's buffer allows, which is the limit
	 * that binds here - smaller than the declared-length cap, because the
	 * frame is 1024 bytes and the cap is 65528. The ceiling cases below
	 * are written against this rather than against the cap, so they test
	 * the builder's arithmetic at a limit that is real.
	 */
	const size_t region_here = SELFTEST_BUF - X8H7_HDR_BYTES;
	struct x8h7_builder b;
	struct x8h7_stats stats;
	uint16_t size;
	size_t total;
	uint8_t hdr[4];
	int rc;
	int fails = 0;

	x8h7_selftest_failed_case = NULL;
	memset(&stats, 0, sizeof(stats));

	/* ---- the header ------------------------------------------------ */
	x8h7_write_header(hdr, 100u);
	CHECK(hdr[0] == 100u && hdr[1] == 0u, "header length is little-endian");
	CHECK(x8h7_parse_header(hdr, &size, &stats) == X8H7_OK,
	      "a well-formed header parses");
	CHECK(size == 100u, "and yields its length");

	/* MUST REJECT: the check field disagrees with the length. */
	hdr[2] ^= 0xFFu;
	CHECK(x8h7_parse_header(hdr, &size, &stats) == X8H7_E_CHECK,
	      "MUST REJECT a header whose check disagrees with its length");
	CHECK(stats.check_errors == 1u, "the check failure is counted");

	/*
	 * MUST REJECT: a length past what this build will accept, even though
	 * the check field is correct and the protocol's own `size` field can
	 * express it.
	 *
	 * WRITTEN AGAINST THE REGION CAP, so it follows the limit rather than a
	 * constant that happened to exceed it. The band that is both
	 * expressible in 16 bits and illegal is 65529 through 65535 against a
	 * cap of 65528; the 65536 ceiling plus one would wrap to 1.
	 *
	 * See docs/notes/shared/x8h7_selftest.md, "The oversize-header case".
	 */
	x8h7_write_header(hdr, X8H7_MAX_DECLARED + 1u);
	CHECK(x8h7_parse_header(hdr, &size, &stats) == X8H7_E_TOO_LONG,
	      "MUST REJECT a superframe the far end would truncate");
	CHECK(stats.oversize == 1u, "the oversize is counted");

	/* And the document's maximum is now ACCEPTED, which is the change
	 * that invalidated the case above. Asserted so the next person to
	 * raise or lower the ceiling sees both halves move. */
	x8h7_write_header(hdr, X8H7_DOC_MAX);
	CHECK(x8h7_parse_header(hdr, &size, &stats) == X8H7_OK,
	      "the document's maximum is within this build's ceiling");
	CHECK(size == X8H7_DOC_MAX, "and yields its length");
	CHECK(stats.oversize == 1u, "with no further oversize counted");

	/* ---- the reply tag: both subframes or neither -------------------- */
	CHECK(x8h7_begin(&b, buf, sizeof(buf)) == X8H7_OK, "a builder starts");
	CHECK(x8h7_add_tagged(&b, X8H7_PERIPH_ADC, 0x01u, "ab", 2u, 0x5A)
	      == X8H7_OK, "a tagged subframe is added");
	CHECK(b.len == X8H7_HDR_BYTES + (4u + X8H7_TAG_BYTES) + (4u + 2u),
	      "as a tag subframe and then the subframe");
	CHECK(buf[X8H7_HDR_BYTES] == X8H7_PERIPH_PROTOCOL &&
	      buf[X8H7_HDR_BYTES + 1u] == X8H7_OP_TAG &&
	      buf[X8H7_HDR_BYTES + 4u] == 0x5Au,
	      "the tag comes first and carries its byte");
	CHECK(x8h7_add_tagged(&b, X8H7_PERIPH_ADC, 0x01u, "ab", 2u, -1)
	      == X8H7_OK &&
	      b.len == X8H7_HDR_BYTES + (4u + X8H7_TAG_BYTES) + (4u + 2u) +
		       (4u + 2u),
	      "a negative tag adds the subframe alone");
	CHECK(x8h7_add_tagged(&b, X8H7_PERIPH_ADC, 0x01u, "ab", 2u, 256)
	      == X8H7_E_ARG, "MUST REJECT a tag past one byte");
	/* Fill to where the subframe alone would fit but not with its tag. */
	{
		size_t before;
		size_t fill = x8h7_room(&b) - (X8H7_SUBHDR_BYTES + 2u);

		CHECK(x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, big,
			       (uint16_t)fill) == X8H7_OK,
		      "the builder is filled to just under a tagged subframe");
		before = b.len;
		CHECK(x8h7_room(&b) >= 2u, "the subframe alone would still fit");
		CHECK(x8h7_add_tagged(&b, X8H7_PERIPH_ADC, 0x01u, "ab", 2u, 7)
		      == X8H7_E_NO_ROOM,
		      "MUST REJECT a tagged subframe whose tag does not fit with it");
		CHECK(b.len == before,
		      "and adds neither half: no tag is left to name another");
	}

	/* ---- building and walking -------------------------------------- */
	CHECK(x8h7_begin(&b, buf, sizeof(buf)) == X8H7_OK, "a builder starts");
	CHECK(x8h7_add(&b, X8H7_PERIPH_H7, X8H7_OP_FW_VERSION, "0.1.0", 5u)
	      == X8H7_OK, "a subframe is added");
	CHECK(x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, "abc", 3u) == X8H7_OK,
	      "a second subframe is added");
	CHECK(x8h7_add(&b, 0x7Fu, 0x01u, NULL, 0u) == X8H7_OK,
	      "a zero-length subframe for an unclaimed peripheral is added");
	CHECK(x8h7_finish(&b, &total) == X8H7_OK, "the builder finishes");
	CHECK(total == X8H7_HDR_BYTES + (4u + 5u) + (4u + 3u) + (4u + 0u),
	      "the total is header plus each subframe and its own header");

	CHECK(x8h7_parse_header(buf, &size, &stats) == X8H7_OK,
	      "the built header parses");
	CHECK(size == total - X8H7_HDR_BYTES,
	      "the header length excludes the header itself");

	memset(&s, 0, sizeof(s));
	rc = x8h7_parse_payload(&buf[X8H7_HDR_BYTES], size, on_sub, NULL, &stats);
	CHECK(rc == X8H7_OK, "the payload walks");
	CHECK(s.count == 3, "all three subframes were delivered");
	CHECK(s.periph[0] == X8H7_PERIPH_H7 && s.opcode[0] == X8H7_OP_FW_VERSION,
	      "the first subframe keeps its peripheral and opcode");
	CHECK(s.len[0] == 5u && s.first_byte[0] == '0',
	      "and its length and data");
	CHECK(s.periph[1] == X8H7_PERIPH_UI && s.len[1] == 3u,
	      "the second subframe is intact");
	CHECK(s.len[2] == 0u, "a zero-length subframe survives");

	/* An unclaimed peripheral is DELIVERED and COUNTED, so that traffic
	 * for a peripheral this firmware dropped is visible rather than
	 * looking like an idle bus. */
	CHECK(s.unknown_returns == 1, "the unclaimed peripheral reached the callback");
	CHECK(stats.unknown_periph == 1u, "and was counted");

	/* ---- MUST REJECT: a subframe that runs past the superframe ----- */
	/* This is the case the whole bounds check exists for: the subframe
	 * sizes are not covered by any checksum. */
	memset(&stats, 0, sizeof(stats));
	buf[X8H7_HDR_BYTES + 0u] = X8H7_PERIPH_UI;
	buf[X8H7_HDR_BYTES + 1u] = X8H7_OP_DATA;
	buf[X8H7_HDR_BYTES + 2u] = 0xFFu;    /* claims 255 bytes ... */
	buf[X8H7_HDR_BYTES + 3u] = 0x00u;
	memset(&s, 0, sizeof(s));
	rc = x8h7_parse_payload(&buf[X8H7_HDR_BYTES], 8u,   /* ... in only 8 */
	                        on_sub, NULL, &stats);
	CHECK(rc == X8H7_E_MALFORMED,
	      "MUST REJECT a subframe claiming more than the superframe holds");
	CHECK(stats.malformed == 1u, "the malformed subframe is counted");
	CHECK(s.count == 0, "and nothing was delivered from it");

	/* MUST REJECT: a trailing fragment too short to be a subframe header */
	memset(&stats, 0, sizeof(stats));
	x8h7_begin(&b, buf, sizeof(buf));
	x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, "xy", 2u);
	x8h7_finish(&b, &total);
	memset(&s, 0, sizeof(s));
	/* Two extra bytes: a real subframe, then a stub that cannot be one. */
	rc = x8h7_parse_payload(&buf[X8H7_HDR_BYTES],
	                        (uint16_t)(total - X8H7_HDR_BYTES + 2u),
	                        on_sub, NULL, &stats);
	CHECK(rc == X8H7_E_MALFORMED,
	      "MUST REJECT a trailing fragment shorter than a subframe header");
	CHECK(s.count == 1, "the complete subframe before it was still delivered");

	/* ---- the size ceiling ------------------------------------------ */
	/*
	 * THE CEILING IS THE DECLARED-LENGTH CAP, NOT THE PAYLOAD REGION, and
	 * an earlier version of this case asserted the region: it called a
	 * 252-byte declaration "the cap the far end enforces" and passed,
	 * while the driver discarded every such frame on arrival. A ceiling
	 * test that names the wrong ceiling reports a sender as correct for
	 * sending what the receiver throws away.
	 */
	memset(big, 0xA5, sizeof(big));
	x8h7_begin(&b, buf, sizeof(buf));
	/*
	 * AND THE BUFFER IS THE SMALLER OF THE TWO LIMITS HERE, which is why
	 * this asserts the buffer and not the cap.
	 *
	 * `x8h7_room` applies both: the declared-length cap, and the space
	 * actually behind the pointer. This harness builds against a
	 * 1024-byte frame rather than the ceiling - deliberately, because
	 * sizing these buffers from the ceiling put about 131 KB of statics
	 * into a test binary that runs on a simulated part - so the buffer
	 * binds first and the cap cannot be reached from here at all.
	 *
	 * Asserting the cap passed only while the two coincided. It stopped
	 * when the frame this harness builds against was named explicitly
	 * instead of inherited from the boot length, and the failure sat
	 * unnoticed because nothing had run this harness since.
	 */
	CHECK(x8h7_room(&b) == region_here - X8H7_SUBHDR_BYTES,
	      "an empty builder offers the region less one subframe header, "
	      "the buffer being the smaller limit here");
	/* The largest single subframe that fits: the region, less the subframe
	 * header, since the four-byte superframe header is not declared. */
	rc = x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, big,
	              (uint16_t)(region_here - X8H7_SUBHDR_BYTES));
	CHECK(rc == X8H7_OK, "the largest subframe that fits is accepted");
	CHECK(x8h7_room(&b) == 0u, "and then there is room for no other");
	CHECK(x8h7_finish(&b, &total) == X8H7_OK, "and the superframe finishes");
	CHECK(total == region_here + X8H7_HDR_BYTES,
	      "filling it exactly reaches the whole buffer");

	/* MUST REJECT: one byte more */
	x8h7_begin(&b, buf, sizeof(buf));
	rc = x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, big,
	              (uint16_t)(region_here - X8H7_SUBHDR_BYTES + 1u));
	CHECK(rc == X8H7_E_NO_ROOM, "MUST REJECT one byte past the region");

	/*
	 * MUST REJECT AT FINISH, NOT ONLY AT ADD. A caller that ignores an
	 * add() failure must not get a superframe that looks complete and is
	 * missing whichever subframe did not fit.
	 *
	 * KEPT ADJACENT TO THE REFUSED ADD ABOVE, because it reads the
	 * builder that refusal left behind. Moved here when the cases below
	 * were added: those begin a fresh builder, so a finish check after
	 * them tested an unused builder and reported a pass for a guard it
	 * had not exercised.
	 */
	CHECK(x8h7_finish(&b, &total) == X8H7_E_NO_ROOM,
	      "MUST REFUSE to finish a superframe that lost a subframe");

	/*
	 * THE INVARIANT UNDER BOTH CAPS: what this side may declare never
	 * exceeds the payload region. Violating it builds frames the driver
	 * discards whole, which is the failure the two cases above exist for,
	 * and it is checked here rather than only asserted in a comment
	 * because the cap is selected by hand beside the exchange size.
	 */
	/*
	 * THE REGION LOST A WORD ON 2026-12-04 and both comparisons here had
	 * to follow it. The check field used to ride outside the transferred
	 * length, so the region was the transfer less the four-byte header;
	 * the field is now the last word inside it. Leaving these at the old
	 * expression made the condition below flip and enabled a case written
	 * for a cap regime this tree no longer selects - which is how a
	 * correct change to the bound arrived as a selftest failure, and the
	 * right way round: the suite noticed before any image did.
	 */
	CHECK(X8H7_MAX_DECLARED <= X8H7_MAX_SUPERFRAME - X8H7_HDR_BYTES
	      - X8H7_CHECK_BYTES,
	      "the declared cap must fit inside the payload region");

#if X8H7_MAX_DECLARED < (X8H7_MAX_SUPERFRAME - X8H7_HDR_BYTES \
			 - X8H7_CHECK_BYTES)
	/*
	 * MUST REJECT: a declaration that fills the payload region. Four bytes
	 * past the stock driver's cap, room for it in the buffer, and the
	 * exact frame that was being sent and discarded for a day.
	 *
	 * COMPILED OUT WHEN THE CAP IS THE REGION, which is what patch 0008
	 * makes it: there the frame is legal and refusing it would be the
	 * defect. The case is kept rather than deleted so that selecting the
	 * stock cap again restores the guard with it.
	 */
	x8h7_begin(&b, buf, SELFTEST_FRAME);
	rc = x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, big,
	              (uint16_t)(SELFTEST_FRAME - X8H7_HDR_BYTES
	                         - X8H7_SUBHDR_BYTES));
	CHECK(rc == X8H7_E_NO_ROOM,
	      "MUST REJECT a payload filling the region, which the stock "
	      "driver discards whole");
#else
	/*
	 * And under 0008 the same frame is ACCEPTED, which is the whole point
	 * of the patch: one application frame in one exchange.
	 */
	x8h7_begin(&b, buf, SELFTEST_FRAME);
	rc = x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, big,
	              (uint16_t)(SELFTEST_FRAME - X8H7_HDR_BYTES
	                         - X8H7_SUBHDR_BYTES));
	CHECK(rc == X8H7_OK,
	      "a payload filling the region is accepted once the driver's cap "
	      "is the region");
	CHECK(x8h7_finish(&b, &total) == X8H7_OK && total == SELFTEST_FRAME,
	      "and it fills the exchange exactly");
#endif

	/* ---- an empty superframe is legal ------------------------------ */
	/* The bus master initiates every exchange, so this side must be able
	 * to say "nothing from me" without inventing a subframe. */
	x8h7_begin(&b, buf, sizeof(buf));
	CHECK(x8h7_finish(&b, &total) == X8H7_OK, "an empty superframe finishes");
	CHECK(total == X8H7_HDR_BYTES, "and is header only");
	CHECK(x8h7_parse_header(buf, &size, &stats) == X8H7_OK
	      && size == 0u, "an empty superframe parses as zero length");
	memset(&s, 0, sizeof(s));
	CHECK(x8h7_parse_payload(&buf[X8H7_HDR_BYTES], 0u, on_sub, NULL, &stats)
	      == X8H7_OK, "and walks without delivering anything");
	CHECK(s.count == 0, "with no subframes");

	/* ---- the frame stamp ------------------------------------------- */
	/* Stamped and carrying data: the stamp is the first subframe. */
	x8h7_begin(&b, buf, sizeof(buf));
	CHECK(x8h7_add_seq(&b, 0x7Au, 0x05u) == X8H7_OK, "a stamp is added");
	CHECK(x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, "hi", 2u) == X8H7_OK,
	      "and data after it");
	CHECK(x8h7_finish(&b, &total) == X8H7_OK, "a stamped superframe finishes");
	CHECK(x8h7_stamped(&b) == 1, "and reports it went out stamped");
	CHECK(total == X8H7_HDR_BYTES + 2u * X8H7_SUBHDR_BYTES
	               + X8H7_SEQ_BYTES + 2u, "stamp and data both counted");
	CHECK(buf[4] == X8H7_PERIPH_PROTOCOL && buf[5] == X8H7_OP_SEQ &&
	      buf[6] == X8H7_SEQ_BYTES && buf[7] == 0u &&
	      buf[8] == 0x7Au && buf[9] == 0x05u,
	      "the stamp is first: protocol channel, its opcode, two bytes, "
	      "epoch then number");

	/* Stamped and nothing else: header only, no number used. */
	x8h7_begin(&b, buf, sizeof(buf));
	CHECK(x8h7_add_seq(&b, 1u, 2u) == X8H7_OK, "a stamp alone is added");
	CHECK(x8h7_finish(&b, &total) == X8H7_OK, "and finishes");
	CHECK(total == X8H7_HDR_BYTES, "but goes out header only");
	CHECK(x8h7_stamped(&b) == 0, "and does not count as stamped");
	CHECK(x8h7_parse_header(buf, &size, &stats) == X8H7_OK && size == 0u,
	      "and parses as an empty superframe");

	/* Only first: after any other subframe the stamp is refused. */
	x8h7_begin(&b, buf, sizeof(buf));
	(void)x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, "x", 1u);
	CHECK(x8h7_add_seq(&b, 1u, 2u) == X8H7_E_ARG,
	      "MUST REFUSE a stamp that would not be first");

	/* A host walking a stamped frame sees the stamp as one more subframe
	 * on the protocol channel, which a receiver that does not know the
	 * opcode ignores. */
	x8h7_begin(&b, buf, sizeof(buf));
	(void)x8h7_add_seq(&b, 3u, 4u);
	(void)x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, "z", 1u);
	(void)x8h7_finish(&b, &total);
	memset(&s, 0, sizeof(s));
	CHECK(x8h7_parse_payload(&buf[X8H7_HDR_BYTES],
	                         (uint16_t)(total - X8H7_HDR_BYTES), on_sub,
	                         NULL, &stats) == X8H7_OK && s.count == 2 &&
	      s.periph[0] == X8H7_PERIPH_PROTOCOL && s.opcode[0] == X8H7_OP_SEQ &&
	      s.periph[1] == X8H7_PERIPH_UI && s.first_byte[1] == 'z',
	      "a stamped superframe walks as the stamp, then the data");

	/* ---- format S: the stock driver's frame ------------------------ */
	{
		static uint8_t f[X8H7_STOCK_BYTES];
		static const uint8_t req[3] = { 0x01u, 0x02u, 0x03u };
		uint16_t got = 0xFFFFu;

		/* Its idle frame: every byte zero. */
		memset(f, 0, sizeof(f));
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) == X8H7_OK && got == 0u,
		      "the stock driver's all-zero idle frame is a valid empty frame");

		/* A request as the stock driver builds it, tail zeroed. */
		x8h7_begin(&b, f, sizeof(f));
		(void)x8h7_add(&b, X8H7_PERIPH_H7, 0x10u, req, sizeof(req));
		(void)x8h7_add(&b, X8H7_PERIPH_UI, X8H7_OP_DATA, NULL, 0u);
		(void)x8h7_finish(&b, &total);
		memset(&f[total], 0, sizeof(f) - total);
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) == X8H7_OK &&
		      got == (uint16_t)(total - X8H7_HDR_BYTES),
		      "a stock request with a zero tail is valid, at its declared size");

		/* MUST REJECT: a nonzero byte anywhere past the frame. */
		f[sizeof(f) - 1u] = 0x01u;
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) == X8H7_E_TAIL,
		      "MUST REJECT a nonzero byte in the tail, where format P keeps its check word");
		f[sizeof(f) - 1u] = 0u;
		f[total] = 0x80u;
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) == X8H7_E_TAIL,
		      "MUST REJECT a nonzero byte just past the frame");
		f[total] = 0u;

		/* MUST REJECT: a walk that does not end at the declared size. */
		x8h7_write_header(f, (uint16_t)(total - X8H7_HDR_BYTES - 1u));
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) != X8H7_OK,
		      "MUST REJECT a declared size the subframes do not fill exactly");

		/* MUST REJECT: more than the stock driver's 248. */
		memset(f, 0, sizeof(f));
		x8h7_write_header(f, (uint16_t)(X8H7_STOCK_MAX_DECLARED + 4u));
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) == X8H7_E_TOO_LONG,
		      "MUST REJECT a declaration over 248");

		/*
		 * MUST REJECT: format P's empty frame clocked as 8-bit words.
		 * Its header goes out as one 32-bit word, so read a byte at a
		 * time it lands reversed: 55 55 00 00, a size of 0x5555 with a
		 * check of zero, which agree - and the cap refuses it.
		 */
		memset(f, 0, sizeof(f));
		f[0] = 0x55u;
		f[1] = 0x55u;
		CHECK(x8h7_stock_valid(f, sizeof(f), &got) == X8H7_E_TOO_LONG,
		      "MUST REJECT format P's empty header read as format S");
	}

	return fails;
}
