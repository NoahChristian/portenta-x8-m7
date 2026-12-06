# Changing the core clock at runtime

**Status, 2026-12-06: implemented, flashed, confirmed and working.** The
kernel half is `CONFIG_SYSTEM_CLOCK_HW_CYCLES_PER_SEC_RUNTIME_UPDATE`,
committed in `44edc26`. The register sequence described below is
`m7/src/coreclock.c`, with its planner beside it and the `clk` verb reaching
it, committed in `bf9acd3`. Four changes were verified on hardware - 480 to
240, 240 to 480, 480 to 120 and 120 to 480 - with no fault at any rung, and
32 MHz has since been reached the same way. This file exists so the next
session starts from a design rather than from the reading that produced it.

**This header said "NOT implemented" and "the register sequence below is not
written" for the rest of 2026-12-06, while the body already carried
measurements of that sequence running on hardware - a hard fault, an accepted
divider and a cycle cost.** It was committed and pushed in that state. A
reader who trusts a status line takes the tables below it for predictions and
re-derives work that is finished, which is the one outcome this file was
written to prevent. The head is what a reader checks first and stops at, so
updating a document's body without its head leaves the stale half in the
place that gets believed.

## Why the coprocessor does the conversion, not the host

An earlier draft of this proposed reporting cycles from the firmware and
converting to microseconds on the application processor. **That is the wrong
architecture and it was rejected by the owner on 2026-12-06:** the
coprocessor will always want a real-time capability of its own, and moving
the notion of time onto Linux gives that away for future work. The
coprocessor holds its own deadlines, its own sample grid and its own sample
timestamps.

**Corrected 2026-12-06, the same day it was written.** This section also
carried the sentence "a part that can only count ticks and must ask the host
what they mean cannot enforce a deadline." That does not follow, and it was
an invented consequence of the kind `tools/aphorismcheck.py` exists to refuse
- found by sweeping this repository with that checker's own tests. Deadlines
on this core run through `K_MSEC`, `k_sleep` and the timers against
`z_clock_hw_cycles_per_sec`, none of which care what units a status reply is
formatted in; a firmware reporting raw cycles would enforce its deadlines
exactly as well. The claim read as a mechanism, sat at the head of a design
document, and would have been reasoned from.

**The consequence that does follow** is narrower and is about this change
specifically. The firmware changes its own rate at runtime, so a host
converting cycles to microseconds would have to know which rate was in force
for each figure it converted - and it cannot observe a change nothing told it
about. Every microsecond it printed after an unannounced change would be
wrong by the ratio of the two rates, silently, including in rows already
written to `sweep_log.csv`.

So the scaler belongs on the coprocessor, and the kernel's own notion of its
rate has to move with the hardware.

## What is already in place

`CONFIG_SYSTEM_CLOCK_HW_CYCLES_PER_SEC_RUNTIME_UPDATE=y` in `m7/prj.conf`.

Verified rather than assumed: `z_clock_hw_cycles_per_sec` is a variable in
RAM at `0x24020128` in the built image, where it had been a compile-time
constant. So `sys_clock_hw_cycles_per_sec()` reads memory, and everything
derived from it follows a change - `k_cyc_to_us_floor64` and therefore every
microsecond field in the `wire` and `dwt` replies, every `K_MSEC` timeout,
`k_sleep`, the timers and the scheduler.

`cortex_m_systick.c` - the timer driver this board uses - implements
`z_sys_clock_hw_cycles_per_sec_update()` itself: it takes the clock spinlock,
re-derives the minimum delay as a wall-clock budget, folds in elapsed cycles,
rescales the synthesized counter and the announce baseline from old cycles to
new, and reprograms the reload scaled by the ratio, with separate tickless
and tickful branches. **None of that has to be written here.**

`DWT CYCCNT` needs nothing. A cycle count stays a cycle count, which is why
`cyc/arm` is the one figure already immune to a clock change.

## The lever is PLL1 DIVP, and not the core prescaler

**Not D1CPRE.** `clock_stm32_ll_h7.c` refuses it at build time, and the
reason is in the `#error`: "Zephyr doesn't make a difference today between
these two clocks", so dividing HCLK from SYSCLK leaves every peripheral rate
the clock subsystem reports wrong.

**PLL1 DIVP** keeps `SYSCLK == HCLK`'s relationship intact, is what
`m7/boards/coreclock.overlay` already uses to make the rungs, and reaches
seven of the nine from one loop operating point:

```
mul-n 120, loop 960 MHz        div-p   2 = 480 MHz
                               div-p   4 = 240
                               div-p   8 = 120
                               div-p  30 =  32
                               div-p  40 =  24
                               div-p  60 =  16
                               div-p 120 =   8
```

64 MHz and 4 MHz come from `mul-n 32`, a loop change, and are out of scope -
reaching them at runtime needs a PLL re-lock rather than an output divider.

The loop frequency does not have to be assumed: it is
`sys_clock_hw_cycles_per_sec() * LL_RCC_PLL1_GetP()`, which is
self-calibrating and holds whatever the build was configured for.

## Both directions, and the ordering is the arena carve's ordering

The first draft of this was down-only, on the grounds that a rise needs the
wait states and the voltage raised first. **That was rejected, correctly: a
core that scales with its workload has to go up as well as down, and the
asymmetric ordering is the work rather than a reason to avoid it.**

It is the same rule `arm_or_park` already states for the slot division -
enlarge before a rise, shrink after a fall - and the same mistake was made
there an hour earlier: the rise half shipped, the fall half did not, and the
depth stuck at two until `4b0bff4` finished it.

```
peak = max(current_hclk, park_hclk, target_hclk)

if peak > current_hclk:    LL_SetFlashLatency(peak)          /* BEFORE */
park SYSCLK on HSI
LL_RCC_PLL1_Disable();     wait PLL1_IsReady() == 0
LL_RCC_PLL1_SetP(divp)     /* and SetQ, SetR */
LL_RCC_PLL1_Enable();      wait PLL1_IsReady() == 1
achieved_p = LL_RCC_PLL1_GetP()   /* and REFUSE if it is not divp */
LL_RCC_SetSysClkSource(PLL1); wait GetSysClkSource() == STATUS_PLL1
if achieved_hclk < peak:   LL_SetFlashLatency(achieved_hclk) /* AFTER */

z_sys_clock_hw_cycles_per_sec_update(achieved_hz)
```

**The loop has to be stopped, and that was settled by measurement and not by
reading.** `DIVP` sits after the loop, so writing it looks like it should
re-divide an output that is still being generated, with the multiplier and
pre-divider holding the lock and neither of them moving. That reasoning is
right about the loop and wrong about the register, and the two are different
claims. Three attempts on hardware on 2026-12-06:

| attempt | `PLL1DIVR` afterwards | cost |
|---|---|---:|
| loop enabled, outputs live | unchanged at P=Q=R=2 | hard fault |
| loop enabled, `DIVP1EN`/`DIVQ1EN`/`DIVR1EN` cleared | unchanged at P=Q=R=2 | 442 cycles |
| **loop stopped** | **accepted** | **~3800 cycles** |

The first cost the part its link and needed the debug port, because the
sequence trusted the write and lowered the wait states for a rate it had not
reached. The second and third both reported cleanly, because by then the
divider was read back. The field is gated by `PLL1ON`, not by the output
enables, and the vendor's "shall be called only when PLL1 is disabled" is
exactly right about it.

**Stopping the loop opens a door instead of closing one.** Every rung above
shares one operating point, so only the output divider differs between them
and the re-lock buys those rungs nothing in itself. The two rungs that need
multiplier 32 - 64 MHz and 4 MHz - need the multiplier written, which needs
precisely this stop-write-restart. So the mechanism the part forced on us is
the one those rungs were always going to require: adding them is a change to
`x8h7_clk_plan` and the write above, not to the shape of the sequence. The
planner's refusal of those two rates stays a statement about the operating
point in force.

**The park is still there for its own reason.** The core is taken off this
output before the loop stops, so it is never clocked by a loop being stopped
or a divider being rewritten underneath it, and the park is confirmed by
status rather than assumed.

**Measured cost: about 3700 to 3900 core cycles** across 480 to 240, 240 to
480, 480 to 120 and 120 to 480, against 442 for the refused attempt that did
no re-lock. The re-lock is therefore nearly the whole cost, and it is spent
with interrupts masked - roughly 15 microseconds at 240 MHz, under one
exchange at the fallback length.

**`peak` INCLUDES THE HSI PARK**, which is the case easiest to miss. HSI is
64 MHz here, so the park's HCLK is 32 MHz. Going from 8 MHz up to 480 the
park is itself an increase over the starting rate, and the wait states have
to cover it before the park - even though the park is far below the final
target. A rule written only against `target` would corrupt instruction
fetches on exactly that transition.

## The wait states come from the vendor, and the table is not retyped

`LL_SetFlashLatency(HCLK_Frequency)` is declared in the public
`stm32h7xx_ll_utils.h`. Its body reads `LL_PWR_GetRegulVoltageScaling()` and
selects the latency band for the current voltage scale AND the device
revision - it carries per-revision tables behind `STM32H7_DEV_ID`. So it is
correct in both directions and no latency table belongs in this tree.

HCLK is `SYSCLK / HPRE`, and `HPRE` is fixed by the device tree and does not
move at runtime. Take the ratio once at init from the boot values and apply
it to the target; do not pass SYSCLK in place of HCLK, which would overstate
the frequency and silently add wait states to every measurement.

## Voltage scaling needs no table either, and that is not a dodge

The frequency-to-scale mapping is `UTILS_MAX_FREQUENCY_SCALE0..3` in the
vendor's `stm32h7xx_ll_utils.c`. It is revision-dependent - three different
sets behind `#if` - and it is **private to that translation unit**, so it
cannot be called and must not be retyped.

It is also not needed. Zephyr's clock init calls
`optimize_regulator_voltage_scale()` for the rate the image was built at, so
**the boot voltage scale already covers the image's maximum frequency, and
DIVP can only produce rates at or below it.** Every reachable target is
therefore covered by the voltage already set.

So: **build at 480 MHz and the whole range 480 down to 8 is live in both
directions, repeatedly.** The ceiling is the part's own maximum rather than
an artifact of the implementation. Lowering the scale at a slow rung would
save power and needs the reference manual's table; it is an optimization, not
a capability, and nothing here depends on it.

The one guard the function owes: **refuse a target above the rate the image
booted at**, because that is the rate the voltage was set for.

## The link is held across it with back pressure

A clock change makes the coprocessor unable to service exchanges for the
duration, and the controller keeps clocking. A core-clock change is not a
length change, so the settling window does not open for it and the resulting
failures would count.

`x8h7_flow_hold(ms)` asserts the flow-control line and auto-releases on a
timer. Back pressure is the right mechanism because it has no deadline by
design - the handshake says only "not now", and nothing in the transport may
time out against a held pause. Assert it, change the clock, update the
scaler, release.

That is also why the depth work of 2026-12-06 matters here: until
`bb4ab9d` the hold-off was asserted on every exchange anyway, so it could
not have been used to signal anything.

## The RCC is shared, so the semaphore is not optional

`z_stm32_hsem_lock(CFG_HW_RCC_SEMID, ...)` round the register sequence. The
other core on this part can touch the same registers, and
`clock_stm32_ll_h7.c` takes that semaphore for exactly this reason.
`CFG_HW_RCC_SEMID` is in `soc/st/stm32/common/stm32_hsem.h`.

## What it buys beyond convenience

`tools/linkcell.py` carries a standing caveat: a figure from one image may
not be set beside a figure from another, because the instrument perturbs the
layout it measures and layout has been measured moving this link's error rate
thirtyfold. **One image across every rung removes layout from the envelope
entirely**, which no amount of care with nine separate images can do.

## What it costs, and it is a real cost

Today the image digest identifies the rung, and `measured_<N>MHz.md` leans on
that. One image spanning seven rungs means the recorded rung has to come from
the firmware's reported `cpu_hz` rather than from the build. `tools/rungs.py`
already checks the clock the image reports against the clock it asked for -
that check stops being a safety net and becomes the primary provenance.

## The first measurement to take, and its falsifier

Switch 480 to 240 at runtime and compare against `measured_240MHz.md`, which
was taken on a natively built 240 MHz image. The rungs 480, 240 and 120 all
have recorded tables to check against.

**If a runtime-switched rung does not match its natively built table, the
approach is not usable for the envelope** - and the most likely reason would
be the wait states, since a runtime target reaches its rate carrying whatever
band `peak` demanded on the way. That is worth knowing before any rung is
re-swept this way.
