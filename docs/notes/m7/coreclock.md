# Notes on `m7/src/coreclock.h` and `m7/src/coreclock.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

The design these files implement is `docs/coreclock-runtime.md`. Terms used
below: the reset and clock control block (RCC), the phase-locked loop (PLL)
whose output divider (DIVP) sets the system clock (SYSCLK), the bus clock
(HCLK) that SYSCLK is divided down to, the high-speed internal oscillator
(HSI) the system clock parks on while the loop is reconfigured, and the
voltage scale (VOS) the core regulator is set to.

## The divider write that was dropped

**The divider did not take the value it was written.** **Measured** 2026-12-06: with
PLL1 enabled and locked, all three writes to `PLL1DIVR` were dropped by the
hardware and the register still read its booted P, Q and R afterwards.
Nothing reported an error - the writes simply had no effect.

**What that cost, and why there is a code for it.** The sequence took the write on
trust, lowered the flash wait states for the rate it believed it had reached,
and the part was still running at twice that. `FLASH_ACR` read one wait state
against a 240 MHz bus, so the next instruction fetch returned something that
was not the instruction, and the core ended in a hard fault with the link dead
and the debug port the only way in.

So the divider is read back, and every figure downstream - the wait states
and the rate handed to the kernel - comes from what the register holds rather
than from what was asked for.

**The read-back stays whatever the mechanism is.** Gating the three loop outputs
off around the write was measured on 2026-12-06 and did not make the register
writable either: `PLL1DIVR` still held P=Q=R=2 with `RCC_PLLCFGR` showing the
enables back on. The loop is stopped outright now, which is what the vendor
documents - and `X8H7_CLK_DIVP_REFUSED` is what reports it if that turns out
not to be enough either.

## Trial changes that undo themselves

**The same change, but it undoes itself unless somebody says otherwise**
(`x8h7_coreclock_set_for`).

**What this is for, stated as the failure it covers.** A rung is reached by
commanding it over the link, and the link runs on the clock being changed. A
rung where the link stops answering therefore cannot be left: the command that
would bring the part back is carried by the thing that just died. The project
has one such rung already - 32 MHz, which `docs/PLAN.md` records as answering
nothing while its wire stays healthy - and every experiment there would
otherwise cost a debug-port reset to get out of.

So the change is applied with a deadline. If `x8h7_coreclock_keep` is not
called within `hold_s` seconds, the part returns to the rate it booted at on
its own, with no command and nothing of the caller's running.

`hold_s` of zero arms no return and is exactly `x8h7_coreclock_set`.

**This is the pattern the firmware update path already uses**, deliberately:
stage, try, and confirm only once the thing is known to work, with the
untouched state as the automatic outcome. The difference is the timescale and
that the state lives in a timer rather than on disk - which is the right trade
here, because a clock change does not survive a restart anyway.

**The return runs on the system work queue**, not from a timer callback, so it is
a thread and may take the semaphore and assert back pressure like any other
caller. It is scheduled **after** the change has been applied, so the timeout is
counted against the rate that is actually in force.

## The breadcrumb

**The breadcrumb, and why it is not in** `.bss`.

**On** 2026-12-06 **the first commanded change put the core in a hard fault** and the
sequence had no way to say where. Read over the debug port afterwards: every
counter zero, the clock tree at its booted values, and the core sitting in the
fault handler. Three separate accounts fit those readings - a refusal before
any register was touched, a fault partway through, and a restart that
re-zeroed the evidence - and nothing on the part could tell them apart. Hours
went into narrowing it by inference from register contents, and the answer was
still a list of candidates.

The counters could not help, because `.bss` is cleared at startup: after a
restart they read exactly as they do before the first attempt. **A diagnostic
that is erased by the event it diagnoses reports on the wrong run.** This
project has recorded that shape before - `tools/m7peek.py` exists because the
counters were reachable only through the link, which is the thing that
breaks.

So the trace lives in a section the startup code does not clear, and carries
`magic` to say whether its contents mean anything. Memory that has never been
written holds whatever was last in it at power-on, and every 32-bit value
there is a syntactically valid step number - so without the magic word a
reader is handed a step it has no way to doubt, and sends the next flash after
whichever statement that number names.

`step` is written **before** each action, so after a fault it names the action
that was in progress rather than the last one that finished.

## Magic word history

**The magic word moves whenever the step numbers do**, and that is the whole
reason it is a word rather than a flag. The block is **not** cleared at startup,
so a trace written by one image is still in memory when the next one boots.
Keeping the magic across a renumbering would leave the new image reading an
old `step` against a new table - a valid number meaning a different
statement, which is the shape of error this block exists to stop. Changing it
makes the stale block fail the check and be cleared.

"CLK1" -> "CLK2" on 2026-12-06, when the divider read-back added a step in the
middle of the sequence.

"CLK2" -> "CLK3" on 2026-12-06, when stopping the loop replaced gating its
outputs and put three new steps in the middle. A `step` of 11 meant "about to
move the core back" under CLK2 and means "about to restart the loop" under
CLK3, so a stale block read against this table would name a statement four
places away from where the part actually stopped.

"CLK3" -> "CLK4" when the voltage scale moved into the sequence, with one step
before the wait states rise and one after they fall. The report counters live
in the same uncleared memory and grew six fields, so the new magic word is
also what clears a block laid out for the old struct.

"CLK4" -> "CLK5" when the multiplier joined the sequence: the trace and the
report each grew a field, so a block written by the CLK4 layout is cleared
rather than read at the wrong offsets. The step numbers did not change; step
DIVP now writes the multiplier as well as the dividers.

## Readings from inside the window

**Three registers captured from inside the window, because the window cannot be
observed from outside it** (`cr_after_off`, `divr_after_write` and
`cr_after_on` in `struct x8h7_clk_trace`).

The sequence masks interrupts, stops the loop, writes, restarts it and waits
for the lock. By the time any reader can ask a question the loop is running
again, so registers read afterwards say what the sequence **left** and not what it
passed through.

**That cost a conclusion on** 2026-12-06. Gating the three outputs off around the
write did not make the divider writable, and the registers read afterwards
showed the enables back on - which proves the re-enable took effect and says
nothing about whether the disable ever did. The finding was sound and its
proof was an inference, and it did not have to be: the sequence holds the
only vantage point there is, so the sequence is what has to take the reading.

Captured raw rather than reduced to a flag, so a reading nobody anticipated is
still legible to whoever reads it next.

## What makes this safe to flash

From the header of `coreclock.c`.

**The design is** `docs/coreclock-runtime.md` **and it is not repeated here.** What
`coreclock.c` carries is the part a reader of the code needs and a reader of
the design does not: the bounds on every wait, what happens when one of them
is exceeded, and which register is left in which state by each way out.

### Safe on a part that needs the debug port to recover

**What makes this safe to flash onto a part that needs the debug port to
recover.** Three properties, each of which is checkable by reading `coreclock.c`:

- **No unbounded wait.** Every poll of a ready flag has an iteration budget and a
  defined outcome when it runs out. A `while (!ready) {}` here would be
  reached with interrupts masked and the loop disabled, so the part would stop
  answering the link, stop answering its own timers, and leave no counter
  behind saying which of the three waits it was sitting in.

- **A failed re-lock lands somewhere the part can run.** If the loop does not come
  back, the system clock is already parked on the oscillator and stays there:
  64 MHz SYSCLK, 32 MHz HCLK, every thread still scheduled, the verb that
  commanded the change still able to reply. The kernel's own rate is updated
  to the park rate on that path, so the reply's microseconds are true even
  though the requested rate was never reached.

- **Every refusal happens before the first write.** The divider arithmetic, the
  ceiling check and the wait-state change are all done while the part is
  still running at the old rate from the old loop, so a refused command leaves
  every register as it was and the caller may report the old rate without
  reading anything back.

### The one thing this cannot do, stated plainly

**It cannot stop the controller clocking an exchange through the change.** Back
pressure is asserted across the whole sequence, which is the mechanism the
design names - but the controller's driver does not read that line today (see
`x8h7_flow_holdoff`, whose `flow_waits` counter at the other end has stayed at
zero because the pin has never been found asserted). So an exchange in flight
when the bus clock drops by a factor of eight is expected to fail, and a
core-clock change is not a length change, so the settling window does not
open for it and those failures count.

**That is reported rather than hidden.** The exchange and error counters the
`wire` and `stats` verbs already publish are what the cost shows up in; a
caller comparing them either side of a change is reading the real number.
Suppressing them here would make the first interesting measurement - what a
runtime rung costs the link - unobtainable from the instrument that has to
take it.

## One change at a time

**One change at a time, and this is why there is a lock at all**
(`x8h7_clk_lock`).

There are now two callers: the verb thread, and the system work queue when a
trial's deadline expires. Both write the trace, both move the counters and
both drive the same registers. The hardware semaphore inside the sequence
serializes the registers against the **other processor**; it does nothing about
two threads on this one.

`K_FOREVER` **is safe here and that is a property of the sequence rather than an
assumption.** Nothing inside the locked region sleeps, waits on another thread
or takes a second lock: every poll has an iteration budget, the back pressure
hold starts a timer rather than waiting on one, and the longest path is the
loop re-lock at a few thousand cycles. So the holder always returns and a
waiter is delayed by microseconds, not blocked.

These two (`x8h7_clk_lock` and `x8h7_clk_trial_work`) are file-scope without
`static` because the defining macros place them in iterable sections the
kernel walks, and prefixing storage class onto that expansion is not
something to rely on. The names carry the file's prefix instead, which is what
keeps them out of anyone else's way.

## Where the record lives

**In a section the startup code does not clear**, so a fault or a restart leaves
the record behind. The reasoning is on `X8H7_CLK_TRACE_MAGIC` in the header;
the short form is that `.bss` reads the same after a restart as it does before
the first attempt, so the counters alone cannot say which happened. **The
accumulating counters live here too, for the same reason** - `changes` is
worth having across the restart that a bad change causes.

**In the non-cacheable region**, because the bus-side memory is otherwise cached
and written back only on eviction. A warm reset discards whatever lines are
still dirty, so a record kept in cached memory survives a restart only in the
lines that happened to be evicted first. Read over the debug port on
2026-12-07, at 0x24044f84 on image 6c5df77d: the startup zeroing had reached
RAM in three of the four cache lines `counters` spans and not in the fourth -
seven of its eight counters held values no write in this image explains, the
eighth correct only because it was written again later. The magic word's line
had reached RAM, so every later boot believed the block and never zeroed it
again; the identical values were read on the previous image a day earlier.
One line of the trace showed the same pattern: the fields the last clock
change wrote were right and the rest were not. A dirty line discarded at a
warm reset fits all of it; an invalidate over these lines would too, and was
not ruled out. `sram_clk` in the board device tree is the last 4K of the same
bus-side memory, behind a memory protection unit (MPU) region marked
non-cacheable, in a section the startup code never zeroes - so either way
every store here lands in memory that survives a warm reset. The board file
says why it is a region of its own and not Zephyr's `__nocache` section.

**Not in data tightly coupled memory** (DTCM), which is uncached too and was tried
first: Zephyr's `soc_reset_hook` for this part writes zero over all of DTCM on
every reset, to initialize its error-correcting code. Measured on image
ea556aa7 on 2026-12-07: `changes` read 1 after a clock change and 0 after the
warm reset that followed.

## Releasing an inherited semaphore

**Release the RCC semaphore, because a fault can leave it taken and the hardware
does not clear it on a restart** (in `x8h7_coreclock_init`).

**Measured** 2026-12-06. The first commanded change faulted between taking the
semaphore and releasing it, and `HSEM_R3` then read `0x80000300` - locked,
owner field 3, which is this core. The semaphore sits in a domain a processor
reset does not reach, so it stays taken across a restart, and the next attempt
to take it waits on a holder that no longer exists. Every later boot inherits
that.

Releasing it here is safe and is not papering over the fault:

- By the time this runs - the first statement of `main()` - the clock
  subsystem's own initialization has long finished and released it. Nothing
  of ours holds it legitimately at this point, so there is no owner to rob.
- A release names the owner field. The hardware ignores one from a core that
  does not hold the semaphore, so this is a no-op on a clean boot rather than
  a hole punched in the locking.

It cures the inherited lock. It does **not** stop the fault, and a run where this
mattered is identifiable: `trace.faults` is non-zero with a `trace.step`
naming where it died.

## Stopping the loop for the divider

**Stop the loop, write the divider, start it again and wait for the lock.** **This
is what the part requires, measured twice before it was believed.**

`DIVP` is an output divider sitting **after** the loop, so on the face of it
writing it changes a ratio applied to an output that is still being
generated, and the loop never needs to lose lock. That reasoning is correct
about what the loop does and **wrong** about what the register accepts, and the
two are different claims:

- **Measured** 2026-12-06, **first attempt:** with PLL1 enabled and locked and the
  outputs live, `SetP`, `SetQ` and `SetR` all executed and `PLL1DIVR` still
  read its booted P=Q=R=2. No error, no status bit.

- **Measured** 2026-12-06, **second attempt:** with `DIVP1EN`, `DIVQ1EN` and
  `DIVR1EN` cleared across the same three writes - the loop still running,
  only its outputs gated - the register again held P=Q=R=2. So the field is
  gated by `PLL1ON`, not by the output enables.

The vendor's header says "this API shall be called only when PLL1 is
disabled" beside the setter, and it is right. It was discounted here because
the identical sentence sits beside `SetM` and `SetN`, which feed the loop and
plainly do require it, so it read as one sentence copied across five setters.

### A property of this register, not a rule about the design

**Stopping the loop is a property of this register, not a rule about the design,
and it opens a door rather than closing one.**

Every rung this image reaches shares one loop operating point - 8 MHz
reference, multiplier 120, 960 MHz out - so the only thing that differs
between 480 MHz and 8 MHz is the output divider, and the re-lock buys those
rungs nothing in itself.

**WHAT **it does buy is the rungs that need a different operating point**.** 64 MHz
and 4 MHz come from multiplier 32, because 64 would need an odd output
divider of 15 from this loop and 4 would need 240, past the 128 the output
allows. Reaching either means writing the multiplier, which sits in the same
register as the dividers and is gated the same way, so it is written in the
same stopped window. `x8h7_clk_plan_loop` chooses it; the reference and the
band are unchanged by it, so the input range and wide-range selection that
Zephyr set at boot stay correct and are not written.

**What the source park before it is for:** the core is taken off this output
before the loop stops, so it is never clocked by a loop being stopped or a
divider being rewritten underneath it. The park is confirmed by status rather
than assumed, which is what makes stopping the loop safe at all.

## Lowering the voltage last

**Voltage down last, once the clock is already at the target.**

At a lower voltage the flash needs **more** wait states for the same bus clock, so
the latency has to cover the new scale before the scale moves. The vendor's
routine cannot say what the new scale needs until the new scale is in force,
because it reads the register.

So the latency goes to its maximum, seven, which is enough at every scale and
every bus clock this part runs. Extra wait states only cost speed. It is read
back before the voltage moves, because a latency that did not take is the one
condition under which lowering the voltage is unsafe. Then the scale moves,
and the vendor's routine sets the real latency against the scale register.

**If the scale does not report ready**, the routine reads the scale field as the
failed step left it. Every value it can hold then is the scale being left or
one below it, and in this vendor revision's tables a lower scale's latency
band edges sit at or below the higher scale's, so the latency chosen covers
whichever way the regulator settles. Scale 0 reads as scale 1 there, and that
routine uses one table for both. The rate was reached, so this is counted, not
returned.
