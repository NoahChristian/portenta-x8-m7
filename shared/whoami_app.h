/*
 * whoami_app - this project's identity report, served over the link.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHAT THIS IS NOT. It is not an implementation of the report format. That is
 * shared/whoami_core.{c,h}, which is vendored byte-identical from its
 * specification and must never be edited here - tools/whoami_vendor_check.py
 * enforces that, and the commit gate runs it. This file is only the glue: it
 * assembles the facts THIS project knows and hands them to the core.
 *
 * READY VALUES, ASSEMBLED ONCE. struct whoami_info is filled at init and not
 * recomputed per request, and that is a correctness rule rather than an
 * optimization. The format was hand-written three times on three boards
 * before the shared core existed, and all three independently put input or
 * output on the request path - one of them a 31 kilobyte flash checksum, on
 * an endpoint anybody could call. The core's own header says so. Anything
 * expensive belongs in init.
 *
 * Formatting the uptime per request is fine: it is integer arithmetic on a
 * counter the platform already keeps, not a read of anything.
 *
 * PLATFORM-FREE, LIKE EVERYTHING ELSE IN THIS DIRECTORY. The platform passes
 * in a function that returns milliseconds since boot. This file does not call
 * a clock, so it compiles for the Cortex-M7, the Cortex-M4 and the
 * application processor's Linux side alike.
 *
 * THE TOKEN IS REGISTERED, NOT INVENTED. Two applications claiming one appid
 * token is a quiet failure: a host picks whichever answered first and
 * everything after it is confidently wrong. So the token comes from the
 * registry, one per firmware image, and a build for a target with no
 * registered token refuses to compile rather than guessing.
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
#    error "No registered appid token for this target. Define WHOAMI_APP_TOKEN, \
and register it first - an unregistered token is worse than none, because a \
host will match on it and be confidently wrong."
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
