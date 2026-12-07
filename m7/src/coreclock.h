/*
 * Changing the core clock at runtime, by the first loop's output divider.
 *
 * SPDX-License-Identifier: MIT
 *
 * The design this implements is docs/coreclock-runtime.md, which carries the
 * reasoning: why the output divider rather than the core prescaler, why the
 * wait states move before a rise and after a fall, why the oscillator park
 * counts as a rise of its own, and why the voltage scale moves before a rise
 * and after a fall. Read that file before changing anything here.
 */
#ifndef X8H7_CORECLOCK_H_
#define X8H7_CORECLOCK_H_

#include <stdint.h>

/*
 * WHY THE OUTCOMES ARE SEPARATE CODES RATHER THAN A BOOLEAN. Four of these
 * six leave the part running at a rate the caller did not ask for, so a
 * caller that cannot tell which one happened reports the rate it requested
 * and the measurement carries a frequency the silicon never ran at.
 */
#define X8H7_CLK_OK           0   /* running at the requested rate */
#define X8H7_CLK_UNREACHABLE  1   /* no even divider from the booted loop */
#define X8H7_CLK_ABOVE_BOOT   2   /* above the rate the voltage was set for */
#define X8H7_CLK_WAITSTATES   3   /* the vendor refused the wait states */
#define X8H7_CLK_PARKED       4   /* the loop did not re-lock; on the oscillator */
/*
 * THE DIVIDER DID NOT TAKE THE VALUE IT WAS WRITTEN. MEASURED 2026-12-06:
 * with PLL1 enabled and locked, all three writes to `PLL1DIVR` were dropped
 * by the hardware and the register still read its booted P, Q and R
 * afterwards. Nothing reported an error - the writes simply had no effect.
 *
 * WHAT THAT COST, AND WHY THERE IS A CODE FOR IT. The sequence took the write
 * on trust, lowered the flash wait states for the rate it believed it had
 * reached, and the part was still running at twice that. `FLASH_ACR` read one
 * wait state against a 240 MHz bus, so the next instruction fetch returned
 * something that was not the instruction, and the core ended in a hard fault
 * with the link dead and the debug port the only way in.
 *
 * So the divider is read back, and every figure downstream - the wait states
 * and the rate handed to the kernel - comes from what the register holds
 * rather than from what was asked for.
 *
 * THE READ-BACK STAYS WHATEVER THE MECHANISM IS. Gating the three loop
 * outputs off around the write was measured on 2026-12-06 and did not make
 * the register writable either: `PLL1DIVR` still held P=Q=R=2 with
 * `RCC_PLLCFGR` showing the enables back on. The loop is stopped outright
 * now, which is what the vendor documents - and this code is what reports it
 * if that turns out not to be enough either.
 */
#define X8H7_CLK_DIVP_REFUSED 5
/*
 * THE LOOP WOULD NOT STOP. `PLL1ON` was cleared and `PLL1RDY` was still set
 * when the iteration budget ran out, so the divider was never written: with
 * the loop running the write is the one that was already measured to be
 * dropped, and taking it anyway would put a known no-op where a change is
 * reported.
 *
 * The part is left on the oscillator's rate through the same unwind as every
 * other refusal, with the loop re-enabled and the system clock back on it, so
 * this leaves the old rate in force rather than a stopped loop.
 */
#define X8H7_CLK_LOOP_STUCK   6
/*
 * THE REGULATOR DID NOT REPORT READY AFTER A VOLTAGE RISE, so the clock was
 * not raised. The rise comes before anything else moves, so the part is
 * still at the old rate with the old wait states. Both stay valid while the
 * voltage climbs, because a higher scale permits more and needs fewer wait
 * states for the same bus clock. The scale register is left as written.
 *
 * A FALL THAT DOES NOT REPORT READY IS NOT THIS CODE. It happens after the
 * clock has already reached the target, so the caller got the rate it asked
 * for and the outcome is X8H7_CLK_OK; `vos_stuck` counts it.
 */
#define X8H7_CLK_VOLTAGE      7

/*
 * The count of changes applied and every way one was turned away, reported
 * together for the reason the re-division counters next door state: an
 * applied count on its own cannot say whether the mechanism was never asked
 * or never managed.
 */
struct x8h7_clk_report {
	uint32_t now_hz;        /* the kernel's own rate, which follows a change */
	uint32_t boot_hz;       /* the rate the image booted at, and the ceiling */
	uint32_t loop_hz;       /* the loop output, from the multiplier in force */
	uint32_t hclk_hz;       /* the bus clock the wait states were chosen for */
	uint32_t divp;          /* the output divider in force */
	uint32_t changes;       /* changes applied */
	uint32_t unreachable;   /* refused: no loop and even divider reach it */
	uint32_t above_boot;    /* refused: above the booted rate */
	uint32_t waitstates;    /* refused: the vendor would not set the latency */
	uint32_t parked;        /* the loop failed to re-lock and we stayed parked */
	uint32_t divp_refused;  /* the divider did not take; X8H7_CLK_DIVP_REFUSED */
	uint32_t loop_stuck;    /* the loop would not stop; X8H7_CLK_LOOP_STUCK */
	uint32_t last_cyc;      /* core cycles the last change spent, see below */
	/*
	 * THE TRIAL COUNTERS. `trials` counts changes that armed a return,
	 * `auto_reverts` counts returns that fired because nothing kept them,
	 * and `kept` counts trials a caller held onto. A trial that was kept
	 * and a trial that timed out leave the part at different rates, and
	 * without all three a reader cannot tell which happened from the rate
	 * alone - the rate after an automatic return is the booted rate, which
	 * is also the rate a trial that was never commanded would show.
	 */
	uint32_t trials;
	uint32_t auto_reverts;
	uint32_t kept;
	uint32_t trial_armed;   /* 1 while a return is pending */
	/*
	 * THE VOLTAGE SCALE. `vos` and `vos_boot` are scale numbers, 0 to 3,
	 * where 0 is overdrive and 3 is the lowest voltage, and 4 is a register
	 * reading that names no scale. They are decoded from the two registers
	 * beside them. The raw words are carried as well because the decoding
	 * is exactly the part that has been wrong on this line before: scale 0
	 * and scale 1 share one field value, and only `ODEN` tells them apart.
	 */
	uint32_t vos;           /* the scale in force, read when reported */
	uint32_t vos_boot;      /* the scale the image booted at */
	uint32_t vos_changes;   /* scale moves that reported ready */
	uint32_t vos_stuck;     /* scale moves whose ready flag never came */
	uint32_t d3cr;          /* PWR_D3CR as read when reported */
	uint32_t pwrcr;         /* SYSCFG_PWRCR as read when reported */
	/*
	 * THE MULTIPLIER IN FORCE, read when reported, and the reference it
	 * multiplies. `ref_hz` is zero when the loop booted fractional; then
	 * the multiplier is never changed and only the booted loop is used.
	 */
	uint32_t muln;
	uint32_t ref_hz;
};

/*
 * Ask for a core clock. Returns one of the codes above.
 *
 * REFUSALS HAPPEN BEFORE ANY REGISTER IS WRITTEN. Every check that can be
 * made from arithmetic is made first, so a refused command leaves the part
 * exactly as it was and the caller can report the old rate without reading
 * anything back.
 *
 * IT HOLDS THE LINK WITH BACK PRESSURE across the change and releases it
 * afterwards. See the comment on the implementation for what that does and
 * does not buy, because the controller's driver does not read the line today.
 */
int x8h7_coreclock_set(uint32_t target_hz);

/*
 * ===========================================================================
 * THE SAME CHANGE, BUT IT UNDOES ITSELF UNLESS SOMEBODY SAYS OTHERWISE
 * ===========================================================================
 *
 * WHAT THIS IS FOR, STATED AS THE FAILURE IT COVERS. A rung is reached by
 * commanding it over the link, and the link runs on the clock being changed.
 * A rung where the link stops answering therefore cannot be left: the command
 * that would bring the part back is carried by the thing that just died. The
 * project has one such rung already - 32 MHz, which `docs/PLAN.md` records as
 * answering nothing while its wire stays healthy - and every experiment there
 * would otherwise cost a debug-port reset to get out of.
 *
 * So the change is applied with a deadline. If `x8h7_coreclock_keep` is not
 * called within `hold_s` seconds, the part returns to the rate it booted at
 * on its own, with no command and nothing of the caller's running.
 *
 * `hold_s` of zero arms no return and is exactly `x8h7_coreclock_set`.
 *
 * THIS IS THE PATTERN THE FIRMWARE UPDATE PATH ALREADY USES, deliberately:
 * stage, try, and confirm only once the thing is known to work, with the
 * untouched state as the automatic outcome. The difference is the timescale
 * and that the state lives in a timer rather than on disk - which is the
 * right trade here, because a clock change does not survive a restart anyway.
 *
 * THE RETURN RUNS ON THE SYSTEM WORK QUEUE, not from a timer callback, so it
 * is a thread and may take the semaphore and assert back pressure like any
 * other caller. It is scheduled AFTER the change has been applied, so the
 * timeout is counted against the rate that is actually in force.
 */
int x8h7_coreclock_set_for(uint32_t target_hz, uint32_t hold_s);

/*
 * Keep the rate a trial reached, canceling its return.
 *
 * Returns 1 if a return was pending and is now canceled, 0 if there was
 * nothing to keep - which is not an error and is what a caller sees if the
 * deadline beat it to the part.
 */
int x8h7_coreclock_keep(void);

/* Fill in the counters and the live rates. */
void x8h7_coreclock_report(struct x8h7_clk_report *r);

/*
 * Capture the booted rate and the loop frequency.
 *
 * MUST BE CALLED BEFORE THE FIRST CHANGE, and from the booted rate, because
 * the loop frequency is derived from the rate in force times the divider in
 * force. Called from main() rather than from a device initialization hook so
 * that the one ordering requirement in this file is visible at its call site.
 */
void x8h7_coreclock_init(void);

/*
 * ===========================================================================
 * THE BREADCRUMB, AND WHY IT IS NOT IN `.bss`
 * ===========================================================================
 *
 * ON 2026-12-06 THE FIRST COMMANDED CHANGE PUT THE CORE IN A HARD FAULT and
 * the sequence had no way to say where. Read over the debug port afterwards:
 * every counter zero, the clock tree at its booted values, and the core
 * sitting in the fault handler. Three separate accounts fit those readings -
 * a refusal before any register was touched, a fault partway through, and a
 * restart that re-zeroed the evidence - and nothing on the part could tell
 * them apart. Hours went into narrowing it by inference from register
 * contents, and the answer was still a list of candidates.
 *
 * The counters could not help, because `.bss` is cleared at startup: after a
 * restart they read exactly as they do before the first attempt. **A
 * diagnostic that is erased by the event it diagnoses reports on the wrong
 * run.** This project has recorded that shape before - `tools/m7peek.py`
 * exists because the counters were reachable only through the link, which is
 * the thing that breaks.
 *
 * So the trace lives in a section the startup code does not clear, and
 * carries `magic` to say whether its contents mean anything. Memory that has
 * never been written holds whatever was last in it at power-on, and every
 * 32-bit value there is a syntactically valid step number - so without the
 * magic word a reader is handed a step it has no way to doubt, and sends the
 * next flash after whichever statement that number names.
 *
 * `step` is written BEFORE each action, so after a fault it names the action
 * that was in progress rather than the last one that finished.
 */
/*
 * THE MAGIC WORD MOVES WHENEVER THE STEP NUMBERS DO, and that is the whole
 * reason it is a word rather than a flag. The block is NOT cleared at
 * startup, so a trace written by one image is still in memory when the next
 * one boots. Keeping the magic across a renumbering would leave the new image
 * reading an old `step` against a new table - a valid number meaning a
 * different statement, which is the shape of error this block exists to stop.
 * Changing it makes the stale block fail the check and be cleared.
 *
 * "CLK1" -> "CLK2" on 2026-12-06, when the divider read-back added a step in
 * the middle of the sequence.
 *
 * "CLK2" -> "CLK3" on 2026-12-06, when stopping the loop replaced gating its
 * outputs and put three new steps in the middle. A `step` of 11 meant "about
 * to move the core back" under CLK2 and means "about to restart the loop"
 * under CLK3, so a stale block read against this table would name a statement
 * four places away from where the part actually stopped.
 *
 * "CLK3" -> "CLK4" when the voltage scale moved into the sequence, with one
 * step before the wait states rise and one after they fall. The report
 * counters live in the same uncleared memory and grew six fields, so the
 * new magic word is also what clears a block laid out for the old struct.
 *
 * "CLK4" -> "CLK5" when the multiplier joined the sequence: the trace and
 * the report each grew a field, so a block written by the CLK4 layout is
 * cleared rather than read at the wrong offsets. The step numbers did not
 * change; step DIVP now writes the multiplier as well as the dividers.
 */
#define X8H7_CLK_TRACE_MAGIC  0x434C4B35u  /* "CLK5" */

/*
 * The steps, in the order the sequence performs them. Written before the
 * action each one names, so a fault leaves the step it was attempting.
 */
#define X8H7_CLK_STEP_IDLE          0u  /* nothing attempted since startup */
#define X8H7_CLK_STEP_PLANNED       1u  /* arithmetic done, nothing touched */
#define X8H7_CLK_STEP_FLOW_HELD     2u  /* about to assert back pressure */
#define X8H7_CLK_STEP_SEM           3u  /* about to take the RCC semaphore */
#define X8H7_CLK_STEP_IRQ           4u  /* about to mask interrupts */
#define X8H7_CLK_STEP_CYCCNT        5u  /* about to read the cycle counter */
#define X8H7_CLK_STEP_VOS_UP        6u  /* about to raise the voltage scale */
#define X8H7_CLK_STEP_LATENCY_UP    7u  /* about to raise the wait states */
#define X8H7_CLK_STEP_HSI           8u  /* about to ready the oscillator */
#define X8H7_CLK_STEP_PARK          9u  /* about to move the core off PLL1 */
#define X8H7_CLK_STEP_PLL_OFF      10u  /* about to stop the loop */
#define X8H7_CLK_STEP_DIVP         11u  /* about to write the divider */
#define X8H7_CLK_STEP_PLL_ON       12u  /* about to restart the loop */
#define X8H7_CLK_STEP_RELOCK       13u  /* about to wait for the lock */
#define X8H7_CLK_STEP_VERIFY       14u  /* about to read the divider back */
#define X8H7_CLK_STEP_RESTORE      15u  /* about to move the core back */
#define X8H7_CLK_STEP_LATENCY_DOWN 16u  /* about to lower the wait states */
#define X8H7_CLK_STEP_VOS_DOWN     17u  /* about to lower the voltage scale */
#define X8H7_CLK_STEP_SCALER       18u  /* about to tell the kernel the rate */
#define X8H7_CLK_STEP_UNWIND       19u  /* about to release what it took */
#define X8H7_CLK_STEP_DONE         20u  /* returned normally */

struct x8h7_clk_trace {
	uint32_t magic;
	uint32_t step;       /* one of the above, from the LAST attempt */
	uint32_t attempts;   /* commanded changes, surviving a restart */
	uint32_t target_hz;  /* what the last attempt was asked for */
	uint32_t from_hz;    /* what it was running at when asked */
	uint32_t divp;       /* the divider it intended to write */
	uint32_t faults;     /* attempts that never reached DONE */
	/*
	 * WHERE THE LAST UNFINISHED ATTEMPT DIED, kept apart from `step` on
	 * purpose. `step` has to be cleared once a fault is counted, or every
	 * later restart counts the same one again - but clearing it would
	 * throw away the one number this whole block exists to carry. So the
	 * step is copied here first, and this field is the one to read after
	 * a restart. It stays put until another attempt fails.
	 */
	uint32_t fault_step;
	/*
	 * ===================================================================
	 * THREE REGISTERS CAPTURED FROM INSIDE THE WINDOW, BECAUSE THE WINDOW
	 * CANNOT BE OBSERVED FROM OUTSIDE IT
	 * ===================================================================
	 *
	 * The sequence masks interrupts, stops the loop, writes, restarts it
	 * and waits for the lock. By the time any reader can ask a question
	 * the loop is running again, so registers read afterwards say what the
	 * sequence LEFT and not what it passed through.
	 *
	 * THAT COST A CONCLUSION ON 2026-12-06. Gating the three outputs off
	 * around the write did not make the divider writable, and the
	 * registers read afterwards showed the enables back on - which proves
	 * the re-enable took effect and says nothing about whether the disable
	 * ever did. The finding was sound and its proof was an inference, and
	 * it did not have to be: the sequence holds the only vantage point
	 * there is, so the sequence is what has to take the reading.
	 *
	 * Captured raw rather than reduced to a flag, so a reading nobody
	 * anticipated is still legible to whoever reads it next.
	 */
	uint32_t cr_after_off;      /* RCC_CR once the loop was seen stopped */
	uint32_t divr_after_write;  /* PLL1DIVR after the writes, before restart */
	uint32_t cr_after_on;       /* RCC_CR once the lock was seen returned */
	/*
	 * The scale the last attempt left and the one it aimed for. A fault at
	 * step VOS_UP or VOS_DOWN leaves these two different, and the pair says
	 * which way the voltage was moving when it stopped.
	 */
	uint32_t vos_from;
	uint32_t vos_to;
	/* The multiplier the last attempt intended to write, beside `divp`. */
	uint32_t muln;
};

/*
 * Copy out the breadcrumb. `magic` is zero in the copy when the block holds
 * nothing trustworthy, so a caller never has to know the magic word to decide
 * whether the rest of the fields mean anything.
 */
void x8h7_coreclock_trace(struct x8h7_clk_trace *t);

#endif /* X8H7_CORECLOCK_H_ */
