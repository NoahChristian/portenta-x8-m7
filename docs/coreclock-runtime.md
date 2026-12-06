# Changing the core clock at runtime

**Status, 2026-12-06: designed and grounded, NOT implemented.** The half that
is done is `CONFIG_SYSTEM_CLOCK_HW_CYCLES_PER_SEC_RUNTIME_UPDATE`, committed
in `44edc26`. Nothing calls the update yet, and the register sequence below
is not written. This file exists so the next session starts from a design
rather than from the reading that produced it.

## Why the coprocessor does the conversion, not the host

An earlier draft of this proposed reporting cycles from the firmware and
converting to microseconds on the application processor. **That is the wrong
architecture and it was rejected by the owner on 2026-12-06.** The
coprocessor holds its own deadlines, its own sample grid and its own sample
timestamps; that is what makes it the real-time core rather than a counter
Linux reads. A part that can only count ticks and must ask the host what they
mean cannot enforce a deadline.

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
LL_RCC_PLL1_Disable(); wait !IsReady
LL_RCC_PLL1_SetP(divp)
LL_RCC_PLL1_Enable();  wait IsReady
LL_RCC_SetSysClkSource(PLL1); wait GetSysClkSource() == STATUS_PLL1
if target_hclk < peak:     LL_SetFlashLatency(target_hclk)   /* AFTER */

z_sys_clock_hw_cycles_per_sec_update(target_hz)
```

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
