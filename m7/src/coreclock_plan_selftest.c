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

/*
 * THE SCALE EACH RUNG GETS, written out per rung with a bus prescaler of
 * two. 240 sits in scale 2 on its 120 MHz bus. Everything from 160 down sits
 * in scale 3.
 */
static const struct {
	uint32_t mhz;
	uint32_t vos;
} scale_960[] = {
	{ 480, 0 }, { 240, 2 }, { 160, 3 }, { 120, 3 },
	{ 32, 3 }, { 24, 3 }, { 16, 3 }, { 8, 3 },
};

static int scale_cases(void)
{
	struct x8h7_clk_plan p;
	unsigned int i;
	int rc;

	for (i = 0u; i < (sizeof(scale_960) / sizeof(scale_960[0])); i++) {
		rc = x8h7_clk_plan_scale(MHZ(scale_960[i].mhz), HPRE, 0u, 0u, &p);
		CHECK(rc == X8H7_CLK_OK, "a rung was refused a scale");
		CHECK(p.vos_target == scale_960[i].vos, "wrong scale for a rung");
	}

	/*
	 * ---- each limit, at it and one hertz past it ----
	 *
	 * The table restated, so editing a limit in the header fails here.
	 * The bus limits are checked apart from the clock limits, because a
	 * prescaler of two keeps every bus clock inside its limit whenever the
	 * system clock is, and that would hide a wrong bus limit.
	 */
	CHECK(x8h7_clk_scale_for(MHZ(200), MHZ(100)) == 3, "200/100 not scale 3");
	CHECK(x8h7_clk_scale_for(MHZ(200) + 1u, MHZ(100)) == 2, "past 200 stayed in scale 3");
	CHECK(x8h7_clk_scale_for(MHZ(200), MHZ(100) + 1u) == 2, "a bus past 100 stayed in scale 3");
	CHECK(x8h7_clk_scale_for(MHZ(300), MHZ(150)) == 2, "300/150 not scale 2");
	CHECK(x8h7_clk_scale_for(MHZ(300) + 1u, MHZ(150)) == 1, "past 300 stayed in scale 2");
	CHECK(x8h7_clk_scale_for(MHZ(300), MHZ(150) + 1u) == 1, "a bus past 150 stayed in scale 2");
	CHECK(x8h7_clk_scale_for(MHZ(400), MHZ(200)) == 1, "400/200 not scale 1");
	CHECK(x8h7_clk_scale_for(MHZ(400) + 1u, MHZ(200)) == 0, "past 400 stayed in scale 1");
	CHECK(x8h7_clk_scale_for(MHZ(400), MHZ(200) + 1u) == 0, "a bus past 200 stayed in scale 1");
	CHECK(x8h7_clk_scale_for(MHZ(480), MHZ(240)) == 0, "480/240 not scale 0");
	CHECK(x8h7_clk_scale_for(MHZ(480) + 1u, MHZ(240)) == -1, "past 480 was given a scale");
	CHECK(x8h7_clk_scale_for(MHZ(480), MHZ(240) + 1u) == -1, "a bus past 240 was given a scale");

	/*
	 * THE OSCILLATOR PARK FITS THE LOWEST SCALE. The sequence moves through
	 * the park with the scale in force, which may be scale 3. `coreclock.c`
	 * asserts this against the tree as well; this case covers the number.
	 */
	CHECK(x8h7_clk_scale_for(PARK, PARK / HPRE) == 3, "the park needs more than scale 3");

	/* ---- which side of the clock change the scale moves on ---- */

	/* A fall from the top: the voltage comes down last. */
	rc = x8h7_clk_plan_scale(MHZ(32), HPRE, 0u, 0u, &p);
	CHECK(rc == X8H7_CLK_OK && p.vos_target == 3u, "480 to 32 not given scale 3");
	CHECK(p.vos_lower_last == 1u && p.vos_raise_first == 0u,
	      "480 to 32 moved the voltage on the wrong side");

	/* A rise to the top: the voltage goes up before anything else. */
	rc = x8h7_clk_plan_scale(MHZ(480), HPRE, 3u, 0u, &p);
	CHECK(rc == X8H7_CLK_OK && p.vos_target == 0u, "32 to 480 not given scale 0");
	CHECK(p.vos_raise_first == 1u && p.vos_lower_last == 0u,
	      "32 to 480 moved the voltage on the wrong side");

	/* A move inside one scale moves no voltage at all. */
	rc = x8h7_clk_plan_scale(MHZ(120), HPRE, 3u, 0u, &p);
	CHECK(rc == X8H7_CLK_OK && p.vos_raise_first == 0u && p.vos_lower_last == 0u,
	      "32 to 120 moved a voltage with nowhere to move it");

	/* Between the two middle scales, in both directions. */
	rc = x8h7_clk_plan_scale(MHZ(240), HPRE, 3u, 0u, &p);
	CHECK(rc == X8H7_CLK_OK && p.vos_target == 2u && p.vos_raise_first == 1u,
	      "120 to 240 did not raise to scale 2 first");
	rc = x8h7_clk_plan_scale(MHZ(120), HPRE, 2u, 0u, &p);
	CHECK(rc == X8H7_CLK_OK && p.vos_target == 3u && p.vos_lower_last == 1u,
	      "240 to 120 did not lower to scale 3 last");

	/* ---- the booted scale is the ceiling on voltage ---- */

	/*
	 * An image that booted at scale 1 must not enter overdrive, even for a
	 * rate that needs it: whether overdrive is legal depends on the supply
	 * configuration, and boot is what knew that.
	 */
	rc = x8h7_clk_plan_scale(MHZ(480), HPRE, 1u, 1u, &p);
	CHECK(rc == X8H7_CLK_ABOVE_BOOT, "a scale 1 boot was allowed into overdrive");
	rc = x8h7_clk_plan_scale(MHZ(240), HPRE, 1u, 1u, &p);
	CHECK(rc == X8H7_CLK_OK && p.vos_target == 2u, "a scale 1 boot refused scale 2");

	/* ---- readings and arguments it cannot use ---- */

	rc = x8h7_clk_plan_scale(MHZ(240), HPRE, X8H7_VOS_UNKNOWN, 0u, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "an unknown scale reading was planned from");
	rc = x8h7_clk_plan_scale(MHZ(240), HPRE, 0u, X8H7_VOS_UNKNOWN, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "an unknown boot scale was planned from");
	rc = x8h7_clk_plan_scale(MHZ(481), HPRE, 0u, 0u, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a rate past every scale was planned");
	rc = x8h7_clk_plan_scale(0u, HPRE, 0u, 0u, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero target was given a scale");
	rc = x8h7_clk_plan_scale(MHZ(240), 0u, 0u, 0u, &p);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero bus prescaler was given a scale");
	rc = x8h7_clk_plan_scale(MHZ(240), HPRE, 0u, 0u, NULL);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a null plan was given a scale");

	/* A refusal leaves the plan alone, as the divider's refusals do. */
	p.vos_target = 0xA5u;
	rc = x8h7_clk_plan_scale(MHZ(480), HPRE, 1u, 1u, &p);
	CHECK(rc == X8H7_CLK_ABOVE_BOOT && p.vos_target == 0xA5u,
	      "a refused scale plan was written to anyway");

	return 0;
}

#define REF_8      8000000u
#define BOOT_MULN  120u

/*
 * THE LOOP CHOICE. The production rungs keep the booted loop, the two slow
 * rungs land where the images built for them did, and the order depends on
 * the target alone. Rows here are also rows of `freq_table.md`, which
 * `tools/freqtable.py` generates from the same rule, so a change to either
 * that the other does not share fails one of the two.
 */
static int loop_cases(void)
{
	struct x8h7_clk_plan p;
	uint32_t n;
	unsigned int i;
	int rc;

	/* Every production rung stays on multiplier 120. */
	for (i = 0u; i < (sizeof(rungs_960) / sizeof(rungs_960[0])); i++) {
		n = 0u;
		rc = x8h7_clk_plan_loop(MHZ(rungs_960[i].mhz), REF_8, BOOT_MULN, &n);
		CHECK(rc == X8H7_CLK_OK && n == BOOT_MULN,
		      "a production rung left the booted loop");
	}

	/* The two slow rungs take the build-time slow loop, and the divider
	 * from it is the one the overlay builds them with. */
	rc = x8h7_clk_plan_loop(MHZ(64), REF_8, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_OK && n == 32u, "64 MHz did not take multiplier 32");
	rc = x8h7_clk_plan(MHZ(480), MHZ(64), MHZ(480), REF_8 * n, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 4u, "64 MHz did not get divider 4");

	rc = x8h7_clk_plan_loop(MHZ(4), REF_8, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_OK && n == 32u, "4 MHz did not take multiplier 32");
	rc = x8h7_clk_plan(MHZ(480), MHZ(4), MHZ(480), REF_8 * n, PARK, HPRE, &p);
	CHECK(rc == X8H7_CLK_OK && p.divp == 64u, "4 MHz did not get divider 64");

	/* Neither loop reaches 7 MHz; the search takes the highest that does,
	 * 896 MHz over 128. */
	rc = x8h7_clk_plan_loop(MHZ(7), REF_8, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_OK && n == 112u, "7 MHz did not take multiplier 112");
	CHECK(x8h7_clk_divp_for(REF_8 * n, MHZ(7)) == 128u, "7 MHz divider not 128");

	/* 1 MHz needs a divider of at least 192 from the lowest loop. */
	n = 0xA5u;
	rc = x8h7_clk_plan_loop(MHZ(1), REF_8, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_UNREACHABLE && n == 0xA5u,
	      "1 MHz was given a loop, or a refusal wrote one");

	/* A rate no loop divides to evenly. */
	rc = x8h7_clk_plan_loop(MHZ(100) + 1u, REF_8, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "an odd-hertz rate was given a loop");

	/* Every loop chosen is inside the band. */
	for (i = 2u; i <= 480u; i++) {
		if (x8h7_clk_plan_loop(MHZ(i), REF_8, BOOT_MULN, &n) == X8H7_CLK_OK) {
			CHECK(REF_8 * n >= X8H7_LOOP_MIN_HZ &&
			      REF_8 * n <= X8H7_LOOP_MAX_HZ,
			      "a loop outside the band was chosen");
			CHECK(x8h7_clk_divp_for(REF_8 * n, MHZ(i)) != 0u,
			      "a loop was chosen that does not divide to the rate");
		}
	}

	/* An unknown reference reaches nothing, and arguments it cannot use. */
	rc = x8h7_clk_plan_loop(MHZ(240), 0u, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero reference was planned from");
	rc = x8h7_clk_plan_loop(0u, REF_8, BOOT_MULN, &n);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a zero target was given a loop");
	rc = x8h7_clk_plan_loop(MHZ(240), REF_8, BOOT_MULN, NULL);
	CHECK(rc == X8H7_CLK_UNREACHABLE, "a null output was written");

	return 0;
}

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
	 * 480 - because 480 is above the highest rate that image has been
	 * seen to run. This is why the design says to build at 480.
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

	if (scale_cases() != 0) {
		return -1;
	}
	return loop_cases();
}
