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
};

/*
 * Work out how to reach `target_hz`, or say why it cannot be reached.
 *
 * Returns X8H7_CLK_OK and fills `out`, or one of X8H7_CLK_UNREACHABLE /
 * X8H7_CLK_ABOVE_BOOT and leaves `out` untouched.
 *
 * `now_hz`   the system clock in force
 * `target_hz`the system clock wanted
 * `boot_hz`  the rate the image booted at, which is the ceiling: that is the
 *            rate Zephyr's clock init chose the voltage scale for
 * `loop_hz`  the loop output, which this never changes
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

int x8h7_clk_plan_selftest(void);
extern const char *x8h7_clk_plan_failed_case;

#endif /* X8H7_CORECLOCK_PLAN_H_ */
