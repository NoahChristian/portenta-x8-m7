/*
 * bootepoch - how many times this coprocessor has started, kept where a
 * reset cannot reach it.
 *
 * SPDX-License-Identifier: MIT
 *
 * The transport's status package needs a number that changes when this end
 * restarts and at no other time. It is a counter in the backup registers of
 * the real-time clock block, cleared only by a backup domain reset or by
 * that domain losing power - not by a system reset, a watchdog, or the reset
 * the application processor asserts to reflash this core.
 *
 * It does not survive the board losing power: the backup supply pin is not
 * wired to a cell on this carrier. That is reported - see bootepoch_kept.
 * See docs/notes/m7/bootepoch.md, "Where the count is kept".
 */

#ifndef BOOTEPOCH_H
#define BOOTEPOCH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Read the count, add one, and store it. Call once, early, before anything
 * reports an epoch.
 *
 * Idempotent in the sense that matters: a second call does not increment
 * again, so a caller that is not sure whether initialization has run cannot
 * invent a restart.
 */
void bootepoch_init(void);

/*
 * This boot's number, counting from one.
 *
 * Zero means there is no number to report - the backup domain could not be
 * opened for writing, so the count could not be advanced. The status package
 * omits the key entirely in that case rather than sending a zero, because an
 * epoch that never changes would read as a coprocessor that never restarts,
 * which is the one conclusion this whole mechanism exists to prevent.
 */
uint32_t bootepoch_count(void);

/*
 * 1 when the stored count was found intact and continued, 0 when it was not
 * and the count restarted from one.
 *
 * Reported to the far end as `epoch_valid`, because an epoch that went
 * backwards needs an explanation: without this the reader has to guess
 * between a store that lost power and a package arriving out of order.
 */
int bootepoch_kept(void);

/*
 * WHY THIS PART RESTARTED, FOR THE CASES WHERE IT CHOSE TO.
 *
 * The problem being solved, in plain terms: the application processor owns
 * the clock on this link. This side gets a word out only by raising a request
 * line and then being clocked. If it ends up with a reply waiting and no way
 * to announce it, it is mute - and from the other side the link reads as
 * healthy, because the exchanges that side starts still complete and still
 * pass their check. Nothing this side knows about itself can be read, because
 * every counter that would explain it is published by a verb and answering a
 * verb needs the channel that is broken.
 *
 * So the part leaves itself a note before restarting, in a register the reset
 * does not clear, and reports it in `whoami` once it is talking again. That
 * is the one route by which a fault in the outgoing direction can explain
 * itself: after the fact, out of the far side of a restart.
 */
#define BOOTEPOCH_REASON_NONE 0u

/* It had something to send and could not announce it for about ten seconds,
 * so it restarted rather than stay silent until a person intervened. */
#define BOOTEPOCH_REASON_MUTE 0x4D555445u   /* "MUTE" in a memory dump */

/*
 * Its exchanges stopped completing and no length it chose brought them back
 * for about thirty seconds, so it restarted rather than stay wedged.
 * See docs/notes/m7/bootepoch.md, "The wedge this reason names".
 *
 * Distinct from MUTE because the two want different reading. Mute is this side
 * having something to say and no way to say it, with the link otherwise
 * healthy from the far end's view. This is the exchanges themselves having
 * stopped, which the far end can see.
 */
#define BOOTEPOCH_REASON_WEDGE 0x5745444Eu  /* "WEDN" in a memory dump */

/*
 * The independent watchdog reset it: a thread m7/src/wdog.c watches stopped
 * making progress. Never written to the backup register, because a part that
 * has hung cannot leave a note. Read from the reset controller's own flag at
 * startup instead, and only when no note was left.
 */
#define BOOTEPOCH_REASON_WATCHDOG 0x57444F47u  /* "WDOG" */

/* The raw code read at startup, or NONE. */
uint32_t bootepoch_reason(void);

/* The same thing as a sentence, for the identity reply. Never NULL. */
const char *bootepoch_reason_text(void);

/*
 * Record a reason, to be read after the restart that follows.
 *
 * Call immediately before resetting. It does not reset anything itself: the
 * caller decides when, so a reason can be stored by code that then goes on to
 * do something else if the reset turns out to be unnecessary.
 */
void bootepoch_set_reason(uint32_t reason);

#ifdef __cplusplus
}
#endif

#endif /* BOOTEPOCH_H */
