/*
 * Cases for the core-clock planner.
 *
 * SPDX-License-Identifier: MIT
 *
 * NOT LINKED INTO THE FIRMWARE. Listed only by tests/linkframe, so these
 * cases cost the image nothing and run on the simulated core with the
 * toolchain the firmware is built with - the word size and alignment rules
 * the code will actually meet.
 *
 * WHAT THESE ARE EVIDENCE ABOUT, stated because a passing selftest has been
 * mistaken for a working transport in this tree before. They test the
 * arithmetic: which divider reaches a rate, which rates are refused, and
 * which bus clock the flash wait states have to cover. They say nothing about
 * whether the loop re-locks, whether the part survives the transition, or
 * whether the link keeps running across it. Those need the board.
 *
 * Numbers below are this board's: a 960 MHz loop from the 64 MHz internal
 * oscillator divided by eight and multiplied by 120, a bus prescaler of two,
 * and a park on that oscillator at 64 MHz. They are written out rather than
 * included from the device tree, so that a tree change which moves a rung
 * fails a case here instead of silently retuning the test to agree with it.
 */

#include "coreclock_plan.h"

#define LOOP_960   960000000u
#define LOOP_256   256000000u
#define PARK       64000000u
#define HPRE       2u
#define MHZ(n)     ((uint32_t)(n) * 1000000u)

#define CHECK(cond, name)                                                     \
	do {                                                                  \
		if (!(cond)) {                                                \
			x8h7_clk_plan_failed_case = (name);                   \
			return -1;                                            \
		}                                                             \
	} while (0)

/*
 * THE SEVEN RUNGS THE OVERLAY CLAIMS SHARE ONE OPERATING POINT, and the two
 * it says cannot. This table is the overlay's own claim restated as something
 * that fails if it stops being true: `m7/boards/coreclock.overlay` lists
 * these dividers in a comment, and a comment cannot be checked.
 */
static const struct {
	uint32_t mhz;
	uint32_t divp;
} rungs_960[] = {
	{ 480, 2 }, { 240, 4 }, { 120, 8 },
	{ 32, 30 }, { 24, 40 }, { 16, 60 }, { 8, 120 },
};

int x8h7_clk_plan_selftest(void)
{
	struct x8h7_clk_plan p;
	unsigned int i;
	int rc;

	x8h7_clk_plan_failed_case = NULL;

	/* ---- every rung the production loop reaches, and its divider ---- */

	for (i = 0u; i < (sizeof(rungs_960) / sizeof(rungs_960[0])); i++) {
		rc = x8h7_clk_plan(MHZ(480), MHZ(rungs_960[i].mhz), MHZ(480),
				   LOOP_960, PARK, HPRE, &p);
		CHECK(rc == X8H7_CLK_OK, "a rung of the production loop refused");
		CHECK(p.divp == rungs_960[i].divp, "wrong divider for a rung");
	}

	/* ---- the two the overlay says this loop cannot reach ---- */

	/*
	 * 64 MHz WOULD NEED A DIVIDER OF 15, WHICH IS ODD. The field accepts
	 * odd values and the output does not honor them, so a planner that
	 * let this through would program 15 and leave the part at a rate
	 * nothing in the tree predicts.
	 */
	rc = x8h7_clk_plan(MHZ(480), MHZ(64), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "64 MHz accepted from the 960 MHz loop");

	/* 4 MHz would need 240, past the 128 the output allows. */
	rc = x8h7_clk_plan(MHZ(480), MHZ(4), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "4 MHz accepted from the 960 MHz loop");

	/* And both ARE reachable from the other operating point, which is
	 * what makes the refusals above a property of the loop rather than of
	 * this function. */
	rc = x8h7_clk_plan(MHZ(64), MHZ(64), MHZ(64), LOOP_256, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 4u, "64 MHz refused from the 256 MHz loop");
	rc = x8h7_clk_plan(MHZ(64), MHZ(4), MHZ(64), LOOP_256, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 64u, "4 MHz refused from the 256 MHz loop");

	/* ---- a rate no divider lands on ---- */

	rc = x8h7_clk_plan(MHZ(480), MHZ(7), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a rate the loop does not divide to was accepted");

	rc = x8h7_clk_plan(MHZ(480), MHZ(481), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_ABOVE_BOOT, "a rate above the booted one was accepted");

	/* ---- the ceiling is the BOOTED rate, not the loop's own maximum ---- */

	/*
	 * An image built at 240 may go down and come back, and may NOT go to
	 * 480 - because 480 is above the rate its voltage scale was set for.
	 * This is the whole reason the design says to build at 480.
	 */
	rc = x8h7_clk_plan(MHZ(240), MHZ(480), MHZ(240), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_ABOVE_BOOT, "a 240 MHz image was allowed up to 480");
	rc = x8h7_clk_plan(MHZ(240), MHZ(120), MHZ(240), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 8u, "a 240 MHz image refused its own fall");

	/* ---- the wait-state ordering, which is the part that bites ---- */

	/*
	 * A FALL FROM THE TOP. The bus is already at its highest, so nothing
	 * is raised; the latency comes down after the part has arrived.
	 */
	rc = x8h7_clk_plan(MHZ(480), MHZ(240), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK, "480 to 240 refused");
	CHECK(p.peak_hclk == MHZ(240), "480 to 240 took the wrong peak");
	CHECK(p.target_hclk == MHZ(120), "480 to 240 got the wrong target bus clock");
	CHECK(p.raise_before == 0u, "480 to 240 raised the latency it did not need");
	CHECK(p.lower_after == 1u, "480 to 240 left the latency high");

	/*
	 * A RISE TO THE TOP. The latency must be at the target's band before
	 * anything moves, including before the park.
	 */
	rc = x8h7_clk_plan(MHZ(8), MHZ(480), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK, "8 to 480 refused");
	CHECK(p.peak_hclk == MHZ(240), "8 to 480 took the wrong peak");
	CHECK(p.raise_before == 1u, "8 to 480 did not raise the latency first");
	CHECK(p.lower_after == 0u, "8 to 480 lowered a latency it needs");

	/*
	 * ======================================================================
	 * THE CASE THE FIRST DRAFT OF THE DESIGN WOULD HAVE GOT WRONG.
	 * ======================================================================
	 *
	 * 8 MHz up to 16 MHz. Both ends are far below the park: the bus runs
	 * at 4 MHz now and 8 MHz at the target, but it passes through 32 MHz
	 * while the system clock sits on the oscillator. A rule written
	 * against the target alone would raise nothing - 8 is not above 4 by
	 * enough to matter and the target is the lowest of the three - and the
	 * core would fetch instructions at 32 MHz of bus carrying wait states
	 * chosen for 4.
	 */
	rc = x8h7_clk_plan(MHZ(8), MHZ(16), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK, "8 to 16 refused");
	CHECK(p.divp == 60u, "8 to 16 took the wrong divider");
	CHECK(p.peak_hclk == MHZ(32), "8 to 16 did not take the PARK as the peak");
	CHECK(p.target_hclk == MHZ(8), "8 to 16 got the wrong target bus clock");
	CHECK(p.raise_before == 1u, "8 to 16 did not raise for the park");
	CHECK(p.lower_after == 1u, "8 to 16 did not come back down after");

	/* The same shape one rung up, so the case above is not a coincidence
	 * of its particular numbers. */
	rc = x8h7_clk_plan(MHZ(16), MHZ(24), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 40u, "16 to 24 refused");
	CHECK(p.peak_hclk == MHZ(32), "16 to 24 did not take the park as the peak");
	CHECK(p.raise_before == 1u && p.lower_after == 1u,
	      "16 to 24 got the wait-state ordering wrong");

	/*
	 * THE ONE TRANSITION THAT TOUCHES NEITHER LATENCY: already at the top,
	 * asked for the top. The park is below the rate in force, so there is
	 * no peak above it and nothing to come down from.
	 */
	rc = x8h7_clk_plan(MHZ(480), MHZ(480), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK, "480 to 480 refused");
	CHECK(p.raise_before == 0u && p.lower_after == 0u,
	      "480 to 480 moved a latency with nowhere to move it");

	/* A fall to the bottom still only lowers, and lowers to the bottom. */
	rc = x8h7_clk_plan(MHZ(480), MHZ(8), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 120u, "480 to 8 refused");
	CHECK(p.peak_hclk == MHZ(240) && p.target_hclk == MHZ(4),
	      "480 to 8 got the wrong bus clocks");
	CHECK(p.raise_before == 0u && p.lower_after == 1u,
	      "480 to 8 got the wait-state ordering wrong");

	/* ---- arguments that would divide by zero or write through null ---- */

	rc = x8h7_clk_plan(MHZ(480), 0u, MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero target was accepted");
	rc = x8h7_clk_plan(MHZ(480), MHZ(240), MHZ(480), 0u, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero loop frequency was accepted");
	rc = x8h7_clk_plan(MHZ(480), MHZ(240), MHZ(480), LOOP_960, PARK, 0u, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero bus prescaler was accepted");
	rc = x8h7_clk_plan(MHZ(480), MHZ(240), MHZ(480), LOOP_960, PARK, HPRE, NULL);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a null plan was accepted");

	/*
	 * A REFUSAL LEAVES THE PLAN ALONE, which the caller relies on: it
	 * reports the old rate on a refusal without reading anything back.
	 */
	p.divp = 0xA5A5u;
	rc = x8h7_clk_plan(MHZ(480), MHZ(64), MHZ(480), LOOP_960, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE && p.divp == 0xA5A5u,
	      "a refused plan was written to anyway");

	return 0;
}
