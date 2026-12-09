/*
 * linkverb selftest - its own translation unit, so firmware can leave it out.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE CASES THAT MATTER ARE THE REFUSALS. A dispatcher tested only with verbs
 * it knows, from a caller it trusts, has been tested with the one combination
 * nobody doubted. The marked cases below check: an unknown verb, an
 * unauthorized caller, a build that forgot to wire authorization up at all,
 * a frame type that is not ours, a request too short to contain a verb, and
 * an answer too large to send.
 *
 * ONE OF THEM IS SUBTLE AND IS THE REASON THIS FILE EXISTS. The test named
 * "authorization is checked BEFORE the verb runs" does not check a status
 * code - it checks that the verb's implementation was never entered. A
 * dispatcher that denies after running the work has already done the thing it
 * was refusing.
 */

#include "linkverb.h"

#include <string.h>

const char *linkv_selftest_failed_case = NULL;

struct harness {
	int authorized;
	int open_calls;
	int guarded_calls;
	size_t sent_len;
	uint8_t sent[LINKF_MAX_FRAME];
};

static struct harness h;

static uint8_t verb_open(void *ctx, const uint8_t *args, uint16_t args_len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
	(void)ctx;
	(void)args;
	(void)args_len;
	h.open_calls++;
	if (out_cap < 2u) {
		return LINKV_S_FAILED;
	}
	out[0] = 'h';
	out[1] = 'i';
	*out_len = 2u;
	return LINKV_S_OK;
}

static uint8_t verb_guarded(void *ctx, const uint8_t *args, uint16_t args_len,
                            uint8_t *out, size_t out_cap, size_t *out_len)
{
	(void)ctx;
	(void)args;
	(void)args_len;
	(void)out;
	(void)out_cap;
	/* If this ever increments on a denied call, the dispatcher did the
	 * work before refusing it. */
	h.guarded_calls++;
	*out_len = 0u;
	return LINKV_S_OK;
}

static uint8_t verb_huge(void *ctx, const uint8_t *args, uint16_t args_len,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
	(void)ctx;
	(void)args;
	(void)args_len;
	(void)out;
	/* Claim the whole buffer, which cannot fit beside a three-byte
	 * reply header. The dispatcher must say so rather than truncate. */
	*out_len = out_cap;
	return LINKV_S_OK;
}

static int authorized_hook(void *ctx)
{
	(void)ctx;
	return h.authorized;
}

static void capture(void *ctx, const uint8_t *data, size_t n)
{
	(void)ctx;
	if (n <= sizeof(h.sent)) {
		memcpy(h.sent, data, n);
		h.sent_len = n;
	}
}

static const struct linkv_row rows[] = {
	{ 0x11u, LINKV_OPEN, "open",    verb_open },
	{ 0x12u, LINKV_AUTH, "guarded", verb_guarded },
	{ 0x13u, LINKV_OPEN, "huge",    verb_huge },
};

/* Decode the captured reply frame into its parts. Returns 1 on success.
 * The outputs are zeroed first, so a caller never reads one this did not
 * write, and GCC at -O2 can see that. */
static int reply_parts(uint8_t *verb, uint8_t *seq, uint8_t *status,
                       const uint8_t **data, uint16_t *data_len)
{
	*verb = 0u;
	*seq = 0u;
	*status = 0u;
	*data = NULL;
	*data_len = 0u;

	/* sync(2) type(1) len(1) payload crc(2) - short form, since every
	 * reply in this test is small. */
	if (h.sent_len < 4u) {
		return 0;
	}
	if (h.sent[2] != LINKV_T_REPLY) {
		return 0;
	}
	if (h.sent[3] < 3u) {
		return 0;
	}
	/* The whole frame its length byte declares: header, payload, check.
	 * Without this a short capture would be decoded from bytes a previous
	 * frame left in the buffer. */
	if (h.sent_len < 4u + (size_t)h.sent[3] + 2u) {
		return 0;
	}
	*verb = h.sent[4];
	*seq = h.sent[5];
	*status = h.sent[6];
	*data = &h.sent[7];
	*data_len = (uint16_t)(h.sent[3] - 3u);
	return 1;
}

#define CHECK(cond, name)                                      \
	do {                                                   \
		if (!(cond)) {                                 \
			if (linkv_selftest_failed_case == NULL) { \
				linkv_selftest_failed_case = (name); \
			}                                      \
			fails++;                               \
		}                                              \
	} while (0)

int linkv_selftest(void)
{
	static uint8_t scratch[LINKF_MAX_FRAME];
	struct linkv_table table;
	struct linkv_counters c;
	uint8_t req[8];
	uint8_t verb;
	uint8_t seq;
	uint8_t status;
	const uint8_t *data;
	uint16_t data_len;
	int claimed;
	int fails = 0;

	linkv_selftest_failed_case = NULL;

	memset(&table, 0, sizeof(table));
	table.rows = rows;
	table.count = sizeof(rows) / sizeof(rows[0]);
	table.authorized = authorized_hook;
	table.ctx = NULL;

	CHECK(linkv_find(&table, 0x11u) != NULL, "find locates a present verb");
	CHECK(linkv_find(&table, 0x99u) == NULL, "find returns null for an absent verb");

	/* ---- an open verb dispatches and answers ----------------------- */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	req[0] = 0x11u;
	req[1] = 0x5Au;   /* a sequence byte that must come back unchanged */
	claimed = linkv_handle(&table, &c, LINKV_T_REQUEST, req, 2u,
	                       capture, NULL, scratch, sizeof(scratch));
	CHECK(claimed == 1, "a request frame is claimed");
	CHECK(h.open_calls == 1, "the open verb ran");
	CHECK(reply_parts(&verb, &seq, &status, &data, &data_len),
	      "the reply is a well-formed frame");
	CHECK(verb == 0x11u, "the reply echoes the verb");
	CHECK(seq == 0x5Au, "the reply echoes the sequence byte");
	CHECK(status == LINKV_S_OK, "the open verb reports success");
	CHECK(data_len == 2u && data[0] == 'h' && data[1] == 'i',
	      "the reply carries the verb's data");
	CHECK(c.requests == 1u && c.replies == 1u, "counters moved");

	/* ---- MUST REFUSE: a verb this build does not have -------------- */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	req[0] = 0x99u;
	req[1] = 0x01u;
	linkv_handle(&table, &c, LINKV_T_REQUEST, req, 2u,
	             capture, NULL, scratch, sizeof(scratch));
	CHECK(reply_parts(&verb, &seq, &status, &data, &data_len),
	      "an unknown verb still produces a reply");
	CHECK(status == LINKV_S_UNKNOWN, "MUST REFUSE an unknown verb");
	CHECK(verb == 0x99u && seq == 0x01u,
	      "the refusal echoes what was asked, so a caller can match it");
	CHECK(data_len > 0u, "the refusal carries a readable reason");
	CHECK(c.unknown_verb == 1u, "an unknown verb is counted");

	/* ---- MUST REFUSE: an unauthorized caller ----------------------- */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	h.authorized = 0;
	req[0] = 0x12u;
	req[1] = 0x02u;
	linkv_handle(&table, &c, LINKV_T_REQUEST, req, 2u,
	             capture, NULL, scratch, sizeof(scratch));
	reply_parts(&verb, &seq, &status, &data, &data_len);
	CHECK(status == LINKV_S_DENIED, "MUST REFUSE an unauthorized caller");
	CHECK(c.denied == 1u, "a denial is counted");

	/* THE SUBTLE ONE: the work must not have happened. A dispatcher that
	 * denies after running the verb has already done the thing. */
	CHECK(h.guarded_calls == 0,
	      "authorization is checked BEFORE the verb runs");

	/* ---- the same verb, authorized, does run ----------------------- */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	h.authorized = 1;
	req[0] = 0x12u;
	req[1] = 0x03u;
	linkv_handle(&table, &c, LINKV_T_REQUEST, req, 2u,
	             capture, NULL, scratch, sizeof(scratch));
	reply_parts(&verb, &seq, &status, &data, &data_len);
	CHECK(status == LINKV_S_OK, "an authorized caller is served");
	CHECK(h.guarded_calls == 1, "the guarded verb ran when permitted");

	/* ---- MUST REFUSE: a build that never wired authorization up ---- */
	/* The fail-safe direction for a missing check is deny, not allow. */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	h.authorized = 1;          /* would permit, if it were consulted */
	table.authorized = NULL;   /* but nothing was wired up */
	req[0] = 0x12u;
	req[1] = 0x04u;
	linkv_handle(&table, &c, LINKV_T_REQUEST, req, 2u,
	             capture, NULL, scratch, sizeof(scratch));
	reply_parts(&verb, &seq, &status, &data, &data_len);
	CHECK(status == LINKV_S_DENIED,
	      "MUST REFUSE when no authorization hook is wired up");
	CHECK(h.guarded_calls == 0, "and the guarded verb still did not run");
	table.authorized = authorized_hook;

	/* ---- MUST NOT CLAIM: a frame type that is not ours ------------- */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	claimed = linkv_handle(&table, &c, 0x01u, req, 2u,
	                       capture, NULL, scratch, sizeof(scratch));
	CHECK(claimed == 0, "MUST NOT CLAIM a frame type belonging to someone else");
	CHECK(h.sent_len == 0u, "and must not answer one");
	CHECK(c.requests == 0u, "nor count it as a request");

	/* ---- MUST REFUSE: a request with no room for a verb ------------ */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	req[0] = 0x11u;
	linkv_handle(&table, &c, LINKV_T_REQUEST, req, 1u,
	             capture, NULL, scratch, sizeof(scratch));
	reply_parts(&verb, &seq, &status, &data, &data_len);
	CHECK(status == LINKV_S_BAD_ARGS,
	      "MUST REFUSE a request too short to hold a verb");
	CHECK(h.open_calls == 0, "and must not run anything");

	/* ---- MUST REFUSE: an answer that will not fit ------------------ */
	/* Truncating would send something that looks complete and is not. */
	memset(&h, 0, sizeof(h));
	memset(&c, 0, sizeof(c));
	req[0] = 0x13u;
	req[1] = 0x05u;
	linkv_handle(&table, &c, LINKV_T_REQUEST, req, 2u,
	             capture, NULL, scratch, sizeof(scratch));
	reply_parts(&verb, &seq, &status, &data, &data_len);
	CHECK(status == LINKV_S_TOO_BIG,
	      "MUST REFUSE to truncate an answer that does not fit");
	CHECK(c.too_big == 1u, "an oversized answer is counted");

	return fails;
}
