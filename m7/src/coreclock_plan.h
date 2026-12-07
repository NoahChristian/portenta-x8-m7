/*
 * Planning a core-clock change: all of the arithmetic, none of the registers.
 *
 * SPDX-License-Identifier: MIT
 *
 * WHY THIS IS A SEPARATE FILE WITH NO HARDWARE INCLUDES. The rule it carries
 * - which divider reaches a rate, and which bus clock the flash wait states
 * have to cover on the way there - is the part of a clock change that is
 * wrong silently. A wrong divider still programs, and the part then runs at a
 * rate nobody computed; wait states too low for a frequency the sequence
 * passes through corrupt instruction fetches at the one moment there is no
 * way to observe them.
 *
 * In `coreclock.c` that arithmetic sat between a semaphore and an interrupt
 * mask, where no test on a host could reach it and the only way to exercise a
 * case was to flash the part and ask for that rate. Here every case is a
 * function call, and `coreclock_plan_selftest.c` runs them on the simulated
 * core with the toolchain the firmware is built with.
 *
 * Abbreviations per acronyms.md: the phase-locked loop (PLL) whose output
 * divider (DIVP) sets the system clock (SYSCLK), which the bus prescaler
 * divides to the bus clock (HCLK). Nothing here reads a register, so the
 * caller supplies every frequency.
 */
#ifndef X8H7_CORECLOCK_PLAN_H_
#define X8H7_CORECLOCK_PLAN_H_

/*
 * stddef.h for NULL, and it is not incidental: this file compiled inside the
 * firmware only because coreclock.c includes Zephyr's kernel header ahead of
 * it. Built standalone for the test application it did not, which is the
 * first thing moving the arithmetic out of the register sequence found.
 */
#include <stddef.h>
#include <stdint.h>

#include "coreclock.h"

struct x8h7_clk_plan {
	uint32_t divp;         /* the output divider to program */
	uint32_t peak_hclk;    /* the bus clock the wait states must cover */
	uint32_t target_hclk;  /* the bus clock once the target is reached */
	uint8_t raise_before;  /* set the latency before parking */
	uint8_t lower_after;   /* set the latency after arriving */
	/* Filled by x8h7_clk_plan_scale, not by x8h7_clk_plan. */
	uint8_t vos_target;    /* scale 0 to 3 for the target; 3 is the lowest voltage */
	uint8_t vos_raise_first; /* raise the voltage before anything else moves */
	uint8_t vos_lower_last;  /* lower it after the clock and wait states settle */
};

/*
 * ===========================================================================
 * THE VOLTAGE SCALE LIMITS, AND WHY THEY ARE TYPED HERE
 * ===========================================================================
 *
 * The highest system clock and bus clock each voltage scale permits on the
 * STM32H742/743/745/747/750/753/755/757, scale 0 to 3. Scale 0 is the
 * overdrive scale and the highest voltage; scale 3 is the lowest.
 *
 * The vendor's own copy, `UTILS_MAX_FREQUENCY_SCALE*` in
 * `stm32h7xx_ll_utils.c`, is private to that file, and for this line it has
 * no scale 0 entry at all: the scale 0 and scale 1 field values are the same,
 * with overdrive in a separate bit. So it cannot be called, and could not
 * answer for 480 MHz if it could.
 *
 * These are the same figures Zephyr's driver carries upstream for this
 * family as `VOS_CPU_FREQ_LIMITS_MHZ` and `VOS_AHB_FREQ_LIMITS_MHZ` (commit
 * 848d6bb115, 2026-11-20). Scale 2 and 3 also match the vendor's 300 and
 * 200 MHz. `coreclock_plan_selftest.c` restates them as cases, so an edit
 * here fails a test instead of retuning one.
 */
#define X8H7_VOS0_SYSCLK_MAX_HZ  480000000u
#define X8H7_VOS1_SYSCLK_MAX_HZ  400000000u
#define X8H7_VOS2_SYSCLK_MAX_HZ  300000000u
#define X8H7_VOS3_SYSCLK_MAX_HZ  200000000u
#define X8H7_VOS0_HCLK_MAX_HZ    240000000u
#define X8H7_VOS1_HCLK_MAX_HZ    200000000u
#define X8H7_VOS2_HCLK_MAX_HZ    150000000u
#define X8H7_VOS3_HCLK_MAX_HZ    100000000u

/* A scale register reading that names no scale; see `vos_read`. */
#define X8H7_VOS_UNKNOWN         4u

/*
 * The lowest-voltage scale whose limits cover both clocks: 3, 2, 1 or 0.
 * Returns -1 when even scale 0 does not cover them.
 */
int x8h7_clk_scale_for(uint32_t sysclk_hz, uint32_t hclk_hz);

/*
 * Choose the voltage scale for `target_hz` and say which side of the clock
 * change it moves on. Fills the three `vos_*` fields of `out`.
 *
 * `now_scale`  the scale in force, read from the registers
 * `boot_scale` the scale the image booted at. It is the HIGHEST voltage this
 *              code will set: scale 0 is only legal under the supply
 *              configuration Zephyr chose at boot, so a scale above the
 *              booted one is refused rather than entered.
 *
 * Returns X8H7_CLK_OK, X8H7_CLK_ABOVE_BOOT when the target needs more
 * voltage than the booted scale, or X8H7_CLK_UNREACHABLE for an argument it
 * cannot use, including an unknown scale reading. `out` is untouched unless
 * it returns X8H7_CLK_OK.
 *
 * A RISE IN VOLTAGE GOES FIRST AND A FALL GOES LAST. Every clock the
 * sequence passes through - the rate in force, the oscillator park and the
 * target - has to be inside the scale in force at that moment. Raising the
 * voltage first covers all three, because a higher scale permits more.
 * Lowering it last means it only ever has to cover the target.
 */
int x8h7_clk_plan_scale(uint32_t target_hz, uint32_t hpre, uint32_t now_scale,
			uint32_t boot_scale, struct x8h7_clk_plan *out);

/*
 * Work out how to reach `target_hz`, or say why it cannot be reached.
 *
 * Returns X8H7_CLK_OK and fills `out`, or one of X8H7_CLK_UNREACHABLE /
 * X8H7_CLK_ABOVE_BOOT and leaves `out` untouched.
 *
 * `now_hz`   the system clock in force
 * `target_hz`the system clock wanted
 * `boot_hz`  the rate the image booted at, which is the ceiling: it is the
 *            highest rate this image has been seen to run. Whether the
 *            voltage covers a rate is answered by x8h7_clk_plan_scale
 * `loop_hz`  the loop output to divide; x8h7_clk_plan_loop chooses it
 * `park_hz`  the system clock while parked on the oscillator
 * `hpre`     the bus prescaler, fixed by the device tree
 *
 * THE PARK IS COUNTED AS A RISE OF ITS OWN, which is the case that makes this
 * worth testing. Going from 8 MHz up to 16 the park at 64 is far above both
 * ends, so the wait states have to cover 32 MHz of bus before the park even
 * though the target only ever needs 8.
 */
int x8h7_clk_plan(uint32_t now_hz, uint32_t target_hz, uint32_t boot_hz,
		  uint32_t loop_hz, uint32_t park_hz, uint32_t hpre,
		  struct x8h7_clk_plan *out);

/*
 * ===========================================================================
 * CHOOSING THE LOOP, WHICH IS THE MULTIPLIER (DIVN)
 * ===========================================================================
 *
 * The loop output is the reference times the multiplier, and it must stay
 * inside the wide-range band this part declares for it, 192 to 960 MHz
 * (`st,vcoh-frequency-range` in stm32h7_dualcore.dtsi). Zephyr chose the wide
 * range and the input range from the 8 MHz reference at boot; neither depends
 * on the multiplier, so every loop in that band runs with both left as they
 * are, and this file never writes them.
 */
#define X8H7_LOOP_MIN_HZ  192000000u
#define X8H7_LOOP_MAX_HZ  960000000u

/*
 * The multiplier the build-time slow rungs use, from
 * `m7/boards/coreclock.overlay`: 64 MHz and 4 MHz were built from a 256 MHz
 * loop. Preferring it at runtime makes a commanded 64 or 4 MHz the same
 * operating point as the image built for that rung, so the two sets of
 * tables differ in how the clock was reached and in nothing else.
 */
#define X8H7_SLOW_MULN    32u

/*
 * The output divider that takes `loop_hz` to `target_hz`, or 0 when none
 * does: the loop must divide evenly, and the divider must be even and 2 to
 * 128.
 */
uint32_t x8h7_clk_divp_for(uint32_t loop_hz, uint32_t target_hz);

/*
 * Choose the multiplier for `target_hz`. Returns X8H7_CLK_OK and writes
 * `*muln_out`, or X8H7_CLK_UNREACHABLE and leaves it alone.
 *
 * `ref_hz`    the loop's reference, oscillator over DIVM. Zero means the
 *             reference is not known - the loop booted fractional - and then
 *             nothing is reachable through this function
 * `boot_muln` the multiplier the image booted with
 *
 * THE ORDER IS FIXED AND DEPENDS ONLY ON THE TARGET, never on the rate in
 * force, so a rung lands on one operating point whichever rung it was
 * commanded from:
 *
 *   1. the booted multiplier - every rung the production loop reaches keeps
 *      the loop it has always had, so the existing tables stay comparable
 *   2. X8H7_SLOW_MULN - the build-time slow loop, see above
 *   3. any other multiplier in the band, highest loop first
 *
 * `freq_table.md` lists the choice for every whole-megahertz rate, and
 * `tools/freqtable.py` generates it from the same rule.
 */
int x8h7_clk_plan_loop(uint32_t target_hz, uint32_t ref_hz, uint32_t boot_muln,
		       uint32_t *muln_out);

int x8h7_clk_plan_selftest(void);
extern const char *x8h7_clk_plan_failed_case;

#endif /* X8H7_CORECLOCK_PLAN_H_ */
