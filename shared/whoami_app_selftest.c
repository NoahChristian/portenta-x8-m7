/*
 * whoami_app selftest.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE CASE THAT MATTERS MOST IS THE REFUSAL. Asked for a major this device
 * does not speak, it must emit the two preamble lines and NOTHING ELSE. A
 * device that helpfully sends its body anyway hands the caller a report it has
 * already said it cannot parse - which the specification calls the violation,
 * not a kindness. That is checked here by asserting the appid line is absent,
 * not merely that a status came back.
 *
 * The other one worth naming: the unit field must be ABSENT. This is a
 * one-board project, the registry records it as one board, and a report that
 * carries `unit 1` disagrees with the registry about what this project is.
 */

#include "whoami_app.h"

#include <string.h>

const char *whoami_app_selftest_failed_case = NULL;

static uint64_t fake_uptime(void)
{
	return 3723000u;  /* 1h 2m 3s, so the formatting is visibly exercised */
}

static int has_line_prefix(const char *text, const char *prefix)
{
	size_t plen = strlen(prefix);
	const char *p = text;

	while (p != NULL && *p != '\0') {
		if (strncmp(p, prefix, plen) == 0) {
			return 1;
		}
		p = strchr(p, '\n');
		if (p != NULL) {
			p++;
		}
	}
	return 0;
}

#define CHECK(cond, name)                                            \
	do {                                                         \
		if (!(cond)) {                                       \
			if (whoami_app_selftest_failed_case == NULL) { \
				whoami_app_selftest_failed_case = (name); \
			}                                            \
			fails++;                                     \
		}                                                    \
	} while (0)

int whoami_app_selftest(void)
{
	static char buf[1024];
	struct whoami_app_cfg cfg;
	size_t n;
	uint8_t out[1024];
	size_t out_len;
	uint8_t arg;
	uint8_t status;
	int fails = 0;

	whoami_app_selftest_failed_case = NULL;

	memset(&cfg, 0, sizeof(cfg));
	cfg.fw = "0.1.0";
	cfg.project = "Portenta X8 bring-up";
	cfg.board = "arduino_portenta_x8";
	cfg.uptime_ms = fake_uptime;
	cfg.cpu_hz = 480000000u;

	/* MUST REFUSE: rendering before init would emit a report of defaults
	 * that a reader would believe. */
	n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
	CHECK(n == 0u, "MUST REFUSE to render before init");

	whoami_app_init(&cfg);

	/* ---- the normal report ---------------------------------------- */
	memset(buf, 0, sizeof(buf));
	n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
	CHECK(n > 0u, "a report is produced after init");
	CHECK(has_line_prefix(buf, "schema "), "the report opens with schema");
	CHECK(has_line_prefix(buf, "speaks "), "the preamble carries speaks");
	CHECK(has_line_prefix(buf, "appid "), "the report carries an appid line");
	CHECK(strstr(buf, WHOAMI_APP_TOKEN) != NULL,
	      "the appid line carries the registered token");
	CHECK(strstr(buf, "0.1.0") != NULL, "the appid line carries the version");
	CHECK(has_line_prefix(buf, "project "), "project is present");
	CHECK(has_line_prefix(buf, "board "), "board is present");
	CHECK(has_line_prefix(buf, "built "), "built is present");
	CHECK(has_line_prefix(buf, "uptime "), "uptime is present");
	CHECK(has_line_prefix(buf, "attest "), "attest is present");
	CHECK(strstr(buf, "1:02:03") != NULL,
	      "the uptime is formatted from the platform's counter");
	CHECK(has_line_prefix(buf, "link "), "this project's own extra field appears");
	CHECK(strstr(buf, "core clock") != NULL, "the core clock is reported");
	CHECK(strstr(buf, "480 MHz") != NULL,
	      "and it is the rate the platform supplied, in megahertz");

	/* THE UNIT FIELD MUST BE ABSENT. One board, per the registry. */
	CHECK(!has_line_prefix(buf, "unit "),
	      "MUST OMIT the unit field for a one-board project");

	/* ---- MUST REFUSE: a major this device does not speak ----------- */
	memset(buf, 0, sizeof(buf));
	n = whoami_app_render(buf, sizeof(buf), 99);
	CHECK(n > 0u, "a refusal still emits the preamble");
	CHECK(has_line_prefix(buf, "schema "), "the refusal carries schema");
	CHECK(has_line_prefix(buf, "speaks "), "the refusal carries speaks");
	/* The whole point: the body must NOT be there. */
	CHECK(!has_line_prefix(buf, "appid "),
	      "MUST NOT emit a body for a major it was not asked for");
	CHECK(!has_line_prefix(buf, "link "),
	      "MUST NOT emit extras after a refusal either");
	CHECK(strstr(buf, "core clock") == NULL,
	      "and the core clock is an extra, so it goes with them");

	/*
	 * ---- THE BUFFER MUST BE TERMINATED, AND THIS TEST MUST NOT CLEAR IT
	 *
	 * This is the case the rest of this file was missing. Every other
	 * check above memsets buf first, so an unterminated buffer still read
	 * correctly - and the real bug only appeared when something printed a
	 * short report into a buffer still holding a longer one. A refusal then
	 * displayed the previous body and looked like a device leaking what it
	 * had just refused to send.
	 *
	 * So: fill with junk on purpose, and require that the string length
	 * equals the returned length. Clearing the buffer here would restore
	 * the blind spot.
	 */
	memset(buf, 'Z', sizeof(buf));
	n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
	CHECK(n > 0u, "a report is produced into a dirty buffer");
	CHECK(strlen(buf) == n,
	      "the report is NUL-terminated at exactly the returned length");

	memset(buf, 'Z', sizeof(buf));
	n = whoami_app_render(buf, sizeof(buf), 99);
	CHECK(n > 0u, "a refusal is produced into a dirty buffer");
	CHECK(strlen(buf) == n,
	      "the refusal is NUL-terminated at exactly the returned length");
	CHECK(!has_line_prefix(buf, "appid "),
	      "the refusal shows no body even in a dirty buffer");

	/* A refused report must be SHORTER than a granted one. If they match,
	 * something emitted a body it should not have. */
	{
		static char granted[1024];
		size_t gn;

		memset(granted, 'Z', sizeof(granted));
		gn = whoami_app_render(granted, sizeof(granted), WHOAMI_CORE_MAJOR);
		CHECK(n < gn, "a refusal is strictly shorter than a granted report");
	}

	/* ---- MUST REFUSE: a buffer too small for a whole report -------- */
	/* Truncating would be parsed by position and silently misread. */
	n = whoami_app_render(buf, 32, WHOAMI_CORE_MAJOR);
	CHECK(n == 0u, "MUST REFUSE to emit a truncated report");

	/* ---- the verb wrapper ------------------------------------------ */
	out_len = 0;
	status = whoami_app_verb(NULL, NULL, 0, out, sizeof(out), &out_len);
	CHECK(status == LINKV_S_OK, "the verb answers a bare request");
	CHECK(out_len > 0u, "the verb produces a body");

	arg = (uint8_t)WHOAMI_CORE_MAJOR;
	out_len = 0;
	status = whoami_app_verb(NULL, &arg, 1u, out, sizeof(out), &out_len);
	CHECK(status == LINKV_S_OK, "the verb answers an explicit major");

	arg = 99u;
	out_len = 0;
	status = whoami_app_verb(NULL, &arg, 1u, out, sizeof(out), &out_len);
	CHECK(status == LINKV_S_OK,
	      "an unsupported major is answered, not errored - the preamble IS the answer");
	CHECK(out_len > 0u && memchr(out, 'a', out_len) != NULL, "and it is non-empty");

	/* MUST REFUSE: two argument bytes is a protocol we do not have.
	 * Picking one of them would answer a question the caller did not ask,
	 * and the caller would believe the answer. */
	{
		uint8_t two[2] = { 1u, 2u };

		out_len = 0;
		status = whoami_app_verb(NULL, two, 2u, out, sizeof(out), &out_len);
		CHECK(status == LINKV_S_BAD_ARGS,
		      "MUST REFUSE more than one argument byte");
	}

	/* MUST REFUSE: an output buffer too small, reported rather than cut */
	out_len = 0;
	status = whoami_app_verb(NULL, NULL, 0, out, 16u, &out_len);
	CHECK(status == LINKV_S_TOO_BIG,
	      "MUST REPORT an answer that will not fit, rather than truncating");

	/*
	 * ---- HOW THE CORE CLOCK IS WRITTEN -----------------------------
	 *
	 * Last, because each case re-initializes with a different rate and
	 * nothing after it may depend on the configuration above.
	 *
	 * The three branches exist because this field's whole job is telling
	 * two captures apart. A rate written in megahertz when megahertz
	 * cannot express it would make two different clocks print the same,
	 * which is the one failure the field cannot be allowed to have.
	 */
	{
		struct whoami_app_cfg c2 = cfg;

		/* A rate that is a whole number of megahertz. */
		c2.cpu_hz = 24000000u;
		whoami_app_init(&c2);
		memset(buf, 0, sizeof(buf));
		n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
		CHECK(n > 0u && strstr(buf, "24 MHz") != NULL,
		      "a whole megahertz rate is written as megahertz");

		/* A whole number of kilohertz, but not of megahertz. */
		c2.cpu_hz = 7500000u;
		whoami_app_init(&c2);
		memset(buf, 0, sizeof(buf));
		n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
		CHECK(n > 0u && strstr(buf, "7.500 MHz") != NULL,
		      "a fractional megahertz rate keeps its kilohertz");

		/* Not a whole kilohertz: megahertz would drop part of it, so
		 * it is written in hertz instead. */
		c2.cpu_hz = 479999999u;
		whoami_app_init(&c2);
		memset(buf, 0, sizeof(buf));
		n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
		CHECK(n > 0u && strstr(buf, "479999999 Hz") != NULL,
		      "a rate megahertz cannot express is written in hertz");
		CHECK(strstr(buf, "480 MHz") == NULL,
		      "and is NOT rounded to the rate it is nearly");

		/* No platform value. A clock of zero is not a rate a running
		 * part can have, so it must not print as one. */
		c2.cpu_hz = 0u;
		whoami_app_init(&c2);
		memset(buf, 0, sizeof(buf));
		n = whoami_app_render(buf, sizeof(buf), WHOAMI_CORE_MAJOR);
		CHECK(n > 0u && strstr(buf, "unreported") != NULL,
		      "an unsupplied core clock reads as unreported");
		CHECK(strstr(buf, "0 MHz") == NULL,
		      "and NOT as a rate of zero");

		/* Left as it was found, so this block cannot change what a
		 * later caller of the selftest sees. */
		whoami_app_init(&cfg);
	}

	return fails;
}
