/*
 * whoami_app - implementation. See whoami_app.h for the rules.
 *
 * SPDX-License-Identifier: MIT
 */

#include "whoami_app.h"

#include <stdio.h>
#include <string.h>

/* The fixed parts, assembled once at init. */
static struct whoami_info s_info;
static struct whoami_app_cfg s_cfg;
static int s_ready;

/* Preformatted, because the core does no time arithmetic of its own. */
static char s_uptime[24];
static char s_cpu[24];

/*
 * The emit target. The core hands us one line at a time with no newline, so
 * this appends the separator.
 *
 * OVERFLOW TRUNCATES AT A LINE BOUNDARY AND RECORDS THAT IT DID. A report cut
 * mid-line would be parsed by position and silently misread, so the sink
 * stops cleanly and the caller can tell.
 *
 * THE BUFFER IS ALWAYS TERMINATED, AND ONE BYTE IS RESERVED FOR IT. The first
 * version of this returned a length and left the buffer unterminated, which
 * is defensible on paper and wrong in practice: anything handed a char buffer
 * gets printed with %s eventually. It was found by doing exactly that - a
 * short refusal printed the previous, longer report's leftover bytes, and
 * looked like the device leaking a body it had refused to send. The selftest
 * did not catch it because the selftest cleared the buffer first, which real
 * callers do not.
 */
struct sink {
	char *buf;
	size_t cap;
	size_t len;
	int overflowed;
};

static void sink_line(void *ctx, const char *line)
{
	struct sink *s = (struct sink *)ctx;
	size_t n;

	if (s == NULL || s->overflowed) {
		return;
	}
	n = strlen(line);
	/* +1 for the newline, +1 for the terminator this sink always leaves
	 * room for. */
	if (s->len + n + 2u > s->cap) {
		s->overflowed = 1;
		return;
	}
	memcpy(&s->buf[s->len], line, n);
	s->len += n;
	s->buf[s->len++] = '\n';
}

static void format_uptime(void)
{
	uint64_t ms = 0;
	uint64_t total;
	unsigned days;
	unsigned hours;
	unsigned mins;
	unsigned secs;

	if (s_cfg.uptime_ms != NULL) {
		ms = s_cfg.uptime_ms();
	}
	total = ms / 1000u;
	days = (unsigned)(total / 86400u);
	hours = (unsigned)((total / 3600u) % 24u);
	mins = (unsigned)((total / 60u) % 60u);
	secs = (unsigned)(total % 60u);

	(void)snprintf(s_uptime, sizeof(s_uptime), "%ud %02u:%02u:%02u",
	               days, hours, mins, secs);
}

/*
 * A clock rate as text.
 *
 * WRITTEN IN MEGAHERTZ ONLY WHEN THAT IS EXACT. A rate that is not a whole
 * number of kilohertz is written in hertz instead, so the field never rounds
 * silently: the reason it exists is to tell two captures apart, and a rate
 * that printed as the same megahertz figure as a different one would defeat
 * that for the one case where it matters.
 *
 * TAKES ITS DESTINATION, because there are now two of these to write and only
 * one of them can be formatted once. The booted rate is cached at init; the
 * live rate is formatted per report, since caching a value that moves is the
 * defect this whole pair exists to repair.
 */
static void format_hz(char *dst, size_t cap, uint32_t hz)
{
	if (hz == 0u) {
		(void)snprintf(dst, cap, "unreported");
		return;
	}
	if ((hz % 1000u) != 0u) {
		(void)snprintf(dst, cap, "%u Hz", (unsigned)hz);
		return;
	}
	if ((hz % 1000000u) == 0u) {
		(void)snprintf(dst, cap, "%u MHz", (unsigned)(hz / 1000000u));
		return;
	}
	(void)snprintf(dst, cap, "%u.%03u MHz",
	               (unsigned)(hz / 1000000u),
	               (unsigned)((hz % 1000000u) / 1000u));
}

void whoami_app_init(const struct whoami_app_cfg *cfg)
{
	memset(&s_info, 0, sizeof(s_info));
	memset(&s_cfg, 0, sizeof(s_cfg));

	if (cfg != NULL) {
		s_cfg = *cfg;
	}

	s_info.token = WHOAMI_APP_TOKEN;

	/*
	 * A negative unit omits the field entirely, which is what the registry
	 * says a one-board project must do. This project is one board, so the
	 * field never appears - and that is a contract with readers, not a
	 * style choice.
	 */
	s_info.unit = -1;

	s_info.fw = (s_cfg.fw != NULL) ? s_cfg.fw : "0.0.0-unset";
	s_info.project = (s_cfg.project != NULL) ? s_cfg.project
	                                         : "Portenta X8 bring-up";
	s_info.board = (s_cfg.board != NULL) ? s_cfg.board : "unknown";

	/*
	 * When THIS translation unit was compiled. Deliberately not a
	 * timestamp of the core or the toolchain: reporting the second as the
	 * first is how a November image claims September.
	 *
	 * AND NOT THE IMAGE'S BUILD TIME EITHER, which is the reading it
	 * invites. An incremental build that recompiles only the files that
	 * changed leaves this file alone, so the field keeps the stamp of the
	 * last build that happened to touch it: observed 2026-11-29, where a
	 * freshly flashed image reported a time an hour and ten minutes
	 * earlier and briefly looked like the previous image still running.
	 *
	 * What identifies an image is its content hash, which the flashing
	 * tool records before the write and verifies by reading flash back
	 * afterwards. Nothing in this report can substitute for that, and this
	 * field should not be read as trying to.
	 */
	s_info.built = __DATE__ " " __TIME__;

	format_uptime();
	s_info.uptime = s_uptime;

	/* Once, here, rather than per request: it cannot change. */
	format_hz(s_cpu, sizeof(s_cpu), s_cfg.cpu_hz);

	/*
	 * No capabilities are attested yet. "none" is a valid and common
	 * value. Naming an attestation that nothing on this board verifies
	 * would let a host decide it may trust this device's measurements on
	 * the strength of a string we typed.
	 */
	s_info.attest = "none";

	/* NULL speaks means "this core's major only", which is this project's
	 * situation and needs no array. */
	s_info.speaks = NULL;
	s_info.speaks_count = 0;

	s_ready = 1;
}

size_t whoami_app_render(char *buf, size_t cap, int requested_major)
{
	struct sink s;
	int rc;

	if (buf == NULL || cap == 0u) {
		return 0;
	}
	if (!s_ready) {
		/* A report built from the defaults would name a version of
		 * "0.0.0-unset" and a board of "unknown", and a host reading
		 * it would record those as this device's identity. */
		return 0;
	}

	/* The only per-request work, and it is arithmetic on a counter. */
	format_uptime();

	s.buf = buf;
	s.cap = cap;
	s.len = 0;
	s.overflowed = 0;
	buf[0] = '\0';   /* terminated even on every early return below */

	rc = whoami_render(sink_line, &s, &s_info, requested_major);

	/*
	 * rc == 0 is the CONFORMANT REFUSAL: the preamble has been emitted and
	 * we must add nothing further. That is not an error and the preamble is
	 * exactly what the caller needs - it says which schema and which majors
	 * this device speaks, so a reader that asked for the wrong one learns
	 * what to ask for instead of timing out.
	 *
	 * rc == -1 cannot happen while speaks is NULL, but is handled rather
	 * than assumed away: it would mean the caller owns the body for a major
	 * we declared and this core does not emit, and emitting our own fields
	 * underneath that preamble would hand them a body they already said
	 * they cannot parse.
	 */
	if (rc != 1) {
		if (s.overflowed) {
			buf[0] = '\0';
			return 0u;
		}
		buf[s.len] = '\0';
		return s.len;
	}

	/* This project's own extras, in the same columns as the required
	 * fields because whoami_field keeps the grid. */
	whoami_field(sink_line, &s, "link",
	             (s_cfg.link != NULL) ? s_cfg.link : "x8h7 byte pipe, framed");

	{
		size_t i;

		for (i = 0u; i < s_cfg.field_count && s_cfg.fields != NULL; i++) {
			const struct whoami_app_field *f = &s_cfg.fields[i];
			const char *v = (f->value_fn != NULL) ? f->value_fn()
			                                      : f->value;

			if (f->label != NULL && v != NULL && v[0] != '\0') {
				whoami_field(sink_line, &s, f->label, v);
			}
		}
	}

	/*
	 * THE CORE CLOCK, in the identity report rather than only in the
	 * statistics verb. Every microsecond this image reports was converted
	 * with this rate, so two captures taken at different core clocks are
	 * measurements of different machines; a reader holding one capture
	 * had no way to tell which, and the number was reachable only by
	 * asking a second verb that a reader of a saved report cannot ask.
	 *
	 * `core clock` IS ALWAYS THE RATE IN FORCE, which is what a reader of
	 * a saved capture needs, and `boot clock` appears beside it only on a
	 * platform that can re-clock itself. On one that cannot, the hook is
	 * NULL and this emits exactly the one line it always did - a part with
	 * one rate has one rate to report, and a second line saying the same
	 * number twice would be noise in every report it appeared in.
	 *
	 * BOTH LABELS ARE TEN CHARACTERS, which is the limit, and the value
	 * column is fixed at 12 regardless. The grammar is columns, not
	 * whitespace - which is what permits a label with a space in it - so
	 * `core clock` is one label and does not collide with the
	 * specification's own `core`. A reader that splits on whitespace
	 * instead would read this as `core`; that reader is the non-conformant
	 * party, settled by schema 1.0001 over a two-word label a shipping
	 * board emitted.
	 */
	if (s_cfg.cpu_hz_now != NULL) {
		char live[24];

		format_hz(live, sizeof(live), s_cfg.cpu_hz_now());
		whoami_field(sink_line, &s, "core clock", live);
		whoami_field(sink_line, &s, "boot clock", s_cpu);
	} else {
		whoami_field(sink_line, &s, "core clock", s_cpu);
	}

	/*
	 * WHY THIS IMAGE RESTARTED, when it restarted itself on purpose.
	 *
	 * Reported here because of what the fault looks like from the other
	 * side: this end goes mute while the link still reads as healthy, and
	 * every counter that would explain it is published by a verb that
	 * cannot be answered. The explanation can only arrive after a restart,
	 * and it has to arrive in the first thing anybody asks for.
	 *
	 * Absent rather than blank when the platform has nothing to say, so a
	 * target with no store that survives a reset does not claim an
	 * ordinary start it cannot vouch for.
	 */
	if (s_cfg.restart_reason != NULL) {
		const char *why = s_cfg.restart_reason();

		if (why != NULL && why[0] != '\0') {
			whoami_field(sink_line, &s, "restart", why);
		}
	}

	if (s.overflowed) {
		/* Report nothing rather than something cut short: a reader
		 * parses by position and would misread a truncated grid. */
		buf[0] = '\0';
		return 0;
	}
	buf[s.len] = '\0';
	return s.len;
}

uint8_t whoami_app_verb(void *ctx, const uint8_t *args, uint16_t args_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
	int requested = WHOAMI_CORE_MAJOR;
	size_t n;

	(void)ctx;

	if (out == NULL || out_len == NULL) {
		return LINKV_S_FAILED;
	}

	/*
	 * No argument means "the major you speak". One byte names a requested
	 * major. More than one byte is a caller using a protocol we do not
	 * have; picking one of its bytes would answer a question it did not
	 * ask, and it would believe the answer.
	 */
	if (args_len == 1u && args != NULL) {
		requested = (int)args[0];
	} else if (args_len > 1u) {
		n = strlen("expected no argument or one major byte");
		if (n <= out_cap) {
			memcpy(out, "expected no argument or one major byte", n);
			*out_len = n;
		}
		return LINKV_S_BAD_ARGS;
	}

	n = whoami_app_render((char *)out, out_cap, requested);
	if (n == 0u) {
		return LINKV_S_TOO_BIG;
	}
	*out_len = n;
	return LINKV_S_OK;
}
