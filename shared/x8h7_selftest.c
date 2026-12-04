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
 * The exchange size these cases build against.
 *
 * NOT X8H7_MAX_SUPERFRAME, which became the build's absolute CEILING when the
 * length was made negotiable, and is not a length the link ever runs at.
 * Sizing these buffers from it put about 131 KB of statics into a test binary
 * that runs on a simulated Cortex-M, to exercise arithmetic that is identical
 * at every length. The default is a length the link does use, so a failure
 * here is a failure at a real size.
 *
 * AND NOT THE BOOT DEFAULT EITHER, WHICH IT USED TO BE. The boot length is
 * now the fallback, 256 bytes, so that every path which loses
 * synchronization lands in one place. Inheriting it here would have made
 * these buffers 320 bytes, and the size this suite builds against would then
 * move whenever that configuration choice moved - silently, since the cases
 * do not name a length. A suite whose coverage follows a configuration
 * constant is one nobody can read a result from, so the length is named
 * here: still a length the link really runs at, and the one every result
 * recorded from this suite was taken at.
 *
 * Five cases in this file fail at either length, and they failed before this
 * constant was touched. They are the stale ceiling checks on the open list,
 * not a consequence of the length.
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
	 * THIS CASE USED TO NAME X8H7_DOC_MAX AND HAD STOPPED TESTING
	 * ANYTHING. It was written when the build's maximum was 1024, below
	 * the document's 2048, so the document's own maximum was the
	 * shortest length this build would truncate. The ceiling later rose
	 * to 65532 and 2048 became an ordinary legal length - so the case
	 * asserted a rejection that correct code no longer performs, and the
	 * seven failures it caused sat unnoticed because nothing had run this
	 * harness since. Written against the limit rather than against a
	 * constant that happened to exceed it, it follows the limit instead.
	 *
	 * AGAINST THE REGION CAP, NOT THE TRANSFERRED CEILING. This field
	 * declares the payload region, and the ceiling is now 65536 - above
	 * what a 16-bit field can hold - so `ceiling + 1` wrapped to 1 here
	 * and this case declared a one-byte superframe and asserted that a
	 * correct parser rejected it. The band that is both expressible and
	 * illegal is the one just above the region cap: 65529 through 65535
	 * against a cap of 65528.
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

	return fails;
}
