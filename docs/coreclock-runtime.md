# Changing the core clock at runtime

**Status, 2026-12-06: implemented, flashed, confirmed and working.** The
kernel half is `CONFIG_SYSTEM_CLOCK_HW_CYCLES_PER_SEC_RUNTIME_UPDATE`,
committed in `5cc1bde`. The register sequence described below is
`m7/src/coreclock.c`, with its planner beside it and the `clk` verb reaching
it, committed in `cb8012c`. Four changes were verified on hardware - 480 to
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

64 MHz and 4 MHz come from `mul-n 32`, a loop change. They were out of scope
when this was first written; see "The multiplier joins the sequence" below.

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
depth stuck at two until `e9afa21` finished it.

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
`x8h7_clk_plan` and the write above, not to the shape of the sequence.

**The multiplier joins the sequence.** Built 2026-12-06, not yet flashed.
`x8h7_clk_plan_loop` in `m7/src/coreclock_plan.c` chooses the multiplier
before `x8h7_clk_plan` chooses the divider, and the sequence writes both in
the same stopped window - they share `RCC_PLL1DIVR` and the same gate. The
choice depends on the target alone: the booted multiplier if it reaches the
rate, then multiplier 32 (the build-time slow loop, so a commanded 64 or 4 MHz
is the operating point the image built for that rung used), then any other
multiplier in the 192 to 960 MHz band, highest first. The reference and the
band do not change, so the input range and wide-range selection set at boot
stay correct and are not written. `docs/freq_table.md`, generated by
`tools/freqtable.py` from the same rule, lists the choice for every rate.

One refusal path changed with it. With only the divider in play, a write that
did not take left the old ratio and the core went back to the loop. With two
fields in play, one taking and the other not can give a rate above both ends:
from 64 MHz at (32, 4) towards 8 MHz at (120, 120), the multiplier alone
landing gives (120, 4), 240 MHz, against wait states raised for a 32 MHz bus.
So the core now returns to the loop only when the read-back rate equals the
rate it left; otherwise it stays on the oscillator and tells the kernel so.
The trace and report each gained a multiplier field, so the magic word moved
from `CLK4` to `CLK5`.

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

## The voltage scale moves with the clock

**Until 2026-12-06 it did not, and the reason given here was wrong.** This
section used to say Zephyr's clock init chose the scale for the rate the
image was built at, so the boot scale covered every rung below it. The
conclusion held and the premise did not. Zephyr v4.5.0's
`optimize_regulator_voltage_scale(uint32_t sysclk_freq)` never reads its
argument and sets the top scale at every rate. The part was read at scale
0, overdrive, at both 480 MHz and a commanded 32 (`docs/MEASURED.md`,
2026-12-06). So every power and temperature figure at a slow rung was taken
at the 480 MHz operating point. That is why the scale moves now: the rung
ladder exists to find how little core this link needs.

**Upstream has since fixed the build-time half.** Zephyr commit 848d6bb115
(2026-11-20) replaces that function with a `voltage-scale` devicetree
property on the power node. It does not help here. It is fixed when the
image is built, and an image built at 480 must boot at scale 0, so a
commanded rung still needs the scale moved at runtime. That is this file's
job.

### The limits are typed, and that is deliberate

The vendor's own table, `UTILS_MAX_FREQUENCY_SCALE*` in
`stm32h7xx_ll_utils.c`, is private to that file and has no scale 0 entry for
this line, so it cannot be used. `m7/src/coreclock_plan.h` carries the
datasheet figures for the STM32H742/3/5/7 and H750/3/5/7, the same ones
Zephyr's upstream driver carries:

| scale | most `SYSCLK` | most `HCLK` | rungs here, prescaler 2 |
|---|---|---|---|
| 0, overdrive | 480 MHz | 240 MHz | 480 |
| 1 | 400 MHz | 200 MHz | none |
| 2 | 300 MHz | 150 MHz | 240 |
| 3 | 200 MHz | 100 MHz | 160 and below |

`x8h7_clk_scale_for` picks the lowest voltage that covers both clocks, and
`coreclock_plan_selftest.c` restates every limit at the boundary and one
hertz past it, so an edit to the table fails a test.

### Up first, down last

Every clock the sequence passes through has to be legal at the scale in
force at that moment: the rate it leaves, the oscillator park and the
target. So:

- **A rise in voltage comes before anything else moves**, at the old rate,
  which both scales cover. The wait states in force stay valid, because at a
  higher voltage the flash needs fewer of them for the same bus clock. Then
  the wait states rise as before, and the vendor's routine chooses them for
  the scale just set, because it reads the scale register.
- **A fall in voltage comes after the clock is at the target and the wait
  states have come down.** At a lower voltage the flash needs more wait
  states, and the vendor's routine cannot say how many until the lower
  scale is in force. So the latency goes to seven, which covers every
  scale, and is read back. The scale moves. Then the vendor's routine sets
  the real latency against the new scale. If the latency read-back fails,
  the voltage stays where it is.

The park at 64 MHz, a 32 MHz bus, fits scale 3, and a build assertion in
`coreclock.c` holds the tree to that.

**Overdrive is two steps each way on this line**, because scale 0 is the
scale 1 field value plus `SYSCFG_PWRCR.ODEN`. In: set scale 1 and wait for
the ready flag, then set `ODEN` and wait. Out: clear `ODEN` and wait, then
write the target's field and wait. Every wait has the file's usual
iteration budget.

### The booted scale is the ceiling on voltage

The sequence never sets a scale above the one the image booted at. Overdrive
is only legal under some supply configurations, and boot is what decided
that. A rate that would need more is refused as `above_boot`, before any
register is written.

The rate ceiling stays as well: **refuse a target above the rate the image
booted at**, the highest rate that image has been seen to run.

### When the regulator does not report ready

- **On a rise**: nothing but the scale register has moved. The clock is not
  raised, and `clk` answers `voltage`. A higher voltage than the clock needs
  is safe, so the scale is left as written.
- **On a fall**: the clock already reached the target, so the answer is `ok`
  and `clk_vos_stuck` counts it. The latency is then chosen against the
  scale field as the failed step left it. In this vendor revision's tables a
  lower scale's band edges sit at or below a higher one's, so that latency
  covers either outcome.

### What the reply carries

`clk_vos` and `clk_vos_boot` are scale numbers, with 4 for a register
reading that names no scale. `clk_d3cr` and `clk_pwrcr` are the two raw
registers they were decoded from, because scale 0 and scale 1 share a field
value and only `ODEN` separates them. `clk_vos_changes` and `clk_vos_stuck`
count moves that did and did not report ready, and `clk_trace_vos_from` and
`clk_trace_vos_to` are the move the last attempt planned.

### Checked on the part, 2026-12-06

Image `f2651ee84a69bd03`, firmware 0.1.11, flashed through `tools/m7load.py`
and confirmed. Steps 1 to 5 matched their predictions; step 6 could not
decide. Results first, then the list as it was written before the flash.

| step | read off the part |
|---|---|
| 1, boot | `clk_vos 0`, `clk_vos_boot 0`, `clk_d3cr 0x0000e000` (`VOS` `0b11`, `VOSRDY`), `clk_pwrcr 0x00000081` (`ODEN`) |
| 2, `clk 32` on a 60 s trial | `clk_status ok`, `clk_vos 3`, `clk_d3cr 0x00006000` (`VOS` `0b01`, `VOSRDY`), `clk_pwrcr 0x00000000`, `clk_vos_changes 1`, `clk_vos_stuck 0` |
| 3, trial expiry | back at 480 MHz, `clk_auto_reverts 1`, `clk_vos 0`, `clk_d3cr 0x0000e000`, `clk_pwrcr 0x00000081`, `clk_vos_changes 2`, trace 3 to 0 |
| 4, 240 / 120 / 480 | scale 2 (`clk_d3cr 0x0000a000`), scale 3, scale 0; `clk_vos_changes 5`, `clk_vos_stuck 0`, `clk_faults 0`, `clk_waitstates 0` throughout |
| 5, link at scale 3 | `tools/linklen.py --min-mhz 32` inside a 300 s trial at 32 MHz: 9 of 9 lengths, 256 to 65536 bytes, 0 bad checks, recorded in `length_gate.csv` at 32 MHz. Same gate at 480 MHz first: 9 of 9 |
| 6, die temperature | 40.6, 41.2, 41.6 degrees Celsius at 32 MHz on scale 3, against 40.0 to 42.5 across the 48 points of the scale 0 sweep at the same rung |

**Step 6 is inconclusive, and the falsifier as written was too weak to
decide it.** On this sensor the whole span from 32 MHz to 480 MHz is about
3 degrees (41 against 43.8, read the same afternoon). A voltage change at a
rung where the core draws little is expected to be smaller than that, and
the sensor reads in steps of about 0.3 degrees with more spread than that
between points. So no difference here does not show that the regulator
stayed put. The evidence that it moved is the register state: the field read
back as written, and `VOSRDY` was set after every move. An observation
independent of the registers needs a meter on the core supply rail, measured
at one rung on both scales. This image always runs 32 MHz at scale 3, so the
scale 0 side of that measurement needs the previous image, which ran every
rung at scale 0.

The serial port question in step 5 is answered for this board by
measurement: the link carries every length at scale 3. Whether the
datasheet's kernel-clock limit at scale 3 covers it has still not been read.

As written before the flash:

1. **`clk` with no argument right after boot.** Predict `clk_vos 0`,
   `clk_vos_boot 0`, `clk_d3cr` with `VOS` `0b11` and `VOSRDY` set, and
   `clk_pwrcr` with `ODEN` set - the registers `MEASURED.md` read on
   2026-12-06. Falsifier: `clk_vos_boot 1` with `ODEN` set in `clk_pwrcr`
   means the decoding is wrong.
2. **`clk 32 60`, then `clk`.** Predict `clk_status ok`, `clk_vos 3`,
   `clk_vos_changes 1`, `clk_vos_stuck 0`, and `clk_d3cr` with `VOS` `0b01`.
   The trial deadline brings the part back by itself if the link dies at
   scale 3.
3. **Let that deadline expire.** Predict a return to 480 MHz at `clk_vos 0`
   with `clk_vos_changes 2`. This is the overdrive entry, the one move this
   project has never made outside Zephyr's boot code.
4. **`clk 240`, then `clk 120`, then `clk 480`.** Scale 2, scale 3, then
   scale 0: both middle moves and both overdrive steps.
5. **The link at scale 3.** `tools/linkcheck.py` and a short `linklen`
   pass at a commanded 32 MHz, before any sweep is believed. The serial
   port's kernel clock and the converter's both run from the 64 MHz
   oscillator, which is what the part runs on out of reset, at scale 3.
   Whether the datasheet's kernel-clock limits at scale 3 cover 64 MHz for
   that serial port has not been checked. This run is what answers it.
6. **The die temperature at scale 3 against scale 0** at the same commanded
   rung. Predict lower. Falsifier: no difference beyond a sweep's spread,
   which would mean the regulator did not move whatever the registers say.

**A separate problem, found while doing this and not fixed here.** This
build's `stm32h7xx_ll_utils.c` predates hal_stm32 pull request 418 (merged
2026-10-29). For this part it reads scale 0 as scale 1 and picks two wait
states for a 240 MHz bus. That pull request's own description puts the
reference manual's figure for scale 0 at four. Zephyr's boot uses the same
routine, so that is the setting the part has always run at 480. It is a
property of the module version, not of this file.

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
`cdd1bf4` the hold-off was asserted on every exchange anyway, so it could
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
