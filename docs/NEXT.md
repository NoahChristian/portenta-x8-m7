# What is left

Why this file exists: the list of open work had only ever been said out loud,
which means it survived exactly as long as the conversation it was said in.
Everything here is either a measurement that has not been taken or a defect
that has been located and not fixed. Anything already settled is in
`MEASURED.md` and does not appear again here.

Each item says what it is blocked on, because the blocking is the part that
gets forgotten and then rediscovered.

## THE RULE THIS FILE IS KEPT UNDER, added 2026-12-05 after it broke

**A next-steps document may not contain its own history.** When an item
closes it LEAVES. The record of what it was and why it closed goes to
`MEASURED.md`, which is append-only and dated and exists for exactly that.

This file had grown to 958 lines, two thirds of which were settled. Each
wrong answer had been kept in place with corrections layered above and below
it, so a reader could not tell current from superseded without reading the
whole file in order. The specimen: a paragraph opening "**The highest-value item in this file**" and
quoting a per-transfer overhead of 216 microseconds, in the present tense,
with its own closure sitting sixty lines ABOVE it inside a blockquote. Three
separate items each claimed primacy - "the highest-value item in this file",
"the largest single item on the link", "now the only thing left wrong".

Two items had been FIXED IN THE TREE with nothing here saying so, so they
read as live defects. Anyone planning work from this
file would have started on the receive re-arm race, repaired by giving
`struct x8h7x_arm` separate buffer indices, or on the bit-serial frame check,
replaced by a table on 2026-12-01.

So: strike-through and an appended correction block are NOT how an item is
retired here. Delete it, and let `MEASURED.md` carry it.

## Instrumentation that other work is waiting on

### A record that survives a reset — and it cannot be in memory

**Answered 2026-11-29, in the negative.** A `ramoops` region was built,
installed and registered, and kept nothing across a reset at two addresses
1.5 GiB apart - not even the console zone, which the kernel writes
continuously. A reset re-initializes LPDDR4 from scratch, so **no address and
no zone layout makes memory persistent on this part.** Measured in
`MEASURED.md`; the tool is `tools/x8pstore.py` and the board is back to its
prior state.

What is left of the item:

- **The motivating case needs no crash dump.** The light sleep state resets
  the board; what that needs is an intention written to flash and flushed
  before the attempt. The first try at this failed only because it wrote to
  `/var/log`, which is a temporary filesystem here. That is a small script,
  not a kernel change, and it unblocks the sleep work.
- **A real crash dump needs a kernel rebuild.**
  `# CONFIG_PSTORE_BLK is not set`, so pstore's block backend is not
  available; enabling it would write dumps to a partition rather than to
  memory, which is the only thing that can survive here.
- **One doubt, deliberately not resolved.** A panic was not tried. It goes
  through the same reset path, so it is expected to behave the same, and the
  cost of being wrong is a board hung where nobody can reach the power. Try
  it only with somebody at the bench.

### The firmware's clock set path

**Narrowed to one function on 2026-11-29, and the stale-payload theory it
replaces is retracted.** There is no substitution anywhere: the driver's
request is correct on the wire, the firmware's struct and opcode match it, the
read path reports the hardware faithfully, and the hardware takes a set
first time when written over the debug port. What has never worked is the
firmware applying a `SET_DATE` it receives.

Everything a set needs was already in place, read off the part: oscillator on,
ready and selected; peripheral clocked; backup domain writable; prescalers as
the firmware configures them; and `INITS` clear, meaning no set had ever
landed. Measurements in `MEASURED.md`.

- **The clock is correct now**, set through `tools/x8rtc_swd_board.sh`, and it
  holds across a reboot - so this is no longer blocking anything, and it is
  worth fixing only to make `hwclock -w` work.
- **Where to look:** `rtc_set_date` in the firmware calls `HAL_RTC_SetTime`
  and `HAL_RTC_SetDate` and reports failure through `Error_Handler`, which
  goes to a serial port this carrier does not bring out. Init mode demonstrably
  works from outside, so the candidates are the handle's state after
  initialization and whether `Error_Handler` is being reached at all.
- **The running firmware IS the local source**, matched 2026-11-29: the
  revision `53df799` exists in the checkout, the version string's tag, commit
  and commit-date fields all decompose correctly, there is no `-dirty`
  suffix, the string read out of flash over the debug port agrees with what
  the link reports, and the clock code is identical between that revision and
  the local `HEAD`. So the source read above is the code running, and that
  caveat is closed.
- **Ready when it is wanted:** the toolchain is installed, the firmware
  builds, the flash path needs no Linux downtime, and the vendor image is on
  the board to return to. The current source still does one fixed 256-byte
  exchange, so flashing it will not break the pairing that makes the link
  work.
- **Pass `NAME=STM32H747AII6_CM7` on the make line.** The Makefile defaults it
  with `?=`, and the subsystem this builds under puts the machine's name into
  `NAME`, so the artifacts come out named after the build machine and a step
  looking for the intended name finds nothing.
- **The instrument, if it comes to that,** is a memory buffer the handler
  writes and the debug port reads. Reading registers over the debug port has
  now answered two questions without it, so try that first.

## Stage 1, which is the project's own first milestone

### What the clock-free per-byte cost actually is

**The largest unexplained number on the link, and all that is left of two
sections of superseded arithmetic.** Both the frame-size item and the
"936 microseconds a read costs" budget were deleted on 2026-12-05: every
figure in them was taken at 248 or 256 bytes and 16.67 MHz, before the
word-unit change, and their conclusions are in `MEASURED.md`. What did not
close is the term underneath them.

Fitting time against one-over-clock at a fixed length separates the wire from
everything the clock does not touch. The clock-free term, from the 32 MHz
sweep of 2026-12-05: **1.032 microseconds a byte plus 109.7 microseconds
charged whatever the length.**

- **It is measured on the APPLICATION PROCESSOR**, as `us_per_xfer` - wall
  time divided by transfers. The coprocessor's own cost is `co_thread_us` and
  `co_isr_us` and is not this number. A draft of the retransmission costing
  attributed this term to the coprocessor's frame check and was wrong twice
  over: the check has been table-driven since 2026-12-01, and this is the
  other end's time.
- **Ruled out:** the processor copying bytes, since direct memory access is
  confirmed in use from the interrupt counters at 1.82 completions per
  transfer; and cache maintenance inside the mapping, wrong by two orders of
  magnitude.
- **What it needs:** per-transfer timing on the controller.
  `# CONFIG_FTRACE is not set`, so enable tracing the next time a kernel is
  built rather than as a job of its own.

### Where the reduction boundary goes

The question the throughput arithmetic existed to answer, kept because it is
the project's own milestone and the numbers that used to sit under it are
retired. What is wanted is the margin above the converter's top rate at a
filled exchange, with an error count beside it - the envelope in
`sweep_log.csv` is most of it, and what it still lacks is a run with the
acquisition seam driving real sample blocks rather than filler frames.

### Record the image version in every capture

`tools/linkbench.py` writes the board serial into each capture header and not
the image it was taken on. `MEASURED.md`'s own preamble asks for the opposite:
a measurement without a version is a measurement of nothing in particular.

That is why the 11-23 clock is unknown today. The reading of 10 MHz was taken
the next day on a named factory image, which is probably what the capture ran
on, and "probably" is why the comparison above has to be argued rather than
read off.

- **What it needs:** the firmware version, the image version and the link
  clock, gathered into the header the capture already writes.
- **Cheap, and it compounds** - every capture taken before it lands is one
  that cannot be placed later.

### The second converter board

Off the critical path by design, with its own lead time. Stages 1 and 2 run
against a synthetic source behind the acquisition seam.

## Defects located and not fixed

### The coprocessor loader's revert writes its state before the flash succeeds

**Found 2026-12-01 by using it.** `m7load revert --yes-flash` reported
`** Programming Failed **`, left the coprocessor on the image it was meant to
replace, and **had already rewritten `/var/lib/x8m7`** - so `previous.bin`
became the image that was being reverted away from, and the one it was
supposed to restore stopped being the revert target.

So the safety net failed twice in one call: the program did not take, and the
record of where to go back to was destroyed before anyone knew that.

- **The fix is an ordering one**: write `current.json` and `previous.bin` after
  a successful program and read-back, not before. The read-back already
  exists and already passes or fails correctly; only the state write is in
  the wrong place.
- **Recovery, which worked first time**: stage and flash the wanted image
  explicitly rather than relying on `revert`. It verified and gated.
- `failed.json` was untouched and still held the earlier bad image, so the
  digest refusal is not implicated.
- Why the program failed at all is NOT established - the same openocd path
  had flashed four times already that evening and worked immediately
  afterwards. One `Warn : stm32h7x.cpu0: external resume detected` appeared
  in the failing run and not in the others, which is a thread to pull before
  assuming it was transient.

### The pulse and analog peripherals' opcode check

`pwm` and `adc` share the wait-then-check shape that was fixed in the clock,
the input expander and the coprocessor's own peripheral. They are left alone on
purpose: **neither checks an opcode at all**, so there is nothing to
discriminate and a stale reply carries the same kind of answer, one sample old
at worst.

Distinct from the error-value defect patch 0006 fixed in the same two files,
and the reason for leaving this one alone does not extend to that one: **not
checking an opcode makes a stale reply harmless; not checking the error value
made a missing reply invisible.**

Recorded so the shape is not rediscovered and mistaken for an oversight. If
either ever grows a second request type, it acquires the defect at that
moment.

### Why the link wedged after a dump-on run, which did not reproduce

The link timed out on every read immediately after about 340 continuous
exchanges with `pkt_debug` set, and `x8h7-resync` brought it back in one
attempt. A later attempt of 600 exchanges in blocks of 100 left it healthy
throughout, so **the mechanism is not established** and the dump may not be
the cause at all.

- **Worth knowing anyway:** a diagnostic session should expect to need a
  resync after it, and that is a second reason `pkt_debug` defaults to off.
- **If it is chased:** the difference between the two runs was continuous
  against interrupted, so try one long block first.
- **Not worth chasing before** the persistent store above, which would say
  what the driver logged while it happened.
- **A candidate it did not have until 2026-12-05, from the wedge work.** The
  symptom - every read timing out while the far end looked healthy, cleared by
  a resync - is what a frozen exchange with chip select asserted looks like
  from the host. That state had no bound before 0.1.10 and needed a reflash
  when it was reached deliberately at 65536 bytes. `stall_stranded` now counts
  it, so a repeat of the dump-on run would say whether this is the same thing
  instead of leaving the mechanism unestablished. **Re-read before deleting.**

### Tidying on the board

**Closed 2026-12-01 by the reflash, not by tidying.** The superseded modules
from two earlier builds went with the eMMC, and the state bundle has been
re-captured from the rebuilt configuration.

What the reflash left in its place is a different item, and it is done: the
board's configuration is four to thirteen files that live nowhere in the
image, so every reflash destroys them. `tools/x8state.py` is the way back and
it could not have been, on two counts fixed the same day - the elevation
prompt was inside every captured file, and restore skipped exactly the files
the repository could have supplied. Both are in `MEASURED.md`. **Every bundle
captured before that date is unusable and the date is the only way to tell**,
because the hash was computed over the corrupted bytes and `verify` reports
those bundles intact.

## Blocked on something outside this project

### Sleeping

The deep state is refused by the secure firmware with `PSCI_RET_DENIED`; the
light state resets the board. The wake-source change in the driver is correct
and has nothing to demonstrate until one of those changes.

- the deep state's refusal is the firmware's decision, not Linux's
- the light state's reset needs the persistent store above before it is worth
  another attempt

### The coprocessor's own console

Not brought out on this carrier. Wanted for firmware work, and the memory
buffer instrument above is the way around it.

## The transport says what it is, on hardware — what is left of it

**Built and installed 2026-12-02.** The channel runs on the board, both
halves, and the four bench checks written here are done. The design reasoning
is in `docs/PROTOCOL.md` and the session's figures are in `MEASURED.md`; what
stays here is what has not been seen to work.

Settled on hardware, so no longer open:

- **The boot counter survives a reset and continues.** `epoch_valid 1` across
  a debug-port reset with no flash written. The storage objection is closed.
  The `ramoops` entry above - that nothing in memory survives a reset here -
  is about the application processor's own memory, and was never true of the
  coprocessor's backup domain.
- **The driver half installs alone.** With firmware that predates the channel,
  `proto_packages 0` and the link unaffected.
- **A flash advances the counter by two**, because `m7load.py flash` runs
  OpenOCD twice and the read-back pass also ends in `reset run`. Worth knowing
  before reading an epoch as a count of resets.
- **The length-disagreement warning fires and names both numbers.** It fired
  on its own, against a false `exchange_now 0`, which is how the two defects
  below were found.

### Still not exercised

- **`rate_bps` has never appeared in a package.** It needs 4096 payload bytes
  through the frame layer and the install session put about 40 across.
  `tools/linkbench.py` cannot drive it: it times the bridged converter, which
  this firmware does not serve. Do it with the bandwidth sweep below, which is
  owed anyway, and the thing to watch is that the first package carrying a
  rate goes out unasked - that is the new content-change rule working for a
  field other than the one it was written for.
- **A real length mismatch.** The warning has been seen to fire, but against a
  value the coprocessor should not have sent rather than against a genuine
  disagreement. Set `exchange_bytes` to something the coprocessor is not
  clocking and confirm it still names both.
- **A power cycle.** The honest expectation is that the count does NOT survive
  one, because the backup supply pin is not wired to a cell on this carrier.
  Confirming that is worth a minute at the bench, since it is the limit the
  header claims.

### The deploy script reports failure on an install that worked

`kernel/deploy_x8h7_modules.py` installed, reloaded and left the board
correct, then exited 1 with a traceback from a 600 second channel timeout.
`board.sudo()` reads to end of file, so the host sees nothing until the remote
script exits and a slow install is indistinguishable at the host from a wedged
one. Two consequences:

- **Its failure is not evidence that the install failed.** Check the digests
  on disk and the loaded module's parameters before undoing anything. That is
  what was done here, and the install had completed.
- **The fix is to stream rather than to raise the limit.** A larger timeout
  moves the number without telling the operator anything during the wait. The
  remote script already prints a line per step; nothing reads them until the
  end.

### Found while building this, and not fixed

The vendor's flow-control pin acquisition tests an error pointer by casting
it to `int`:

    spidev->flow_ctrl_gpio = devm_gpiod_get_optional(...);
    if ((int)spidev->flow_ctrl_gpio < 0)

This is a 64-bit kernel, so the cast throws away the top half of the pointer,
and the compile says so twice - `cast from pointer to integer of different
size`, at the test and at the return. It happens to work, because an error
pointer's low 32 bits are still a small negative number, and it is wrong for
a reason that has nothing to do with the values it happens to meet. The cure
is `IS_ERR` and `PTR_ERR`, which is what the rest of the kernel uses. Vendor
code, not ours - patch 0015 added only the two log lines beside it - so it is
a patch of its own rather than a change folded into something else.

## Stop polling the flow-control line

All that is left of the flow-control section, deleted 2026-12-05 because its
own heading said the bound was fixed in driver patch 0019 and the fix was a
deletion. The line is a general-purpose input, so an edge trigger and a wait
queue would make the wake-up exact and cost nothing while waiting. The polling
loop is correct and wakes every 5 microseconds to read a memory-mapped
register. **An efficiency item, not a correctness one.**

## The receive buffer depth, which is now the only way an exchange can be lost

**Structural, not scheduled.** With the fail-open gone, the remaining path to
a drop is the one back pressure cannot close: **the line cannot retract an
exchange the controller has already begun.** The coprocessor asserts it at
completion, which is the earliest it can know, and the controller may already
be clocking the next one.

Two receive buffers and a one-deep handoff mean the exchange thread can be at
most ONE exchange behind. If a second completes before the thread takes the
first, the handoff is overwritten and that payload is never parsed - which is
exactly what `rx_dropped` counts.

What closes it is depth: a small ring, so that *being filled*, *completed and
unclaimed* and *being parsed* are never the same memory, with the line
asserted while there is no free slot for the **next** completion rather than
when the slot becomes non-empty. Back pressure then leads by one exchange,
which is what it has to do to stop something already in flight.

**And `rx_dropped` cannot currently prove its own invariant.** Its declaration
says so: the thread's clear races the interrupt's set, so "a drop at that
instant may be missed. It is read to find out whether drops happen at all."
A zero from it is not evidence of no loss. The detector that cannot miss is
already there and is a cross-check rather than a counter - **`exchanges`
against `thread_iters`**, every exchange being serviced exactly once, so a
persistent gap is the loss. Both read 148 after the hold test above.

## Still open, unchanged

- **512 bytes at 32 MHz is decided by code layout, and that is the live
  defect on this link.** Measured 2026-12-05: two firmware images whose only
  difference is whether two diagnostic counters increment on every poll or
  once on the crossing - a change in the idle thread that cannot touch the
  arming path - measure **0.017% to 0.038%** and **0.813% to 1.215%** of
  checks bad at a 12.5 MHz bus. Each is reproducible, the clean one re-flashed
  and re-measured with the dirty one in between. So the timing margin there is
  thin enough that instruction-cache placement moves the underrun rate
  thirtyfold.
  - **The signature** is one event in three counters - a transmit underrun, a
    short exchange and a check error, agreeing within a percent - with
    `stall_frozen` and `stall_stranded` flat, so it is the arming and not the
    recovery.
  - **Why this length:** 128 words is two controller queue loads, the
    shortest exchange with a refill pause in the middle of it.
  - **What not to do:** measure a candidate fix on one image and believe it
    because the number improved. That was done here and the control refuted
    it. The full account is in `MEASURED.md`.
- **`DWT_LSUCNT` is wanted again, for a different reason than it was
  retired.** The single-cell TIMING peak it was first asked for is gone,
  closed 2026-12-05 against the `burst` column, and that closure stands. A
  layout-sensitive load-store stall is what the same counter measures, so the
  item above is what justifies building it now - and it should be built as a
  bracketed reading over a short fixed region, because the counter is 8 bits
  and wraps in 256 stall cycles.
- **Driver patch 0017 is installed and untested.** `ui_rx_dropped` reads
  zero, which proves only that nothing overflowed: the coprocessor still
  builds replies into an 8 KB queue and emits subframes of at most 1020
  bytes, so nothing has pushed the Linux receive side hard enough to
  exercise either the queue or the partial-read fix.
- **36 `rx_dropped` in 19281 exchanges** at a 60 MHz core with payload
  scaling on. Expected to fall at a higher core clock; worth confirming
  rather than assuming.

## Decisions taken, costed, and deliberately not built

Not work remaining, and here only as a pointer so it is not recosted from
scratch. Under the rule at the top of this file, the reasoning lives beside
what it explains rather than in the list of what is left.

- **Frame-level retransmission:** `docs/retransmission.md`. Costed
  2026-12-05 at 265 fallback exchanges to recover one ceiling exchange, and
  rejected.
