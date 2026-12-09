/*
 * whoami_app - this project's identity report, served over the link.
 *
 * SPDX-License-Identifier: MIT
 *
 * GLUE ONLY. The report format is shared/whoami_core.{c,h}, vendored
 * byte-identical and never edited here (tools/whoami_vendor_check.py). This
 * file assembles the facts THIS project knows and hands them to the core.
 *
 * READY VALUES, ASSEMBLED ONCE: struct whoami_info is filled at init, and
 * nothing on the request path does input or output. Only the uptime is
 * formatted per request, as arithmetic on a counter.
 *
 * PLATFORM-FREE: the platform passes in milliseconds since boot.
 *
 * THE TOKEN IS REGISTERED, NOT INVENTED: a target with no token refuses to
 * compile.
 * See docs/notes/shared/whoami_app.md, "Glue, ready values and the token".
 */

#ifndef WHOAMI_APP_H
#define WHOAMI_APP_H

#include <stddef.h>
#include <stdint.h>

#include "linkverb.h"
#include "whoami_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One token per firmware image, taken from the registry. The split is per
 * image rather than per project because a token's job is to say WHICH
 * FIRMWARE ANSWERED - a sibling project on this bench had to split its single
 * token into two after the fact, which is a breaking change, so this one
 * starts split.
 */
#if !defined(WHOAMI_APP_TOKEN)
#  if defined(CONFIG_SOC_STM32H747XX_M7)
#    define WHOAMI_APP_TOKEN "portenta-x8-m7"
#  elif defined(CONFIG_SOC_STM32H747XX_M4)
#    define WHOAMI_APP_TOKEN "portenta-x8-m4"
#  else
#    error "No appid token for this target. Define WHOAMI_APP_TOKEN, and add it \
to the registry first - the registry is where a clash with a token some other \
firmware already claims becomes visible. Two images answering to one token \
means a host matching on it takes whichever replied first and reports that \
board's identity for the other one."
#  endif
#endif

struct whoami_app_cfg {
	const char *fw;       /* this image's version */
	const char *project;  /* human-readable name */
	const char *board;    /* build target or hardware identifier */

	/*
	 * Milliseconds since boot. Supplied by the platform because this file
	 * does not get to know what a clock is on a given target.
	 *
	 * A NULL hook is legal and reports an uptime of zero rather than
	 * refusing: an unknown uptime is a cosmetic gap, and refusing to
	 * identify at all over it would be worse. The field is never absent,
	 * because a reader parses by position.
	 */
	uint64_t (*uptime_ms)(void);

	/*
	 * Why this image restarted, as a sentence, or NULL.
	 *
	 * IN THE IDENTITY REPORT, NOT A STATISTICS VERB: the fault it explains
	 * is this side going mute, when no verb can be answered, so the
	 * explanation arrives after a restart in the first thing asked for.
	 *
	 * A NULL hook reports nothing and is legal: a target with no store
	 * that survives a reset has no honest answer to give.
	 * See docs/notes/shared/whoami_app.md, "Restart reason placement".
	 */
	const char *(*restart_reason)(void);

	/*
	 * The core clock this image BOOTED at, in hertz.
	 *
	 * A PLAIN VALUE RATHER THAN A HOOK, and `cpu_hz_now` below is what a
	 * platform that can re-clock itself supplies instead. The distinction
	 * is the point of both fields: this one is set before `main` runs from
	 * the device tree, so it is a property of the image, and a target that
	 * cannot change its clock has nothing else to say.
	 *
	 * Zero means the platform did not supply it, and the field reads
	 * `unreported` rather than `0 MHz` - a clock of zero is not a rate a
	 * running part can have, so printing it as one would be a number a
	 * reader could average.
	 */
	uint32_t cpu_hz;

	/*
	 * THE RATE THE PART IS RUNNING RIGHT NOW, AND WHY IT IS A SECOND FIELD.
	 *
	 * NULL on every target that cannot re-clock itself: `core clock`
	 * carries `cpu_hz` and no `boot clock` line is emitted, byte-for-byte
	 * what this layer produced before this hook existed.
	 *
	 * SUPPLIED WHERE THE RATE MOVES AT RUN TIME: `core clock` carries this
	 * and `boot clock` carries `cpu_hz`. The announcement labels a capture,
	 * so it must follow the rate. Both, because the live rate produced the
	 * microseconds and the booted rate is the ceiling a change is refused
	 * above.
	 * See docs/notes/shared/whoami_app.md, "The live clock field".
	 */
	uint32_t (*cpu_hz_now)(void);

	/*
	 * How this image is reached, for the `link` line. NULL keeps the
	 * Cortex-M7's wording, "x8h7 byte pipe, framed", so an image that does
	 * not set it reports exactly what it reported before this field
	 * existed. The Cortex-M4 is not on the byte pipe at all - the M7
	 * relays it - and saying otherwise would send a reader to the wrong
	 * transport when its answers stop.
	 */
	const char *link;

	/*
	 * This image's own state lines, after `link` and in this order. A
	 * second processor reports what its role is doing - the shape a
	 * relayed identity takes on this bench, where the host passes the
	 * second chip's report through exactly as that chip emitted it.
	 *
	 * Each row gives a fixed `value` or a `value_fn` called per request;
	 * a function is for state that moves, and must not do input or output
	 * - see the note at the top of this file. A row whose value comes out
	 * NULL or empty is left out rather than printed blank.
	 */
	const struct whoami_app_field *fields;
	size_t field_count;
};

struct whoami_app_field {
	const char *label;            /* ten characters at most */
	const char *value;
	const char *(*value_fn)(void);
};

/* Assemble the report's fixed parts. Call once, before serving anything. */
void whoami_app_init(const struct whoami_app_cfg *cfg);

/*
 * The whoami verb, shaped to fit a linkv_table row directly.
 *
 * args may be empty, meaning "the major you speak", or one byte naming a
 * requested major. The negotiation itself - answer in the major asked for, or
 * answer with the preamble alone - lives in the vendored core and is not
 * reimplemented here.
 */
uint8_t whoami_app_verb(void *ctx, const uint8_t *args, uint16_t args_len,
                        uint8_t *out, size_t out_cap, size_t *out_len);

/* Render into a caller's buffer, for a console or a test. Returns the number
 * of bytes written, or 0 if nothing would fit. */
size_t whoami_app_render(char *buf, size_t cap, int requested_major);

int whoami_app_selftest(void);
extern const char *whoami_app_selftest_failed_case;

#ifdef __cplusplus
}
#endif

#endif /* WHOAMI_APP_H */
