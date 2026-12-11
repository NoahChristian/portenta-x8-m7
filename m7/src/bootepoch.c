/*
 * bootepoch - see bootepoch.h for where this is kept and why not elsewhere.
 *
 * SPDX-License-Identifier: MIT
 *
 * Two registers rather than one packed word, so that what is stored can be
 * read straight out of a debug session without unpacking a tag from a count.
 *
 * The highest two of the thirty-two, deliberately. Anything else that ever
 * uses these registers - the vendor's firmware, a bootloader, a later
 * version of this one - will start at register zero, so starting at the
 * other end is what keeps a collision from being silent. If one happens
 * anyway the tag will not match and the count restarts from one, which is
 * reported rather than mistaken for a continuous count.
 */

#include "bootepoch.h"

#include <zephyr/kernel.h>
#include <soc.h>

#include <stm32_ll_bus.h>
#include <stm32_ll_pwr.h>

/*
 * Printable on purpose: it reads as "X8EP" in a memory dump, which is what
 * identifies the owner of a register nobody documented when the next person
 * finds something in it.
 */
#define BOOTEPOCH_TAG 0x58384550u

#define BOOTEPOCH_TAG_REG   (RTC->BKP30R)
#define BOOTEPOCH_COUNT_REG (RTC->BKP31R)

/*
 * WHY THIS PART RESTARTED, kept beside the count and in the same domain, so
 * it survives the reset it is describing.
 *
 * The problem it solves: when this side cannot get a word out, nothing it
 * knows about itself can be read. Every counter that would say which queue is
 * stuck is published by a verb, and answering a verb needs the channel that
 * is broken. So the part is given a way to leave a note for itself, read back
 * after it has restarted and reported in `whoami`, where the other side sees
 * it as plain text with no driver change needed.
 *
 * Cleared to NONE once it has been read, so a reason describes the restart
 * that just happened and not one from an hour ago.
 */
#define BOOTEPOCH_REASON_REG (RTC->BKP29R)

/*
 * Bounded, because every one of these waits is on a bit that should already
 * have taken effect by the time it is read back.
 *
 * An unbounded spin here would hang during kernel initialization in an image
 * with no console, so the board would come up doing nothing and publishing no
 * reason. This core has been there once already: a double fault left it
 * unhaltable, and clearing the lockup reset it and wiped the registers that
 * would have said why.
 */
#define BOOTEPOCH_SETTLE 64

static uint32_t s_count;
static int s_kept;
static int s_done;

/*
 * The reason this part restarted, as it stood at startup. Declared here with
 * the other startup state because `bootepoch_init` captures it, and the
 * register it comes from is cleared in the same call.
 */
static uint32_t s_reason;

/*
 * The write path needs two things that a system reset has just taken away,
 * and neither is optional:
 *
 *   the clock to the real-time clock block's register interface, gated off
 *   by reset - reading a peripheral whose clock is gated does not return
 *   zero, it faults
 *
 *   write access to the backup domain, which reset disables
 *
 * Reads need only the first. The access bit is turned back off afterwards,
 * so the window in which any stray write could reach the backup domain is
 * the few instructions below rather than the life of the image.
 */
static int open_backup_access(void)
{
	int i;

	LL_PWR_EnableBkUpAccess();
	for (i = 0; i < BOOTEPOCH_SETTLE; i++) {
		if (LL_PWR_IsEnabledBkUpAccess()) {
			return 1;
		}
	}
	return 0;
}

static int enable_register_clock(void)
{
	int i;

	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_RTCAPB);
	for (i = 0; i < BOOTEPOCH_SETTLE; i++) {
		if (LL_APB4_GRP1_IsEnabledClock(LL_APB4_GRP1_PERIPH_RTCAPB)) {
			/* The read-back is the settle: this part needs the
			 * enable to have reached the clock tree before the
			 * first access, and reading the bit is what waits. */
			return 1;
		}
	}
	return 0;
}

void bootepoch_init(void)
{
	uint32_t stored;
	uint32_t next;

	if (s_done) {
		return;
	}
	s_done = 1;
	s_count = 0u;
	s_kept = 0;

	if (!enable_register_clock()) {
		/* Nothing was read and nothing can be. s_count stays zero,
		 * which the status package reports as the key being absent. */
		return;
	}

	if (BOOTEPOCH_TAG_REG == BOOTEPOCH_TAG) {
		stored = BOOTEPOCH_COUNT_REG;
		s_kept = 1;
		/*
		 * Read the note this part left itself before restarting, then
		 * clear it. Read here and not on demand: a caller asking later
		 * would find it cleared and read an engineered restart as an
		 * ordinary one.
		 *
		 * Only trusted when the tag was intact. Without the tag the
		 * domain lost power, and a reason register that was never
		 * written holds whatever the bits came up as.
		 */
		/*
		 * AN ALLOW LIST, so a register holding anything else is read
		 * as "no reason" rather than as a code nobody wrote. Every
		 * reason added to bootepoch.h has to be added here too, or the
		 * part will restart for it and then report an ordinary boot -
		 * leaving a restart the far end can see in the epoch with
		 * nothing anywhere to explain it.
		 */
		s_reason = BOOTEPOCH_REASON_REG;
		if (s_reason != BOOTEPOCH_REASON_MUTE &&
		    s_reason != BOOTEPOCH_REASON_WEDGE) {
			s_reason = BOOTEPOCH_REASON_NONE;
		}
	} else {
		stored = 0u;
		s_kept = 0;
		s_reason = BOOTEPOCH_REASON_NONE;
	}

	/*
	 * A watchdog reset leaves no note, so the reset controller's flag is
	 * the record. Then every flag is cleared, so the next restart is not
	 * read as this one.
	 */
	if (s_reason == BOOTEPOCH_REASON_NONE &&
	    (RCC->RSR & RCC_RSR_IWDG1RSTF) != 0u) {
		s_reason = BOOTEPOCH_REASON_WATCHDOG;
	}
	RCC->RSR |= RCC_RSR_RMVF;

	next = stored + 1u;
	if (next == 0u) {
		/*
		 * Four billion restarts is not reachable on this part, and a
		 * count of zero is this file's way of saying it has no number
		 * - so the wrap is folded to one rather than allowed to say
		 * the opposite of what happened.
		 */
		next = 1u;
		s_kept = 0;
	}

	if (!open_backup_access()) {
		/*
		 * The count could be read but not advanced. Reporting the
		 * value that is already stored would hand the far end the
		 * same epoch on every boot, which reads as a coprocessor
		 * that never restarts. No number is the honest answer.
		 */
		return;
	}

	BOOTEPOCH_COUNT_REG = next;
	BOOTEPOCH_TAG_REG = BOOTEPOCH_TAG;
	/*
	 * Cleared now that it has been captured, so the next restart reports
	 * its own reason rather than inheriting this one. A reason that
	 * outlived the restart it described would make one engineered restart
	 * look like every restart after it.
	 */
	BOOTEPOCH_REASON_REG = BOOTEPOCH_REASON_NONE;
	LL_PWR_DisableBkUpAccess();

	/*
	 * Read back through the same path that will be used to report it, so
	 * that a store which accepted the write and kept nothing is caught
	 * here instead of being published as an epoch for the rest of the
	 * run.
	 */
	if (BOOTEPOCH_COUNT_REG != next ||
	    BOOTEPOCH_TAG_REG != BOOTEPOCH_TAG) {
		s_count = 0u;
		s_kept = 0;
		return;
	}

	s_count = next;
}

uint32_t bootepoch_count(void)
{
	return s_count;
}

int bootepoch_kept(void)
{
	return s_kept;
}

uint32_t bootepoch_reason(void)
{
	return s_reason;
}

const char *bootepoch_reason_text(void)
{
	switch (s_reason) {
	case BOOTEPOCH_REASON_MUTE:
		return "could not announce a waiting reply";
	case BOOTEPOCH_REASON_WEDGE:
		return "exchanges stopped completing and no length restored them";
	case BOOTEPOCH_REASON_WATCHDOG:
		return "the watchdog: a watched thread stopped making progress";
	case BOOTEPOCH_REASON_NONE:
		return "no reason recorded, so an ordinary start";
	default:
		return "a reason this build does not know";
	}
}

void bootepoch_set_reason(uint32_t reason)
{
	if (!open_backup_access()) {
		return;
	}
	BOOTEPOCH_REASON_REG = reason;
}
