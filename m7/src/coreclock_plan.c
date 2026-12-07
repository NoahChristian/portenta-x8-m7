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
	 * THE CEILING IS THE BOOTED RATE, the highest this image has been seen
	 * to run. The voltage is no longer the reason: x8h7_clk_plan_scale
	 * answers that separately. Checked before the divider, so a target
	 * that is both too high and unreachable is reported as too high - the
	 * answer a caller can act on, since lowering the request may succeed
	 * where changing the divider cannot.
	 */
	if (target_hz > boot_hz) {
		return X8H7_CLK_ABOVE_BOOT;
	}

	p = x8h7_clk_divp_for(loop_hz, target_hz);
	if (p == 0u) {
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

uint32_t x8h7_clk_divp_for(uint32_t loop_hz, uint32_t target_hz)
{
	uint32_t p;

	if (target_hz == 0u || (loop_hz % target_hz) != 0u) {
		return 0u;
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
		return 0u;
	}
	return p;
}

int x8h7_clk_plan_loop(uint32_t target_hz, uint32_t ref_hz, uint32_t boot_muln,
		       uint32_t *muln_out)
{
	uint32_t n, n_min, n_max;

	if (muln_out == NULL || ref_hz == 0u || target_hz == 0u) {
		return X8H7_CLK_UNREACHABLE;
	}

	/* The band, as multipliers of this reference. The field itself takes
	 * 4 to 512, which the band is inside for any reference from 1.9 to
	 * 48 MHz; clamped anyway, so a reference outside that cannot produce a
	 * multiplier the register would truncate. */
	n_min = (X8H7_LOOP_MIN_HZ + ref_hz - 1u) / ref_hz;
	n_max = X8H7_LOOP_MAX_HZ / ref_hz;
	if (n_min < 4u) {
		n_min = 4u;
	}
	if (n_max > 512u) {
		n_max = 512u;
	}
	if (n_min > n_max) {
		return X8H7_CLK_UNREACHABLE;
	}

	if (boot_muln >= n_min && boot_muln <= n_max &&
	    x8h7_clk_divp_for(ref_hz * boot_muln, target_hz) != 0u) {
		*muln_out = boot_muln;
		return X8H7_CLK_OK;
	}
	if (X8H7_SLOW_MULN >= n_min && X8H7_SLOW_MULN <= n_max &&
	    x8h7_clk_divp_for(ref_hz * X8H7_SLOW_MULN, target_hz) != 0u) {
		*muln_out = X8H7_SLOW_MULN;
		return X8H7_CLK_OK;
	}
	for (n = n_max; n >= n_min; n--) {
		if (x8h7_clk_divp_for(ref_hz * n, target_hz) != 0u) {
			*muln_out = n;
			return X8H7_CLK_OK;
		}
	}
	return X8H7_CLK_UNREACHABLE;
}

int x8h7_clk_scale_for(uint32_t sysclk_hz, uint32_t hclk_hz)
{
	static const uint32_t sysclk_max[4] = {
		X8H7_VOS0_SYSCLK_MAX_HZ, X8H7_VOS1_SYSCLK_MAX_HZ,
		X8H7_VOS2_SYSCLK_MAX_HZ, X8H7_VOS3_SYSCLK_MAX_HZ,
	};
	static const uint32_t hclk_max[4] = {
		X8H7_VOS0_HCLK_MAX_HZ, X8H7_VOS1_HCLK_MAX_HZ,
		X8H7_VOS2_HCLK_MAX_HZ, X8H7_VOS3_HCLK_MAX_HZ,
	};
	int s;

	/* From the lowest voltage up, so the first fit is the cheapest. */
	for (s = 3; s >= 0; s--) {
		if (sysclk_hz <= sysclk_max[s] && hclk_hz <= hclk_max[s]) {
			return s;
		}
	}
	return -1;
}

int x8h7_clk_plan_scale(uint32_t target_hz, uint32_t hpre, uint32_t now_scale,
			uint32_t boot_scale, struct x8h7_clk_plan *out)
{
	int need;

	if (out == NULL || hpre == 0u || target_hz == 0u ||
	    now_scale > 3u || boot_scale > 3u) {
		return X8H7_CLK_UNREACHABLE;
	}

	need = x8h7_clk_scale_for(target_hz, target_hz / hpre);
	if (need < 0) {
		return X8H7_CLK_UNREACHABLE;
	}

	/*
	 * A LOWER NUMBER IS A HIGHER VOLTAGE. A target needing a scale below
	 * the booted one's number needs more voltage than boot provided, and
	 * that is refused rather than entered; see the header.
	 */
	if ((uint32_t)need < boot_scale) {
		return X8H7_CLK_ABOVE_BOOT;
	}

	out->vos_target = (uint8_t)need;
	out->vos_raise_first = ((uint32_t)need < now_scale) ? 1u : 0u;
	out->vos_lower_last = ((uint32_t)need > now_scale) ? 1u : 0u;
	return X8H7_CLK_OK;
}
