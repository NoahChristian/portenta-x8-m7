/*
 * Planning a core-clock change: all of the arithmetic, none of the registers.
 *
 * SPDX-License-Identifier: MIT
 *
 * The header says why this is separate. What is here is the rule itself, and
 * it is short enough to read in one go, which is the point of having moved it
 * out of the sequence that runs with interrupts masked.
 */

#include "coreclock_plan.h"

const char *x8h7_clk_plan_failed_case;

int x8h7_clk_plan(uint32_t now_hz, uint32_t target_hz, uint32_t boot_hz,
		  uint32_t loop_hz, uint32_t park_hz, uint32_t hpre,
		  struct x8h7_clk_plan *out)
{
	uint32_t p, peak;
	uint32_t hclk_now, hclk_park, hclk_target;

	if (out == NULL || hpre == 0u || loop_hz == 0u || target_hz == 0u ||
	    now_hz == 0u || boot_hz == 0u || park_hz == 0u) {
		return X8H7_CLK_UNREACHABLE;
	}

	/*
	 * THE CEILING IS THE BOOTED RATE, because that is the rate the voltage
	 * scale was chosen for. Checked before the divider, so a target that
	 * is both too high and unreachable is reported as too high - the
	 * answer a caller can act on, since lowering the request may succeed
	 * where changing the divider cannot.
	 */
	if (target_hz > boot_hz) {
		return X8H7_CLK_ABOVE_BOOT;
	}

	if ((loop_hz % target_hz) != 0u) {
		return X8H7_CLK_UNREACHABLE;
	}

	p = loop_hz / target_hz;

	/*
	 * ODD DIVIDERS ARE NOT SUPPORTED BY THIS OUTPUT, and the vendor's own
	 * header says so beside the setter: "ODD division factor not
	 * supported". The field would take the value, so refusing here is
	 * what stops the part running at a rate nobody computed. This is why
	 * 64 MHz is not reachable from the 960 MHz loop - it would need 15.
	 */
	if (p < 2u || p > 128u || (p & 1u) != 0u) {
		return X8H7_CLK_UNREACHABLE;
	}

	hclk_now = now_hz / hpre;
	hclk_park = park_hz / hpre;
	hclk_target = target_hz / hpre;

	/*
	 * THE WAIT STATES MUST COVER THE HIGHEST BUS CLOCK THE SEQUENCE EVER
	 * RUNS AT, not the one it ends at - and the park is one of the three.
	 * A rule written against the target alone corrupts instruction
	 * fetches on exactly the transition where the park is above both ends.
	 */
	peak = hclk_now;
	if (hclk_park > peak) {
		peak = hclk_park;
	}
	if (hclk_target > peak) {
		peak = hclk_target;
	}

	out->divp = p;
	out->peak_hclk = peak;
	out->target_hclk = hclk_target;
	/* Raised before a rise, lowered after a fall. Neither when the peak is
	 * already the rate in force and the target needs no less. */
	out->raise_before = (peak > hclk_now) ? 1u : 0u;
	out->lower_after = (hclk_target < peak) ? 1u : 0u;

	return X8H7_CLK_OK;
}
