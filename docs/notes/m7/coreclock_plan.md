# Notes on `m7/src/coreclock_plan.h` and `m7/src/coreclock_plan.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

Terms used below: the phase-locked loop (PLL) whose output divider (DIVP)
sets the system clock (SYSCLK), which the bus prescaler divides to the bus
clock (HCLK).

## Why the planner is a separate file

**Why this is a separate file with no hardware includes.** The rule it carries -
which divider reaches a rate, and which bus clock the flash wait states have
to cover on the way there - is the part of a clock change that is wrong
silently. A wrong divider still programs, and the part then runs at a rate
nobody computed; wait states too low for a frequency the sequence passes
through corrupt instruction fetches at the one moment there is no way to
observe them.

In `coreclock.c` that arithmetic sat between a semaphore and an interrupt
mask, where no test on a host could reach it and the only way to exercise a
case was to flash the part and ask for that rate. Here every case is a
function call, and `coreclock_plan_selftest.c` runs them on the simulated core
with the toolchain the firmware is built with.

## Where the voltage scale limits come from

The vendor's own copy, `UTILS_MAX_FREQUENCY_SCALE*` in
`stm32h7xx_ll_utils.c`, is private to that file, and for this line it has no
scale 0 entry at all: the scale 0 and scale 1 field values are the same, with
overdrive in a separate bit. So it cannot be called, and could not answer for
480 MHz if it could.

These are the same figures Zephyr's driver carries upstream for this family
as `VOS_CPU_FREQ_LIMITS_MHZ` and `VOS_AHB_FREQ_LIMITS_MHZ` (commit
848d6bb115, 2026-11-20). Scale 2 and 3 also match the vendor's 300 and
200 MHz. `coreclock_plan_selftest.c` restates them as cases, so an edit here
fails a test instead of retuning one.

## Which side of the clock change the voltage moves on

**A rise in voltage goes first and a fall goes last** (`x8h7_clk_plan_scale`).
Every clock the sequence passes through - the rate in force, the oscillator
park and the target - has to be inside the scale in force at that moment.
Raising the voltage first covers all three, because a higher scale permits
more. Lowering it last means it only ever has to cover the target.

## Multiplier search order

**The order is fixed and depends only on the target** (`x8h7_clk_plan_loop`),
never on the rate in force, so a rung lands on one operating point whichever
rung it was commanded from:

1. the booted multiplier - every rung the production loop reaches keeps the
   loop it has always had, so the existing tables stay comparable
2. `X8H7_SLOW_MULN` - the build-time slow loop, see its comment in
   `coreclock_plan.h`
3. any other multiplier in the band, highest loop first

`docs/freq_table.md` lists the choice for every whole-megahertz rate, and
`tools/freqtable.py` generates it from the same rule.
