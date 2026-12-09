/*
 * Changing the core clock at runtime, by the first loop's output divider.
 *
 * SPDX-License-Identifier: MIT
 *
 * THE DESIGN IS docs/coreclock-runtime.md AND IT IS NOT REPEATED HERE. What
 * this file carries is the part a reader of the code needs and a reader of
 * the design does not: the bounds on every wait, what happens when one of
 * them is exceeded, and which register is left in which state by each way out.
 *
 * Abbreviations, expanded once here and then used short, per acronyms.md:
 * the reset and clock control block (RCC), the phase-locked loop (PLL) whose
 * output divider (DIVP) sets the system clock (SYSCLK), the bus clock (HCLK)
 * that SYSCLK is divided down to, the high-speed internal oscillator (HSI)
 * the system clock parks on while the loop is reconfigured, and the voltage
 * scale (VOS) the core regulator is set to.
 *
 * ===========================================================================
 * WHAT MAKES THIS SAFE TO FLASH ONTO A PART THAT NEEDS THE DEBUG PORT TO
 * RECOVER
 * ===========================================================================
 *
 * Three properties, each of which is checkable by reading this file:
 *
 *   NO UNBOUNDED WAIT. Every poll of a ready flag has an iteration budget and
 *   a defined outcome when it runs out. A `while (!ready) {}` here would be
 *   reached with interrupts masked and the loop disabled, so the part would
 *   stop answering the link, stop answering its own timers, and leave no
 *   counter behind saying which of the three waits it was sitting in.
 *
 *   A FAILED RE-LOCK LANDS SOMEWHERE THE PART CAN RUN. If the loop does not
 *   come back, the system clock is already parked on the oscillator and stays
 *   there: 64 MHz SYSCLK, 32 MHz HCLK, every thread still scheduled, the verb
 *   that commanded the change still able to reply. The kernel's own rate is
 *   updated to the park rate on that path, so the reply's microseconds are
 *   true even though the requested rate was never reached.
 *
 *   EVERY REFUSAL HAPPENS BEFORE THE FIRST WRITE. The divider arithmetic, the
 *   ceiling check and the wait-state change are all done while the part is
 *   still running at the old rate from the old loop, so a refused command
 *   leaves every register as it was and the caller may report the old rate
 *   without reading anything back.
 *
 * ===========================================================================
 * THE ONE THING THIS CANNOT DO, STATED PLAINLY
 * ===========================================================================
 *
 * IT CANNOT STOP THE CONTROLLER CLOCKING AN EXCHANGE THROUGH THE CHANGE. Back
 * pressure is asserted across the whole sequence, which is the mechanism the
 * design names - but the controller's driver does not read that line today
 * (see `x8h7_flow_holdoff`, whose `flow_waits` counter at the other end has
 * stayed at zero because the pin has never been found asserted). So an
 * exchange in flight when the bus clock drops by a factor of eight is
 * expected to fail, and a core-clock change is not a length change, so the
 * settling window does not open for it and those failures count.
 *
 * THAT IS REPORTED RATHER THAN HIDDEN. The exchange and error counters the
 * `wire` and `stats` verbs already publish are what the cost shows up in; a
 * caller comparing them either side of a change is reading the real number.
 * Suppressing them here would make the first interesting measurement - what a
 * runtime rung costs the link - unobtainable from the instrument that has to
 * take it.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/irq.h>
#include <zephyr/drivers/timer/system_timer.h>
#include <zephyr/linker/devicetree_regions.h>

#include <soc.h>
#include <stm32_ll_bus.h>
#include <stm32_ll_pwr.h>
#include <stm32_ll_rcc.h>
#include <stm32_ll_system.h>
#include <stm32_ll_utils.h>
#include <stm32_hsem.h>

#include "coreclock.h"
#include "coreclock_plan.h"
#include "periph.h"   /* p_pwm_clock_changed(): the outputs follow the clock */

/*
 * THE BUS PRESCALER IS A DEVICE-TREE CONSTANT AND IS READ FROM THERE RATHER
 * THAN FROM THE REGISTER. The design's requirement is that it does not move
 * at runtime, and nothing here moves it; taking it from the tree makes that
 * a property of the build instead of something re-derived on each call, and
 * means a change to the board's tree cannot leave this file computing the
 * wait states against a prescaler the hardware no longer uses.
 */
#define HPRE_DIV   DT_PROP(DT_NODELABEL(rcc), hpre)

/*
 * THE CORE PRESCALER MUST BE ONE, AND THE ARITHMETIC BELOW ASSUMES IT.
 * Everything here treats the kernel's cycle rate as SYSCLK. That is only true
 * while the core prescaler is one, and the whole file's division would be off
 * by its value otherwise - silently, because every frequency would still be a
 * plausible number.
 *
 * Zephyr's own clock driver refuses anything else at build time for a
 * different reason (it does not distinguish SYSCLK from HCLK), so this cannot
 * currently be violated. Asserted here anyway, because this file's
 * correctness should not depend on a check in a file it does not include.
 */
BUILD_ASSERT(DT_PROP(DT_NODELABEL(rcc), d1cpre) == 1,
	     "coreclock.c treats the kernel cycle rate as SYSCLK, which needs d1cpre = 1");

/*
 * WHAT THE SYSTEM CLOCK PARKS ON, FROM THE TREE FOR THE SAME REASON AS THE
 * PRESCALER. 64 MHz with the divider at one on this board, so the park's HCLK
 * is 32 MHz.
 *
 * THE PARK IS A RISE ON EVERY RUNG BELOW IT, which is the case in this whole
 * sequence that is easiest to miss: going from 8 MHz up to 480, the park at
 * 64 is itself an increase over the rate the part is leaving, and the wait
 * states have to cover it before the park rather than after. The `peak`
 * computed below is what covers it.
 */
#define PARK_SYSCLK_HZ  (DT_PROP(DT_NODELABEL(clk_hsi), clock_frequency) / \
			 DT_PROP(DT_NODELABEL(clk_hsi), hsi_div))

/*
 * THE PARK NEEDS NO VOLTAGE-SCALE CHECK, AND THIS IS THE NUMBER THAT SAYS SO.
 * The lowest scale this part offers permits an HCLK of 45 MHz at zero wait
 * states and 90 MHz at one, read out of the vendor's own latency selection in
 * `stm32h7xx_ll_utils.c`. The park's HCLK is 32 MHz, so it sits below the
 * zero-wait-state band of even the lowest scale - which is why a park can be
 * taken from any rung without knowing which scale the image booted into.
 */
BUILD_ASSERT(PARK_SYSCLK_HZ / HPRE_DIV <= 45000000,
	     "the oscillator park's bus clock must sit inside the lowest voltage scale's "
	     "zero-wait-state band, or the park itself needs a scale change");

/*
 * AND THE PARK FITS THE LOWEST SCALE'S CLOCK LIMITS, which now matters.
 * The sequence can start from scale 3 and pass through the park before any
 * voltage moves, so the park has to be legal there.
 */
BUILD_ASSERT(PARK_SYSCLK_HZ <= X8H7_VOS3_SYSCLK_MAX_HZ &&
	     PARK_SYSCLK_HZ / HPRE_DIV <= X8H7_VOS3_HCLK_MAX_HZ,
	     "the oscillator park must fit voltage scale 3, the lowest this sets");

/*
 * THE SCALE SEQUENCE IS WRITTEN FOR ONE FAMILY OF PARTS, and these two stop
 * it building for any other. The limits in `coreclock_plan.h` are this
 * family's. The register sequence assumes overdrive is a separate bit,
 * `SYSCFG_PWRCR.ODEN`, on top of the scale 1 field value, which is how
 * these lines are built and not how the later H7 lines are.
 */
BUILD_ASSERT(IS_ENABLED(CONFIG_SOC_STM32H747XX_M7),
	     "coreclock.c's voltage limits are the STM32H742/3/5/7 and H750/3/5/7 table");
#if !defined(SYSCFG_PWRCR_ODEN)
#error "coreclock.c's scale sequence needs overdrive as SYSCFG_PWRCR.ODEN"
#endif

/*
 * HOW LONG A READY FLAG MAY BE POLLED.
 *
 * The three waits are the loop stopping, the loop re-locking and the system
 * clock source switching. The slowest by far is the re-lock, specified in
 * hundreds of microseconds; the other two are register-domain and effectively
 * immediate.
 *
 * This budget is counted in iterations rather than microseconds because the
 * timers cannot be trusted mid-sequence - the kernel's idea of its own rate
 * is wrong for the duration, which is the whole reason the scaler update
 * exists. At the park rate of 64 MHz an iteration is a handful of cycles, so
 * a million of them is on the order of a tenth of a second: far beyond any
 * re-lock, and still a number rather than forever.
 */
#define READY_POLL_BUDGET  1000000u

/*
 * How long back pressure is held across the change.
 *
 * Long enough to cover the whole sequence including a failed re-lock, and
 * short enough that a change which somehow leaves this function without
 * reaching its release does not hold the link up for longer than a person
 * waits before looking. It is released explicitly on every path out; this
 * value is the backstop, and `x8h7_flow_hold` runs it off a timer so the
 * release does not depend on this thread running again.
 */
#define HOLD_MS  10u

/*
 * Declared here rather than taken from a header because that is this tree's
 * convention for the transport's interface - `main.c` declares the same
 * functions the same way. The hold is taken inside this file rather than
 * around the call in the verb so that a second caller cannot forget it.
 */
int x8h7_flow_hold(uint32_t ms);

static uint32_t boot_hz;
static uint32_t loop_hz;       /* the loop in force; moves with the multiplier */
static uint32_t ref_hz;        /* the loop's reference; 0 if it booted fractional */
static uint32_t boot_muln;
static uint32_t boot_vos;
static uint8_t captured;

/*
 * ONE CHANGE AT A TIME, AND THIS IS WHY THERE IS A LOCK AT ALL.
 *
 * There are now two callers: the verb thread, and the system work queue when
 * a trial's deadline expires. Both write the trace, both move the counters and
 * both drive the same registers. The hardware semaphore inside the sequence
 * serializes the registers against the OTHER PROCESSOR; it does nothing about
 * two threads on this one.
 *
 * `K_FOREVER` IS SAFE HERE AND THAT IS A PROPERTY OF THE SEQUENCE RATHER THAN
 * AN ASSUMPTION. Nothing inside the locked region sleeps, waits on another
 * thread or takes a second lock: every poll has an iteration budget, the back
 * pressure hold starts a timer rather than waiting on one, and the longest
 * path is the loop re-lock at a few thousand cycles. So the holder always
 * returns and a waiter is delayed by microseconds, not blocked.
 *
 * These two are file-scope without `static` because the defining macros place
 * them in iterable sections the kernel walks, and prefixing storage class onto
 * that expansion is not something to rely on. The names carry the file's
 * prefix instead, which is what keeps them out of anyone else's way.
 */
K_MUTEX_DEFINE(x8h7_clk_lock);

static void x8h7_clk_trial_expired(struct k_work *work);
K_WORK_DELAYABLE_DEFINE(x8h7_clk_trial_work, x8h7_clk_trial_expired);

/*
 * IN A SECTION THE STARTUP CODE DOES NOT CLEAR, so a fault or a restart
 * leaves the record behind. The reasoning is on `X8H7_CLK_TRACE_MAGIC` in the
 * header; the short form is that `.bss` reads the same after a restart as it
 * does before the first attempt, so the counters alone cannot say which
 * happened. **The accumulating counters live here too, for the same reason** -
 * `changes` is worth having across the restart that a bad change causes.
 *
 * IN THE NON-CACHEABLE REGION, because the bus-side memory is otherwise
 * cached and written back only on eviction. A warm reset discards whatever
 * lines are still dirty, so a record kept in cached memory survives a
 * restart only in the lines that happened to be evicted first. Read over the
 * debug port on 2026-12-07, at 0x24044f84 on image 6c5df77d: the startup
 * zeroing had reached RAM in three of the four cache lines `counters` spans
 * and not in the fourth - seven of its eight counters held values no write
 * in this image explains, the eighth correct only because it was written
 * again later. The magic word's line had reached RAM, so every later boot
 * believed the block and never zeroed it again; the identical values were
 * read on the previous image a day earlier. One line of the trace showed the
 * same pattern: the fields the last clock change wrote were right and the
 * rest were not. A dirty line discarded at a warm reset fits all of it; an
 * invalidate over these lines would too, and was not ruled out. `sram_clk` in
 * the board device tree is the last 4K of the same bus-side memory, behind a
 * memory protection unit (MPU) region marked non-cacheable, in a section the
 * startup code never zeroes - so either way every store here lands in memory
 * that survives a warm reset. The board file says why it is a region of its
 * own and not Zephyr's `__nocache` section.
 *
 * NOT IN DATA TIGHTLY COUPLED MEMORY (DTCM), which is uncached too and was
 * tried first: Zephyr's `soc_reset_hook` for this part writes zero over all
 * of DTCM on every reset, to initialize its error-correcting code. Measured
 * on image ea556aa7 on 2026-12-07: `changes` read 1 after a clock change and
 * 0 after the warm reset that followed.
 */
#define CLK_RECORD_SECTION \
	Z_GENERIC_SECTION(LINKER_DT_NODE_REGION_NAME(DT_NODELABEL(sram_clk)))

static struct x8h7_clk_trace trace CLK_RECORD_SECTION;
static struct x8h7_clk_report counters CLK_RECORD_SECTION;

/*
 * Write the step before the action it names. A plain assignment is enough:
 * the block is read over the debug port by a different processor, never by
 * another thread here, and the sequence holds the semaphore and masks
 * interrupts for the part that matters.
 */
static void step(uint32_t s)
{
	trace.step = s;
}

/*
 * ===========================================================================
 * THE VOLTAGE SCALE: READ IT, AND MOVE IT ONE DOCUMENTED STEP AT A TIME
 * ===========================================================================
 *
 * Scale numbers here are the reference manual's: 0 is overdrive and the
 * highest voltage, 3 the lowest. On this line scale 0 is not a value of the
 * scale field. It is the scale 1 field value with `SYSCFG_PWRCR.ODEN` set,
 * and the vendor's header defines SCALE0 and SCALE1 as the same number. So a
 * reading of the field alone cannot tell them apart. That is why the
 * reading takes both registers, and why no `switch` below names SCALE0: it
 * would be a duplicate case label.
 */
static uint32_t vos_read(void)
{
	uint32_t field = LL_PWR_GetRegulVoltageScaling();

	if (field == LL_PWR_REGU_VOLTAGE_SCALE1) {
		return ((SYSCFG->PWRCR & SYSCFG_PWRCR_ODEN) != 0u) ? 0u : 1u;
	}
	if (field == LL_PWR_REGU_VOLTAGE_SCALE2) {
		return 2u;
	}
	if (field == LL_PWR_REGU_VOLTAGE_SCALE3) {
		return 3u;
	}
	/*
	 * The fourth field value is reserved on this line. Reported as such
	 * rather than mapped to a neighbor, so the planner refuses to plan from
	 * it instead of moving the voltage from a scale nobody is in.
	 */
	return X8H7_VOS_UNKNOWN;
}

/* The scale field value for a scale number; scale 0's is scale 1's. */
static uint32_t vos_field(uint32_t scale)
{
	if (scale == 3u) {
		return LL_PWR_REGU_VOLTAGE_SCALE3;
	}
	if (scale == 2u) {
		return LL_PWR_REGU_VOLTAGE_SCALE2;
	}
	return LL_PWR_REGU_VOLTAGE_SCALE1;
}

/*
 * `VOSRDY`, bounded like every other ready flag in this file.
 *
 * Each write is read back before this is polled, as the vendor's own scale
 * macro does. The read-back is what makes the write complete before the
 * flag is sampled, so the poll cannot see the ready flag left over from the
 * scale being left.
 */
static int poll_vos_ready(void)
{
	uint32_t budget = READY_POLL_BUDGET;

	while (budget-- != 0u) {
		if (LL_PWR_IsActiveFlag_VOS() != 0u) {
			return 1;
		}
	}
	return 0;
}

/*
 * Move the voltage from `from` to `to`. Returns 1 when every step reported
 * ready and 0 at the first that did not, leaving the registers as that step
 * wrote them.
 *
 * THE ORDER IS THE REFERENCE MANUAL'S, and both directions pass through
 * scale 1 when overdrive is involved:
 *
 *   up into scale 0    set the field to scale 1 and wait, then set `ODEN`
 *                      and wait. Overdrive is entered from scale 1 only.
 *   down out of 0      clear `ODEN` and wait, then write the field for the
 *                      target and wait.
 *
 * Between scales 1, 2 and 3 it is one field write and one wait.
 *
 * Interrupts are masked and the clock semaphore held by the caller. The
 * semaphore covers the clock enable for the system configuration block,
 * which is a clock register; the scale registers are not.
 */
static int vos_move(uint32_t from, uint32_t to)
{
	volatile uint32_t readback;

	/* Zephyr's driver enables this block's clock "so the ODEN write takes
	 * effect". Repeated here so the write does not depend on boot. */
	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_SYSCFG);

	if (to < from) {
		if (LL_PWR_GetRegulVoltageScaling() != vos_field(to)) {
			LL_PWR_SetRegulVoltageScaling(vos_field(to));
			readback = PWR->D3CR;
			if (!poll_vos_ready()) {
				return 0;
			}
		}
		if (to == 0u) {
			SYSCFG->PWRCR |= SYSCFG_PWRCR_ODEN;
			readback = SYSCFG->PWRCR;
			if (!poll_vos_ready()) {
				return 0;
			}
		}
	} else if (to > from) {
		if ((SYSCFG->PWRCR & SYSCFG_PWRCR_ODEN) != 0u) {
			SYSCFG->PWRCR &= ~SYSCFG_PWRCR_ODEN;
			readback = SYSCFG->PWRCR;
			if (!poll_vos_ready()) {
				return 0;
			}
		}
		if (LL_PWR_GetRegulVoltageScaling() != vos_field(to)) {
			LL_PWR_SetRegulVoltageScaling(vos_field(to));
			readback = PWR->D3CR;
			if (!poll_vos_ready()) {
				return 0;
			}
		}
	}

	(void)readback;
	return 1;
}

/*
 * THE LOOP FREQUENCY IS DERIVED, NOT ASSUMED, which is what lets one image
 * serve a build at any rung. It is the rate in force times the divider in
 * force, both read at the moment nothing has yet been changed - so whatever
 * `m7/boards/coreclock.overlay` was given at build time, this picks it up
 * without being told.
 */
void x8h7_coreclock_init(void)
{
	uint32_t p;

	if (captured) {
		return;
	}

	p = LL_RCC_PLL1_GetP();
	if (p == 0u) {
		/* Cannot happen from a build that booted off the loop, and
		 * dividing by it would make every later frequency wrong
		 * rather than refused. */
		return;
	}

	boot_hz = (uint32_t)sys_clock_hw_cycles_per_sec();
	loop_hz = boot_hz * p;

	/*
	 * THE REFERENCE, DERIVED THE SAME WAY: the loop over the multiplier in
	 * force. It is what lets a multiplier change say what loop it produces.
	 * A fractional loop is not reference times multiplier, so if one booted
	 * the reference is left unknown and the multiplier is never touched -
	 * every change then divides the booted loop, as before the multiplier
	 * joined the sequence.
	 */
	boot_muln = LL_RCC_PLL1_GetN();
	ref_hz = 0u;
	if (boot_muln != 0u && (loop_hz % boot_muln) == 0u &&
	    !(LL_RCC_PLL1FRACN_IsEnabled() != 0u && LL_RCC_PLL1_GetFRACN() != 0u)) {
		ref_hz = loop_hz / boot_muln;
	}

	/*
	 * =================================================================
	 * RELEASE THE RCC SEMAPHORE, BECAUSE A FAULT CAN LEAVE IT TAKEN AND
	 * THE HARDWARE DOES NOT CLEAR IT ON A RESTART.
	 * =================================================================
	 *
	 * MEASURED 2026-12-06. The first commanded change faulted between
	 * taking the semaphore and releasing it, and `HSEM_R3` then read
	 * `0x80000300` - locked, owner field 3, which is this core. The
	 * semaphore sits in a domain a processor reset does not reach, so it
	 * stays taken across a restart, and the next attempt to take it waits
	 * on a holder that no longer exists. Every later boot inherits that.
	 *
	 * Releasing it here is safe and is not papering over the fault:
	 *
	 * - By the time this runs - the first statement of `main()` - the
	 *   clock subsystem's own initialization has long finished and
	 *   released it. Nothing of ours holds it legitimately at this point,
	 *   so there is no owner to rob.
	 * - A release names the owner field. The hardware ignores one from a
	 *   core that does not hold the semaphore, so this is a no-op on a
	 *   clean boot rather than a hole punched in the locking.
	 *
	 * It cures the inherited lock. It does NOT stop the fault, and a run
	 * where this mattered is identifiable: `trace.faults` is non-zero with
	 * a `trace.step` naming where it died.
	 */
	z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);

	/*
	 * THE BOOTED SCALE, READ WITH THE SYSTEM CONFIGURATION CLOCK ON.
	 * `ODEN` lives in that block, and Zephyr's driver turns its clock on
	 * at boot "so the ODEN write takes effect". This reading decides
	 * between scale 0 and scale 1, so it is not left depending on boot
	 * having done that. Taken under the semaphore because the enable is a
	 * clock register the other core shares.
	 *
	 * This scale is the highest voltage the sequence will ever set; see
	 * `x8h7_clk_plan_scale`.
	 */
	z_stm32_hsem_lock(CFG_HW_RCC_SEMID, HSEM_LOCK_DEFAULT_RETRY);
	LL_APB4_GRP1_EnableClock(LL_APB4_GRP1_PERIPH_SYSCFG);
	z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
	boot_vos = vos_read();

	/*
	 * The no-init block holds whatever was in that memory at power-on, so
	 * it is only believed once the magic word says it was written by this
	 * image. Initializing it clears the counters exactly once per cold
	 * boot, and leaves them alone across the restarts that matter.
	 */
	if (trace.magic != X8H7_CLK_TRACE_MAGIC) {
		(void)memset(&trace, 0, sizeof(trace));
		(void)memset(&counters, 0, sizeof(counters));
		trace.magic = X8H7_CLK_TRACE_MAGIC;
		trace.step = X8H7_CLK_STEP_IDLE;
	} else if (trace.step != X8H7_CLK_STEP_DONE &&
		   trace.step != X8H7_CLK_STEP_IDLE) {
		/*
		 * THE LAST ATTEMPT NEVER FINISHED, and this is the only place
		 * that can notice: the code that would have counted it did not
		 * run. Counted at startup rather than at the point of failure,
		 * because a fault does not come back to increment anything.
		 */
		trace.faults++;

		/*
		 * COPIED ASIDE, THEN CLEARED, AND BOTH HALVES MATTER. Leaving
		 * the step in place would make every later restart find an
		 * unfinished attempt and count the same fault again, so the
		 * total would climb on its own and read as a fault that
		 * recurs. Clearing it without copying would throw away the
		 * number this block exists to carry. `fault_step` is what a
		 * reader wants after a restart; `step` describes the run that
		 * is happening now.
		 */
		trace.fault_step = trace.step;
		trace.step = X8H7_CLK_STEP_IDLE;
	}

	/*
	 * THE CYCLE COUNTER IS TURNED ON HERE IF THE TRANSPORT HAS NOT DONE IT
	 * YET, and it is never zeroed. `arm_exchange` reads it as a
	 * free-running base to time the arming against, so a write of zero
	 * from this file would make the next arming's figure the time since
	 * this call instead of the time the arming took.
	 */
	if ((DWT->CTRL & DWT_CTRL_CYCCNTENA_Msk) == 0u) {
		CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
		DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	}

	/*
	 * NO TRIAL IS PENDING AT STARTUP, AND THIS HAS TO BE SAID BECAUSE THE
	 * COUNTERS ARE NOT CLEARED AT STARTUP. `trial_armed` describes a work
	 * item scheduled on a kernel that no longer exists: a restart cancels
	 * every timer, so a flag surviving in `__noinit` would claim a deadline
	 * that can never fire. A `keep` would then report success at canceling
	 * nothing, which is a lie about the one thing that verb is asked.
	 *
	 * The accumulating counters beside it are deliberately left alone -
	 * surviving the restart is why they live here.
	 */
	counters.trial_armed = 0u;

	captured = 1u;
}

/*
 * THE LOOP'S READY FLAG, WAITED ON IN BOTH DIRECTIONS AND BOUNDED IN BOTH.
 *
 * `want` is 1 for locked and 0 for stopped, which is the whole reason this
 * takes an argument: the sequence stops the loop and restarts it, and a wait
 * that could only be written one way round would leave one of the two as a
 * bare register write whose effect nothing checked. The stop is the one more
 * easily assumed and is the one that mattered - a write taken while the loop
 * was still running is exactly the no-op this file was built on the wrong side
 * of.
 *
 * Both waits are bounded by the same budget as the source switch. Neither has
 * ever been seen to run out; the budget exists so that if one does, the part
 * takes a defined path out instead of sitting in a loop with interrupts masked
 * and no counter to say which wait it is in.
 */
static int poll_pll1_ready(uint32_t want)
{
	uint32_t budget = READY_POLL_BUDGET;

	while (budget-- != 0u) {
		if (LL_RCC_PLL1_IsReady() == want) {
			return 1;
		}
	}
	return 0;
}

static int poll_source(uint32_t want)
{
	uint32_t budget = READY_POLL_BUDGET;

	while (budget-- != 0u) {
		if (LL_RCC_GetSysClkSource() == want) {
			return 1;
		}
	}
	return 0;
}

/*
 * THE SEQUENCE ITSELF, AND EVERY CALLER REACHES IT HOLDING `x8h7_clk_lock`.
 * Split out from the exported entry point so the lock is taken in exactly one
 * place per path and never twice on one: `x8h7_coreclock_set`,
 * `x8h7_coreclock_set_for` and the trial's own expiry all wrap this.
 */
static int coreclock_apply(uint32_t target_hz)
{
	struct x8h7_clk_plan plan;
	uint32_t now_hz;
	uint32_t now_vos;
	uint32_t hclk_park;
	uint32_t achieved_p;
	uint32_t achieved_n;
	uint32_t achieved_loop;
	uint32_t muln;
	uint32_t plan_loop;
	uint32_t achieved_hz;
	uint32_t achieved_hclk;
	uint32_t t0;
	unsigned int key;
	int stopped;
	int relocked;
	int rc;

	x8h7_coreclock_init();
	if (!captured) {
		counters.unreachable++;
		return X8H7_CLK_UNREACHABLE;
	}

	now_hz = (uint32_t)sys_clock_hw_cycles_per_sec();
	hclk_park = PARK_SYSCLK_HZ / HPRE_DIV;

	/*
	 * ---- every refusal, before the first write ----
	 *
	 * THE ARITHMETIC IS IN `coreclock_plan.c` AND IS TESTED THERE. It is
	 * not inlined here because it was unreachable from any test while it
	 * sat between the semaphore and the interrupt mask below, and the one
	 * case most likely to be wrong - the park being the highest bus clock
	 * the sequence passes through - cannot be provoked from a verb without
	 * first descending to a slow rung on hardware.
	 */
	/*
	 * THE LOOP FIRST, THEN THE DIVIDER FROM IT. When no multiplier reaches
	 * the target, the loop in force is planned against anyway so that the
	 * refusal is the one `x8h7_clk_plan` gives - above the booted rate
	 * before unreachable, as it always has been.
	 */
	muln = LL_RCC_PLL1_GetN();
	plan_loop = loop_hz;
	if (x8h7_clk_plan_loop(target_hz, ref_hz, boot_muln, &muln) == X8H7_CLK_OK) {
		plan_loop = ref_hz * muln;
	}

	rc = x8h7_clk_plan(now_hz, target_hz, boot_hz, plan_loop,
			   PARK_SYSCLK_HZ, HPRE_DIV, &plan);
	if (rc == X8H7_CLK_ABOVE_BOOT) {
		counters.above_boot++;
		return rc;
	}
	if (rc != X8H7_CLK_OK) {
		counters.unreachable++;
		return rc;
	}

	/*
	 * THE SCALE IS PLANNED FROM THE REGISTERS, not from the last scale this
	 * file set. A move that never reported ready leaves the part somewhere
	 * other than where the plan aimed, and the next plan starts from that.
	 */
	now_vos = vos_read();
	rc = x8h7_clk_plan_scale(target_hz, HPRE_DIV, now_vos, boot_vos, &plan);
	if (rc == X8H7_CLK_ABOVE_BOOT) {
		counters.above_boot++;
		return rc;
	}
	if (rc != X8H7_CLK_OK) {
		counters.unreachable++;
		return rc;
	}

	/* Already there, still running off the loop, and at the scale this
	 * rate gets. Nothing to do, and saying so costs the link nothing. A
	 * part at the right rate and the wrong scale takes the whole sequence:
	 * the re-lock is a few thousand cycles, and one path is easier to
	 * trust than two. */
	if (target_hz == now_hz &&
	    LL_RCC_GetSysClkSource() == LL_RCC_SYS_CLKSOURCE_STATUS_PLL1 &&
	    plan.vos_raise_first == 0u && plan.vos_lower_last == 0u) {
		return X8H7_CLK_OK;
	}

	/* ---- the sequence ---- */

	/*
	 * RECORDED BEFORE THE FIRST ACTION, so a fault anywhere below leaves
	 * behind what was attempted as well as how far it got. `attempts`
	 * counts here rather than on success, because an attempt that faults
	 * is the one worth having counted.
	 */
	trace.attempts++;
	trace.target_hz = target_hz;
	trace.from_hz = now_hz;
	trace.divp = plan.divp;
	trace.muln = muln;
	trace.vos_from = now_vos;
	trace.vos_to = plan.vos_target;
	step(X8H7_CLK_STEP_PLANNED);

	step(X8H7_CLK_STEP_FLOW_HELD);
	(void)x8h7_flow_hold(HOLD_MS);

	/*
	 * THE OTHER CORE SHARES THESE REGISTERS. `CFG_HW_RCC_SEMID` is the
	 * real semaphore only while dual-core support is configured; this
	 * build has it, checked in the generated configuration rather than
	 * assumed, so this is a lock and not an empty inline.
	 */
	step(X8H7_CLK_STEP_SEM);
	z_stm32_hsem_lock(CFG_HW_RCC_SEMID, HSEM_LOCK_DEFAULT_RETRY);

	/*
	 * INTERRUPTS OFF FOR THE WHOLE SEQUENCE, INCLUDING THE SCALER UPDATE.
	 * Between the system clock arriving at the new rate and the kernel
	 * being told about it, every timeout, sleep and microsecond conversion
	 * in the image is wrong by the ratio of the two rates. An interrupt
	 * taken in that window runs handler code against that wrong rate. The
	 * window is a few instructions wide and this keeps it empty.
	 */
	step(X8H7_CLK_STEP_IRQ);
	key = irq_lock();

	step(X8H7_CLK_STEP_CYCCNT);
	t0 = DWT->CYCCNT;

	/*
	 * ======================================================================
	 * VOLTAGE UP FIRST, BEFORE ANY CLOCK OR WAIT STATE MOVES.
	 * ======================================================================
	 *
	 * Every clock the sequence passes through - the rate in force, the park
	 * and the target - must be legal at the scale in force at that moment.
	 * Raising first makes all three legal for the whole sequence.
	 *
	 * The wait states in force stay valid across the rise. The flash needs
	 * fewer of them, not more, at a higher voltage for the same bus clock:
	 * in the tables of `stm32h7xx_ll_utils.c` for this part, every scale's
	 * band edges sit at or above the next lower scale's.
	 *
	 * The vendor's latency routine reads the scale register, so the latency
	 * raised below is chosen for the scale this has just set. That is the
	 * other reason the voltage goes first.
	 */
	step(X8H7_CLK_STEP_VOS_UP);
	if (plan.vos_raise_first) {
		if (!vos_move(now_vos, plan.vos_target)) {
			/* Nothing but the scale has been touched, and a higher
			 * voltage than the clock needs is safe, so this unwinds
			 * the same way the refusals below do. */
			counters.last_cyc = DWT->CYCCNT - t0;
			counters.vos_stuck++;
			irq_unlock(key);
			z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
			(void)x8h7_flow_hold(0u);
			step(X8H7_CLK_STEP_DONE);   /* unwound cleanly */
			return X8H7_CLK_VOLTAGE;
		}
		counters.vos_changes++;
	}

	/* Wait states BEFORE a rise, and the park counts as one. */
	step(X8H7_CLK_STEP_LATENCY_UP);
	if (plan.raise_before) {
		if (LL_SetFlashLatency(plan.peak_hclk) != SUCCESS) {
			/* Nothing has been written: the vendor computes the
			 * band and the status before touching the register.
			 * So this leaves the part exactly as it was. */
			irq_unlock(key);
			z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
			(void)x8h7_flow_hold(0u);
			counters.waitstates++;
			/* A refusal that unwound everything it took is a
			 * finished attempt, not a fault - `counters.waitstates`
			 * is what records it. Without this the next restart
			 * would count it as one. */
			step(X8H7_CLK_STEP_DONE);
			return X8H7_CLK_WAITSTATES;
		}
	}

	/* Park the system clock, so the loop can be stopped under it. */
	step(X8H7_CLK_STEP_HSI);
	if (LL_RCC_HSI_IsReady() != 1u) {
		LL_RCC_HSI_Enable();
		while (LL_RCC_HSI_IsReady() != 1u) {
			/* The oscillator this part boots from and never turns
			 * off; if it does not come ready there is no rate to
			 * fall back to, so there is nothing to time out into.
			 * Left unbounded deliberately and alone in that. */
		}
	}
	step(X8H7_CLK_STEP_PARK);
	LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_HSI);
	if (!poll_source(LL_RCC_SYS_CLKSOURCE_STATUS_HSI)) {
		/* The switch did not take, so the loop is still driving the
		 * core at the old rate and stopping it now would stop the
		 * core. Leave everything alone. */
		irq_unlock(key);
		z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
		(void)x8h7_flow_hold(0u);
		counters.parked++;
		step(X8H7_CLK_STEP_DONE);   /* unwound cleanly; see above */
		return X8H7_CLK_PARKED;
	}

	/*
	 * ======================================================================
	 * STOP THE LOOP, WRITE THE DIVIDER, START IT AGAIN AND WAIT FOR THE
	 * LOCK. THIS IS WHAT THE PART REQUIRES, MEASURED TWICE BEFORE IT WAS
	 * BELIEVED.
	 * ======================================================================
	 *
	 * `DIVP` is an output divider sitting AFTER the loop, so on the face of
	 * it writing it changes a ratio applied to an output that is still being
	 * generated, and the loop never needs to lose lock. That reasoning is
	 * correct about what the loop does and WRONG about what the register
	 * accepts, and the two are different claims:
	 *
	 *   MEASURED 2026-12-06, FIRST ATTEMPT: with PLL1 enabled and locked and
	 *   the outputs live, `SetP`, `SetQ` and `SetR` all executed and
	 *   `PLL1DIVR` still read its booted P=Q=R=2. No error, no status bit.
	 *
	 *   MEASURED 2026-12-06, SECOND ATTEMPT: with `DIVP1EN`, `DIVQ1EN` and
	 *   `DIVR1EN` cleared across the same three writes - the loop still
	 *   running, only its outputs gated - the register again held P=Q=R=2.
	 *   So the field is gated by `PLL1ON`, not by the output enables.
	 *
	 * The vendor's header says "this API shall be called only when PLL1 is
	 * disabled" beside the setter, and it is right. It was discounted here
	 * because the identical sentence sits beside `SetM` and `SetN`, which
	 * feed the loop and plainly do require it, so it read as one sentence
	 * copied across five setters.
	 *
	 * ======================================================================
	 * STOPPING THE LOOP IS A PROPERTY OF THIS REGISTER, NOT A RULE ABOUT THE
	 * DESIGN, AND IT OPENS A DOOR RATHER THAN CLOSING ONE.
	 * ======================================================================
	 *
	 * Every rung this image reaches shares one loop operating point - 8 MHz
	 * reference, multiplier 120, 960 MHz out - so the only thing that
	 * differs between 480 MHz and 8 MHz is the output divider, and the
	 * re-lock below buys those rungs nothing in itself.
	 *
	 * **WHAT IT DOES BUY IS THE RUNGS THAT NEED A DIFFERENT OPERATING
	 * POINT.** 64 MHz and 4 MHz come from multiplier 32, because 64 would
	 * need an odd output divider of 15 from this loop and 4 would need 240,
	 * past the 128 the output allows. Reaching either means writing the
	 * multiplier, which sits in the same register as the dividers and is
	 * gated the same way, so it is written here in the same stopped window.
	 * `x8h7_clk_plan_loop` chooses it; the reference and the band are
	 * unchanged by it, so the input range and wide-range selection that
	 * Zephyr set at boot stay correct and are not written.
	 *
	 * WHAT THE SOURCE PARK ABOVE IS FOR: the core is taken off this output
	 * before the loop stops, so it is never clocked by a loop being stopped
	 * or a divider being rewritten underneath it. The park is confirmed by
	 * status rather than assumed, which is what makes stopping the loop here
	 * safe at all.
	 */
	step(X8H7_CLK_STEP_PLL_OFF);
	LL_RCC_PLL1_Disable();
	stopped = poll_pll1_ready(0u);
	/*
	 * CAPTURED WHICHEVER WAY THE POLL WENT, AND BEFORE ANYTHING ELSE RUNS.
	 * This is the reading the previous mechanism could not take: afterwards
	 * the loop is running again, so `RCC_CR` says what the sequence left
	 * rather than whether the stop ever happened. On the refusal path below
	 * it is the evidence that the stop is what failed.
	 */
	trace.cr_after_off = RCC->CR;
	if (!stopped) {
		/*
		 * THE LOOP WOULD NOT STOP, SO THE DIVIDER IS NOT WRITTEN. With
		 * the loop running the write is the one already measured to be
		 * dropped, and taking it anyway would put a known no-op where
		 * the read-back reports a change.
		 *
		 * `Enable` here is a no-op against a loop that never stopped,
		 * and is written anyway so that this path cannot leave
		 * `PLL1ON` clear if the stop took effect late.
		 */
		LL_RCC_PLL1_Enable();
		(void)poll_pll1_ready(1u);
		LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL1);
		(void)poll_source(LL_RCC_SYS_CLKSOURCE_STATUS_PLL1);

		counters.last_cyc = DWT->CYCCNT - t0;
		counters.loop_stuck++;

		irq_unlock(key);
		z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
		(void)x8h7_flow_hold(0u);
		step(X8H7_CLK_STEP_DONE);   /* unwound cleanly; see above */
		return X8H7_CLK_LOOP_STUCK;
	}

	step(X8H7_CLK_STEP_DIVP);
	/* Written every time, including when it is the multiplier in force:
	 * one path, and the read-back below checks it either way. */
	LL_RCC_PLL1_SetN(muln);
	LL_RCC_PLL1_SetP(plan.divp);
	/*
	 * Q AND R MOVE WITH P, AND THEY FEED NOTHING. The board's own tree
	 * states the invariant that they sit at the system clock's divisor and
	 * the overlay keeps them there across all nine rungs; leaving them at
	 * the booted value would make that sentence false for every runtime
	 * rung. Nothing on this board selects either output - checked in the
	 * resolved tree, where the only mention of `STM32_SRC_PLL1_Q` is inside
	 * a comment - so this costs two writes and keeps the tree's description
	 * of the part accurate.
	 */
	LL_RCC_PLL1_SetQ(plan.divp);
	LL_RCC_PLL1_SetR(plan.divp);

	/*
	 * READ WHILE THE LOOP IS STILL STOPPED, which is the only moment the
	 * question "did the write land with the loop off?" has an answer that
	 * nothing afterwards can muddy. `LL_RCC_PLL1_GetP` below is what the
	 * sequence acts on; this is the raw register, for whoever reads the
	 * trace after a surprise.
	 */
	trace.divr_after_write = RCC->PLL1DIVR;

	step(X8H7_CLK_STEP_PLL_ON);
	LL_RCC_PLL1_Enable();

	step(X8H7_CLK_STEP_RELOCK);
	relocked = poll_pll1_ready(1u);
	trace.cr_after_on = RCC->CR;
	if (!relocked) {
		/*
		 * THE LOOP DID NOT COME BACK, AND THE CORE IS ALREADY SOMEWHERE
		 * IT CAN RUN. The system clock has been on the oscillator since
		 * the park, so this path changes no clock source at all - it
		 * tells the kernel the rate the part is actually running and
		 * drops the wait states to match, which is the one thing that
		 * would otherwise be wrong about staying here.
		 *
		 * Returning `PARKED` rather than a new code because this is
		 * exactly what that code has always meant: the loop did not
		 * re-lock, and the part is on the oscillator.
		 */
		z_sys_clock_hw_cycles_per_sec_update(PARK_SYSCLK_HZ);
		SystemCoreClock = PARK_SYSCLK_HZ;
		(void)LL_SetFlashLatency(hclk_park);

		counters.last_cyc = DWT->CYCCNT - t0;
		counters.parked++;

		irq_unlock(key);
		z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
		(void)x8h7_flow_hold(0u);
		step(X8H7_CLK_STEP_DONE);   /* unwound cleanly; see above */
		return X8H7_CLK_PARKED;
	}

	/*
	 * ======================================================================
	 * READ THE DIVIDER BACK, AND REFUSE IF IT DID NOT TAKE.
	 * ======================================================================
	 *
	 * Nothing below may be derived from `plan.divp`, because a dropped write
	 * leaves the part at the old ratio while the plan still describes the
	 * new one. Lowering the wait states against the plan is what turned a
	 * silently ignored write into a hard fault on 2026-12-06: `FLASH_ACR`
	 * held one wait state while the bus ran at 240 MHz, and the next
	 * instruction fetched from flash was not an instruction.
	 *
	 * The part is on the oscillator at this point, so the refusal has to put
	 * it back on the loop - which has re-locked at the OLD ratio, the one
	 * the wait states are already correct for, because a refused write is
	 * one that left the register alone. Nothing else has been touched, so
	 * there is nothing else to undo.
	 */
	step(X8H7_CLK_STEP_VERIFY);
	achieved_p = LL_RCC_PLL1_GetP();
	achieved_n = LL_RCC_PLL1_GetN();
	achieved_loop = (ref_hz != 0u) ? (ref_hz * achieved_n) : loop_hz;
	if (achieved_p != plan.divp || achieved_n != muln) {
		/*
		 * ======================================================================
		 * HALF A WRITE CAN BE FASTER THAN EITHER END, SO IT STAYS PARKED.
		 * ======================================================================
		 *
		 * With only the divider in play, a refused write left the old
		 * ratio, which the wait states in force were chosen for, and the
		 * core went back to the loop. With the multiplier in play too, one
		 * field taking and the other not gives a rate nobody planned:
		 * 64 MHz from (32, 4) towards 8 MHz at (120, 120) leaves (120, 4)
		 * if only the multiplier lands, which is 240 MHz against wait
		 * states raised for a 32 MHz bus.
		 *
		 * So the core goes back to the loop only when the loop is at
		 * exactly the rate it left, which is the case the wait states
		 * cover. Anything else stays on the oscillator, where the part
		 * is known to run, and tells the kernel so.
		 */
		loop_hz = achieved_loop;
		if (achieved_loop / achieved_p == now_hz) {
			LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL1);
			(void)poll_source(LL_RCC_SYS_CLKSOURCE_STATUS_PLL1);
		} else {
			z_sys_clock_hw_cycles_per_sec_update(PARK_SYSCLK_HZ);
			SystemCoreClock = PARK_SYSCLK_HZ;
			(void)LL_SetFlashLatency(hclk_park);
		}

		counters.last_cyc = DWT->CYCCNT - t0;
		counters.divp_refused++;

		irq_unlock(key);
		z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
		(void)x8h7_flow_hold(0u);
		step(X8H7_CLK_STEP_DONE);
		return X8H7_CLK_DIVP_REFUSED;
	}

	/*
	 * FROM HERE THE RATE IS DERIVED FROM THE REGISTER, not from the request.
	 * They agree on this path - the read-back above is what established
	 * that - and deriving it anyway keeps the rule in one place: every
	 * figure handed to the flash controller or to the kernel comes from what
	 * the hardware holds.
	 */
	loop_hz = achieved_loop;
	achieved_hz = achieved_loop / achieved_p;
	achieved_hclk = achieved_hz / HPRE_DIV;

	step(X8H7_CLK_STEP_RESTORE);
	LL_RCC_SetSysClkSource(LL_RCC_SYS_CLKSOURCE_PLL1);
	if (!poll_source(LL_RCC_SYS_CLKSOURCE_STATUS_PLL1)) {
		/* The loop is locked at the new divider but the core is still
		 * on the oscillator. Same landing as above, and the same
		 * reason for telling the kernel about it. */
		z_sys_clock_hw_cycles_per_sec_update(PARK_SYSCLK_HZ);
		SystemCoreClock = PARK_SYSCLK_HZ;
		(void)LL_SetFlashLatency(hclk_park);

		counters.last_cyc = DWT->CYCCNT - t0;
		counters.parked++;

		irq_unlock(key);
		z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
		(void)x8h7_flow_hold(0u);
		step(X8H7_CLK_STEP_DONE);   /* unwound cleanly; see above */
		return X8H7_CLK_PARKED;
	}

	/* Wait states AFTER a fall, which is the other half of the rule and
	 * the half that was missing from the first draft of the design. */
	step(X8H7_CLK_STEP_LATENCY_DOWN);
	if (achieved_hclk < plan.peak_hclk) {
		if (LL_SetFlashLatency(achieved_hclk) != SUCCESS) {
			/*
			 * The part is at the target rate carrying more wait
			 * states than it needs, which is slow and correct.
			 * Counted rather than returned as the outcome, because
			 * the rate the caller asked for was reached.
			 */
			counters.waitstates++;
		}
	}

	/*
	 * ======================================================================
	 * VOLTAGE DOWN LAST, ONCE THE CLOCK IS ALREADY AT THE TARGET.
	 * ======================================================================
	 *
	 * At a lower voltage the flash needs MORE wait states for the same bus
	 * clock, so the latency has to cover the new scale before the scale
	 * moves. The vendor's routine cannot say what the new scale needs until
	 * the new scale is in force, because it reads the register.
	 *
	 * So the latency goes to its maximum, seven, which is enough at every
	 * scale and every bus clock this part runs. Extra wait states only cost
	 * speed. It is read back before the voltage moves, because a latency
	 * that did not take is the one condition under which lowering the
	 * voltage is unsafe. Then the scale moves, and the vendor's routine sets
	 * the real latency against the scale register.
	 *
	 * IF THE SCALE DOES NOT REPORT READY, the routine reads the scale field
	 * as the failed step left it. Every value it can hold then is the scale
	 * being left or one below it, and in this vendor revision's tables a
	 * lower scale's latency band edges sit at or below the higher scale's,
	 * so the latency chosen covers whichever way the regulator settles.
	 * Scale 0 reads as scale 1 there, and that routine uses one table for
	 * both. The rate was reached, so this is counted, not returned.
	 */
	step(X8H7_CLK_STEP_VOS_DOWN);
	if (plan.vos_lower_last) {
		LL_FLASH_SetLatency(LL_FLASH_LATENCY_7);
		if (LL_FLASH_GetLatency() != LL_FLASH_LATENCY_7) {
			/* The latency in force is still the one chosen for the
			 * scale in force, so staying at the higher voltage is
			 * correct. Counted where every latency refusal is. */
			counters.waitstates++;
		} else {
			if (vos_move(now_vos, plan.vos_target)) {
				counters.vos_changes++;
			} else {
				counters.vos_stuck++;
			}
			if (LL_SetFlashLatency(achieved_hclk) != SUCCESS) {
				/* Left at seven: slow and correct. */
				counters.waitstates++;
			}
		}
	}

	/*
	 * NOW THE KERNEL'S OWN RATE. Everything derived from it follows:
	 * `k_cyc_to_us_floor64` and so every microsecond field in the `wire`
	 * and `dwt` replies, every `K_MSEC` timeout, `k_sleep`, the timers and
	 * the scheduler. The timer driver does the hard part - it rescales the
	 * synthesized counter and the announce baseline from old cycles to new
	 * so the tick accounting stays continuous across the change.
	 */
	step(X8H7_CLK_STEP_SCALER);
	/*
	 * THE RATE READ OUT OF THE REGISTER, not the one that was asked for.
	 * The Zephyr documentation says to call this "after applying the clock
	 * change", which this does - and the point of passing the derived rate
	 * is that the kernel's notion of its own clock can then only be wrong
	 * if the register is, rather than whenever a write is ignored.
	 */
	z_sys_clock_hw_cycles_per_sec_update(achieved_hz);
	SystemCoreClock = achieved_hz;

	counters.last_cyc = DWT->CYCCNT - t0;
	counters.changes++;

	step(X8H7_CLK_STEP_UNWIND);
	irq_unlock(key);
	z_stm32_hsem_unlock(CFG_HW_RCC_SEMID);
	(void)x8h7_flow_hold(0u);

	step(X8H7_CLK_STEP_DONE);
	return X8H7_CLK_OK;
}

int x8h7_coreclock_set(uint32_t target_hz)
{
	int rc;

	k_mutex_lock(&x8h7_clk_lock, K_FOREVER);
	rc = coreclock_apply(target_hz);
	p_pwm_clock_changed();
	k_mutex_unlock(&x8h7_clk_lock);
	return rc;
}

int x8h7_coreclock_set_for(uint32_t target_hz, uint32_t hold_s)
{
	int rc;

	k_mutex_lock(&x8h7_clk_lock, K_FOREVER);

	/*
	 * ANY PREVIOUS DEADLINE IS CANCELED FIRST, because it was a promise
	 * about a rung this call is leaving. Left armed, it would fire later
	 * and move the part off a rate this caller asked for - a clock change
	 * arriving from nowhere, with the counter for it attributed to a trial
	 * that had already ended.
	 */
	(void)k_work_cancel_delayable(&x8h7_clk_trial_work);
	counters.trial_armed = 0u;

	rc = coreclock_apply(target_hz);
	p_pwm_clock_changed();

	/*
	 * ARMED ONLY ON SUCCESS. A refusal left the part where it was, so
	 * there is nothing to come back from, and arming a return would move
	 * a rate nobody changed.
	 *
	 * SCHEDULED AFTER THE CHANGE, so the delay is counted by a kernel that
	 * has already been told the new rate. Scheduled before, it would be
	 * converted to ticks against the old one and a descent to 32 MHz from
	 * 480 would hold fifteen times longer than it was asked to.
	 */
	if (rc == X8H7_CLK_OK && hold_s != 0u) {
		counters.trials++;
		counters.trial_armed = 1u;
		(void)k_work_schedule(&x8h7_clk_trial_work, K_SECONDS(hold_s));
	}

	k_mutex_unlock(&x8h7_clk_lock);
	return rc;
}

int x8h7_coreclock_keep(void)
{
	int had;

	k_mutex_lock(&x8h7_clk_lock, K_FOREVER);
	had = (counters.trial_armed != 0u) ? 1 : 0;
	if (had != 0) {
		(void)k_work_cancel_delayable(&x8h7_clk_trial_work);
		counters.trial_armed = 0u;
		counters.kept++;
	}
	k_mutex_unlock(&x8h7_clk_lock);
	return had;
}

/*
 * THE DEADLINE FIRED, SO GO BACK TO THE RATE THE IMAGE BOOTED AT.
 *
 * `trial_armed` IS CHECKED HERE RATHER THAN TRUSTED FROM THE CANCEL, and that
 * is the one subtle part. `k_work_cancel_delayable` cannot stop a handler that
 * has already started, and a handler that has started is sitting on the mutex
 * - so a `keep` arriving in that window returns 1 and cancels nothing. The
 * flag is what actually decides, and `keep` clears it under the same lock this
 * holds, so whichever of the two gets the lock first wins and the other does
 * nothing. Without this test the part would return from a rung a caller had
 * just been told it had kept.
 */
static void x8h7_clk_trial_expired(struct k_work *work)
{
	ARG_UNUSED(work);

	k_mutex_lock(&x8h7_clk_lock, K_FOREVER);
	if (counters.trial_armed != 0u) {
		counters.trial_armed = 0u;
		counters.auto_reverts++;
		(void)coreclock_apply(boot_hz);
		p_pwm_clock_changed();
	}
	k_mutex_unlock(&x8h7_clk_lock);
}

void x8h7_coreclock_trace(struct x8h7_clk_trace *t)
{
	if (t == NULL) {
		return;
	}

	x8h7_coreclock_init();

	*t = trace;

	/*
	 * A caller is told the block means nothing by a zeroed magic, rather
	 * than having to carry the magic word to compare against. Everything
	 * else is handed over as it stands: a reader deciding what a step
	 * means is the point of the step existing.
	 */
	if (trace.magic != X8H7_CLK_TRACE_MAGIC) {
		(void)memset(t, 0, sizeof(*t));
	}
}

void x8h7_coreclock_report(struct x8h7_clk_report *r)
{
	uint32_t now;

	if (r == NULL) {
		return;
	}

	x8h7_coreclock_init();

	now = (uint32_t)sys_clock_hw_cycles_per_sec();

	*r = counters;
	r->now_hz = now;
	r->boot_hz = boot_hz;
	r->muln = LL_RCC_PLL1_GetN();
	r->ref_hz = ref_hz;
	r->loop_hz = (ref_hz != 0u) ? (ref_hz * r->muln) : loop_hz;
	r->hclk_hz = now / HPRE_DIV;
	r->divp = LL_RCC_PLL1_GetP();
	r->vos = vos_read();
	r->vos_boot = boot_vos;
	r->d3cr = PWR->D3CR;
	r->pwrcr = SYSCFG->PWRCR;
}
