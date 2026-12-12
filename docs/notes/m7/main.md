# Notes on `m7/src/main.c`

Design reasoning and history moved out of the source's comments. The source keeps what each piece does and the constraint that keeps it correct; each heading here is the name a comment in the source cites.

**These notes cover `verbs.c` too.** On 2026-12-09 the verb handlers, their
numbers and `verb_rows` moved from `main.c` into `verbs.c`, and `verbs.h`
holds what the two share: the verb table `main.c` routes through, and the
counters and status fields `main.c` keeps for the verbs to report. Verbs are
reached through the table, so no call crosses the cut, and no function in
the image changed size.

## What this image replaces, and what is tested

**What this replaces, and what that costs.** The vendor's firmware on this core
presents the coprocessor's peripherals to Linux as kernel devices: an
analog-to-digital converter in the industrial input/output tree, a
general-purpose input/output chip, two controller-area-network interfaces, a
real-time clock, a serial port. Flashing this image removes all of them.
Running `cat` on an industrial input/output channel afterwards returns an
error, and the kernel modules stay loaded with nothing answering them.

**Two peripherals are served anyway, for different reasons.**

- 0x09, the firmware identity. The vendor's own flashing script reads the
  version string through it to decide whether to reflash, so dropping it would
  make that script reflash on every boot. A few lines keeps the vendor's
  update path working.
- 0x0A, the generic byte pipe. This is the one our own protocol rides, and it
  already exists as a character device on the Linux side. The plan of needing
  no kernel work did not hold; kernel/x8h7_host/ is the host driver.

**The layers below are all tested elsewhere.** tests/linkframe runs five selftests
on a simulated Cortex-M: the superframe protocol, the inner frames, the verb
table, the identity report and the acquisition seam. What is **not** tested
anywhere is the part this file cannot fake - the bus itself.

**The bus is the untested piece, and it is isolated below.** The application
processor is the bus master and starts every exchange; this core answers.
Serial peripheral interface 3 in slave mode, direct memory access both
directions, with an interrupt line raised to ask for an exchange. Pins come
from the board definition. Nothing in this file guesses at them.

(The bridged peripherals 0x01 to 0x07 are answered again since 0.2.0; see
"Version history" below.)

## Version history

The comments that stood above `FW_VERSION`, one per version step, in the
order they were written.

### 0.1.1

0.1.1 since 2026-12-02, when the receive path gained depth.

**Why it moved here and not before.** Every change up to this point was to a link
that had never answered anyone but this bench, so one version covered the
whole of bring-up. This one changes what the **other end** can observe: `wire`
reports fields that did not exist, `flow_holdoff` stops firing once per
exchange and starts firing only under load, and an exchange is held off rather
than taken in and discarded. A capture from before and one from after are not
comparable, and the version is what says so.

`docs/MEASURED.md` carries captures that read 0.1.0 and they stay that way:
each records what the board said on the day, which is the only thing a
measurement is good for.

### 0.1.3

0.1.3, the same day and the third version in it, because each one changes
what the other end sees.

- 0.1.1: both directions given depth; the duplicate send replaced by an empty
  superframe; the sized return path added.
- 0.1.2: a parked receive engine holds the controller off, so a park is not a
  window in which this side is simply deaf.
- 0.1.3: a length **rise** waits for both rings to be idle, not just the incoming
  one. Without this a rise applied while a reply sat in the outgoing ring, the
  arena was then not re-divided, and the engines were armed for more bytes
  than a slot holds - which reached the controller as a check field of 0000
  and refused every exchange length above the fallback at the 120 MHz rung.

**Captures are not comparable across these.** 0.1.1 and 0.1.2 could not establish
a length above 256 at low core clocks, so any table from them covers one
length; and `flow_holdoff` counts differently in each.

### 0.1.6

0.1.6: the fallback became **one** state, and the boot state became that same
state.

Up to 0.1.5 this end booted at 1024 bytes and retreated to 256, and the
controller's half agreed with both numbers - so the cross-tree checker
reported agreement while the link had two meeting points. A reset brought
this end up where the other end was not, and the result clocked nothing,
failed no check, resynced never and answered no verb.

A capture from 0.1.5 and one from 0.1.6 are not comparable at the fallback,
because the fallback is a different length: 256 bytes is now also the boot
length, so a table's first point is taken at a length 0.1.5 never booted
into. The clock is part of the state now as well - the controller returns the
rate along with the length on a revert - so a run that reverted under 0.1.5
carried on at whatever rate was set and a run that reverts under 0.1.6
carries on at 12.5 MHz.

`tools/linkpair.py` asserts both halves of that state against the driver tree
and `tools/m7load.py` refuses to flash while they disagree, so this version
cannot reach a board paired with a driver that retreats elsewhere.

**What this number is not.** The standing rule reserved the next bump for the
image that carries the link at the slow core clocks, and 0.1.5 is the image
that did that: its sweep carried all nine lengths to 65532 bytes at the
32 MHz rung. 0.1.6 is a recovery change and nothing in its measured
throughput differs - the wire table matches 0.1.5 to the third decimal at
most cells, which is the expected result for a change that only decides where
the two ends land after a reset, a reboot or a revert. It takes a number
because captures either side of it are not comparable: the first point of any
table is now taken at a different length.

The compile-time assertions beside `LL_SPI_SetDataWidth` and
`LL_SPI_SetCRCWidth` in x8h7_slave.c arrived after the first 0.1.6 image was
flashed and change no behavior, so they do **not** take a number. Two images
therefore report 0.1.6 and are told apart by their digest, which is what
every sweep row and the trial-and-confirm path already record.

### 0.1.7

0.1.7: the exchange is counted in **words** and the check field sits in the last
word **inside** the transferred length.

**This number is not optional**, and that is the difference between it and the
assertions above that took no number. A 0.1.6 image and a 0.1.7 image cannot
talk to each other at all: the word width changed from 8 bits to 32, the
check field moved from two bytes past the length to the last four inside it,
and the polynomial changed with it. Paired the wrong way round the link
clocks a different number of bytes than the other end expects and nothing
recovers that, because reverting sends each end to a fallback the other no
longer agrees about. Two images that cannot be paired must not report the
same version, whatever a digest could tell apart afterwards.

What it buys. The transferred length is a whole number of 32-word bursts, so
the controller's memory-access engine serves every length in the table at its
largest burst - 128 bytes, where the old arrangement reached 6 at 256 bytes
and 2 at 512 because a length two more than a multiple of four factorizes
badly. And the ceiling becomes 65536 rather than 65532, a power of two,
because the length no longer has to leave room outside itself.

No capture from before it is comparable, and this is a wider break than
0.1.6's. Every row in sweep_log.csv and all five measured_<N>MHz.md files
were taken at a burst of 2, 6, 17, 25, 27, 29 or 31 bytes and at a wire
length two bytes longer than the exchange, so they measure the burst accident
as much as the rung. The old file is kept beside the new one rather than
appended to - the row has three more columns now, so the writer refuses the
old header anyway.

**What this number still is not.** The standing rule reserves a bump for the
image that carries the link at the slow core clocks. This is not that image:
24 MHz and below are unswept and 32 MHz is unsorted. It takes a number for
the pairing reason above and for no other.

### 0.1.8

0.1.8: **The reserved bump.** This is the image that carries the link at the slow
core clocks, which 0.1.5 through 0.1.7 each declined to claim.

The criterion, and what met it. Every rung from 480 MHz down to 32 MHz
establishes all nine exchange lengths, 256 bytes to 65536. 480, 240, 120 and
64 MHz each take the full 54 points - nine lengths by six bus clocks - with
**Zero** bad check fields: 67198, 64271, 55053 and 45085 exchanges checked.
32 MHz establishes all nine too and took 50 of the 54 points, losing four at
1024 bytes alone, with 9 bad of 28095. It was recorded as unsorted when 0.1.7
took its number and is sorted now.

**The point count is not reproducible below** 64 MHz and the figures above are
one sweep rather than a constant. 32 MHz has returned 54 points and 50;
24 MHz has returned 29, 33, 34, 35 and 40. The four fast rungs return 54
every time. A rung at the edge is a range, and `sweep_log.csv` holds the
sample these numbers come from.

Below 32 MHz the envelope is mapped rather than blank: 24 MHz took 33 points
with 41% of its checks bad, 16 MHz and 8 MHz reach the fallback alone and
fail 80% and 91% of it, and 4 MHz answers no verb at all - zero transfers,
with the controller correctly parked at the fallback. `sweep_log.csv` and the
eight measured_<N>MHz.md files are that measurement, every row taken on this
version.

**What changed to earn it**, and none of it is on the wire:

- the stall classifier no longer reads the controller's mid-exchange queue
  refill as a stopped exchange. It was re-arming into a live transfer, which
  disables the engines, and that is why 256 bytes - one controller queue
  load, clocked with no pause - was the only length that worked. Chip select
  tells a pause from an abandonment.
- the builder refuses a length too short to hold a header and a check word,
  which is the startup call made one line before the transport is
  initialized. The 16-bit types had been containing that underflow by
  wrapping it to a plausible number.
- the byte-valued exchange length is 32 bits, so 65536 is expressible and the
  ceiling is reachable.
- `spi_ovr`, `spi_udr`, `stall_paused` and `build_unsized` are published,
  because the counter that named the first of these faults was being
  incremented and read by nothing.

**So this is not a pairing bump**, unlike 0.1.7's. The wire format, the word
width, the check field's width, position and polynomial and the fallback are
all unchanged, so a 0.1.7 driver pairing and a 0.1.8 image talk to each other
correctly - they differ in which lengths they can be commanded to, not in how
they clock any one of them. It takes a number because the standing rule
reserved one for this result.

**And it resets the length gate**, which is the point of keying that gate on the
version rather than the digest. `length_gate.csv` has no pass for 0.1.8 until
`tools/linklen.py` records one, and `tools/linktable.py` refuses to sweep
without it - so the length axis is proven again on this code before any
performance figure taken from it is believed.

**What it shipped with** is the wedge below, which 0.1.9 closes.

### 0.1.9

0.1.9: **The wedge that needed a reflash.**

0.1.8's chip-select test left a paused exchange alone for as long as the
pause lasted, with **no bound.** That is right while the controller refills its
queue and wrong for one state: the two ends armed at different lengths, where
no completion arrives to arm the next exchange and nothing else arms the
engine. Returning from 65536 bytes to the fallback the link wedged there, and
the only cure was a person reflashing the part.

**It is a race, not a clock.** An earlier draft of this block said the fault was
core-clock dependent and that the fast rung lost. It is not: 480 MHz failed
that return 3 times in 4, 240 MHz 1 in 1, 120 MHz passed 2 of 2, 64 MHz
failed one and passed two, and every rung below passed every time. The clock
shifts the odds and does not decide the outcome. The counted table is in
docs/**measured**.md; the story it replaced was built from two failures in a row
at one rung.

**The fix is that the bound is progress rather than time.** A refill pause ends
by itself, so the question is not how long chip select has been asserted but
whether the outstanding-frame count has moved since the last poll - and those
polls are 50 milliseconds apart where a refill is microseconds. A count
frozen across consecutive polls has stopped whatever the chip-select level
says, so the level no longer decides anything and is kept as a counter. A
pause the controller will end is still waited out without a bound, which is
the property that must not be lost.

**And the verdict is one per run, not one per poll**, which is where the
withdrawn attempt went wrong rather than in its bound. That version called
`x8h7x_note_stopped` on every firing; it spends a settling-window credit, the
frozen condition recurs every poll for as long as the controller has not
followed a change, and all 256 credits went in one switch - 261 were counted
- so the length reverted before the controller could follow and 65536 bytes
stopped establishing 3 attempts out of 3. Here a stop re-arms and asks for a
clock, and the length is only abandoned once a run of recoveries has produced
no valid exchange.

**And it cannot need a reflash again.** If no length this end chooses restores
exchanges within about thirty seconds, the part restarts with a reason in a
register the reset does not clear, and `whoami` reports it. A wedge now
explains itself after the fact instead of being rediscovered as a dead link.
See BOOTEPOCH_REASON_WEDGE.

`stall_frozen` and `stall_giveup` are published for the same reason the 0.1.8
counters were: the first climbing alone is the repair working, both climbing
is a length the other end is not following to.

**Not a pairing bump**, for the same reasons 0.1.8 was not. The wire format, the
word width, the check field and the fallback are untouched - this changes
only when this end gives up on an exchange that has stopped. It takes a
number because the length gate is keyed on the version, and a code change
left at 0.1.8 would be swept on 0.1.8's attestation: `tools/linktable.py`
accepts a pass recorded against another **build** of the same version, which is
right for a rung series differing by a clock divider and wrong for this.

**What** 0.1.9 **got wrong**, found by sweeping it: see 0.1.10 below.

### 0.1.10

0.1.10: **The wedge fix, without the data it cost.**

0.1.9 closed the wedge and broke the data. It read the chip-select level and
let it decide **nothing**, treating a count frozen across consecutive polls as
stopped whether or not the controller still held the transfer. Swept at
32 MHz that produced 533 short exchanges, 544 transmit underruns and 535
check errors - one event counted three ways, this side re-arming under a live
transfer, which `dma_reload` does by disabling the stream.

512 **bytes carried it worst**, which is the length that would: 128 words is two
controller queue loads, so it has exactly one refill pause and that pause
sits in the middle of a short exchange. Measured against 0.1.8 point for
point at the same rung:

```
512 bytes, 16.7 MHz    0.000% of checks bad on 0.1.8    1.405% on 0.1.9
512 bytes, 12.5 MHz    0.000%                           0.544%
```

0.1.8 drove about 1500 checks at each of those points, where a 1.4% rate
predicts twenty errors, so its zeros were a measurement and not a gap. The
regression is real and it is this side's doing.

**The correction is that the level chooses the bound and not the verdict.** Chip
select asserted means cutting the exchange cuts a live one, so that case
waits 200 polls - about ten seconds, three orders of magnitude past any queue
refill and past the 400 milliseconds that broke 0.1.9. Released means
nothing is in flight, so 8 polls is enough and recovery is free. Neither end
of that is a guess: both come from the two measurements above.

**And the escalations are counted in polls**, not in recoveries, because those
two bounds differ by twenty-five times and a limit in recoveries would have
meant twenty seconds down one path and eight minutes down the other.

`stall_stranded` is published alongside `stall_frozen`, because it is the
count of the only case that can still cost an exchange - and it is what would
have shown 0.1.9's regression as it happened rather than a sweep later.

**What** 0.1.10 **still cost**, found by sweeping it: see 0.1.11 below.

### 0.1.11

0.1.11: **Two stores out of the arming window.**

0.1.9 and 0.1.10 both lost data at 512 bytes and the stall logic was not the
reason. Measured at a 32 MHz core and a 12.5 MHz bus, five runs each in the
**Same** 1.5-second window 0.1.8 used:

```
0.1.8     0 bad checks of 1454
0.1.10    4, 10, 16, 35 and 47 of about 1400 - 0.28% to 3.29%
```

So it was not the longer window exposing something old, which was the first
explanation and had to be tested before anything else: the same window gives
0.1.8 a clean cell and 0.1.10 a dirty one. And `stall_frozen` and
`stall_stranded` stayed **flat** across all five of the long runs, so the verdict
never fired - the cost was in the arming, not the recovery.

**The first explanation was wrong and is kept because the refutation is the
result.** 0.1.10 cleared two stall-path statics inside `arm_exchange`, between
the transfer size and the enable, on cache lines that nothing else touches
between polls 50 milliseconds apart - so two cold line fills inside the one
window that function says must not be widened. Removing them measured 0.000%
to 0.038% where 0.1.10 measured 0.94% to 2.85%, which looked conclusive.

**It was not.** A second build with those stores still removed, differing **only** in
whether two diagnostic counters increment on every poll past the limit or
once on the crossing - a change in the idle thread that cannot touch the
arming path at all - measured 0.81% to 1.22%. Each image is reproducible: the
clean one was re-flashed after the dirty one and came back clean.

```
image 5ae2cd02   stores removed                      0.017 - 0.038%
image 978331c5   and the counters moved into an if   0.813 - 1.215%
```

**So the real finding is that** 512 **bytes at this rung is decided by code layout.**
The timing margin is thin enough that where the compiler puts the hot path -
instruction cache lines, branch alignment - moves the underrun rate by thirty
times. Both of this file's causal stories for 512 are therefore suspect, and
the one for 0.1.9 survives only because it had counter evidence of its own:
533 short exchanges with `stall_frozen` actually firing.

**What** 0.1.11 **is, then.** Two changes that are right by inspection and neither of
which is claimed to fix 512: the stores are out of the arming window, because
cold-line stores do not belong in a window that races the controller's
falling edge; and the frozen counters increment once per crossing, because
counting every poll past the limit made them report 296 where 24 short
exchanges had happened - the `flow_us` defect again, a loop count wearing
another unit.

**512 **bytes at** 32 MHz **is not** FIXED**, and the cause is in doubt rather than
located. Two suspects have been raised and both are now measured out:

- **The arming**, exonerated by its own instrument - 1319 cycles mean against
  1434 maximum over 116000 armings, so no tail, and a sporadic failure needs
  one.
- **The stall path**, exonerated under load: across a 30-second 512-byte run
  `exchanges` rose 29464 and `stalls` rose 80. Its misfire - declaring a stop
  on every poll - is an **idle**-link effect, so a claim that spurious re-arms
  carry this link was wrong and is withdrawn here.

What is left is that the two regimes track the **image**, reproducibly, with no
mechanism yet connecting layout to an underrun. Measure it again on one image
across lengths with `tools/linkcell.py`, never between images.

#### The version is parked at 0.1.11 until 512 bytes at 32 MHz is sorted

Decided 2026-12-05. Images under this number will differ - the instrument
below arrived after the first of them - and they are told apart by hash,
which `m7load.py` records and `length_gate.csv` stores beside every pass. The
number stops moving because a version is worth something only when it names
an outcome, and the outcome being worked toward has not happened.

**What this costs, and it is accepted rather than overlooked:** the length gate
is keyed on the **version**, and `tools/linktable.py` accepts a pass recorded
against another **build** of the same version with only a printed note. So while
this is parked, a sweep can run on the strength of a gate pass taken from a
different 0.1.11 image. That is the right trade for a number that would
otherwise move three times in an afternoon, and it is why the note printed in
that case names the attested image's digest.

`X8H7_DWT_LSU` in x8h7_slave_priv.h is the instrument, and the core's own
`DWT_LSUCNT` is what it reads: a layout-sensitive load-store stall is
precisely what that counter measures, which revives it for a different
reason than the timing peak it was first asked for and then retired.

### 0.1.12: the park ends, on a baseline rather than on that outcome

Decided 2026-12-07. Image `f2651ee8`, a 0.1.11 build, swept clean at every
point at 480, 240, 120 and 32 MHz, and carried 24 and 16 MHz only partway.
Tag `v0.1.11` marks the commit holding that sweep, and the source there is
what that image was built from. 0.1.12 starts with the loop multiplier
joining the runtime clock sequence, so 64 and 4 MHz can be commanded.
Because the length gate is keyed on the version, a pass recorded against any
0.1.11 image does not admit a sweep of this one.

### 0.2.0: the bridged peripherals answer again, and the M4 is reachable

2026-12-08. The criterion this version marks: identifiers 0x01 to 0x07 are
answered - converter, pulse outputs, both CAN controllers, the serial port,
the clock and the pin expander - so Linux gets its devices back, and the
eight analog inputs replace the synthetic source as what `block` returns.
Verbs 0x80 to 0xBF are carried to the Cortex-M4. A minor rather than a patch
step because the host sees a different device set, not a fix.

### 0.2.1: the bridged peripherals are exercised end to end

2026-12-08, the number chosen by the project's owner. What it carries over
0.2.0: pulse-width capture served and outputs re-timed across core clock
changes; the serial port's status message (opcode 0x02), which lets the host
keep a transmit window so a write of any size arrives whole; and the
peripherals checked through Linux against outside sources - two analog inputs
against a source-measure unit, pin levels and edges, frames on a bus with a
second CAN node, serial loopback at the line rate, and the clock alarm. Host
driver patches 0028 to 0030 go with it. docs/**measured**.md holds every figure.

### 0.2.2: a count on every outgoing buffer

2026-12-09, the number chosen by the project's owner. Every superframe this
side sends with anything in it now starts with the frame stamp (peripheral
0x0B, opcode 0x22): the boot epoch's low byte and a frame number that
advances once per buffer built. A short exchange re-arms a slot without
rebuilding it, so a re-sent frame keeps its number, and the host drops it
instead of delivering its bytes twice. The other end can observe this: every
non-empty frame is six bytes longer, and a host carrying the matching check
counts `rx_stamped`, `rx_repeats` and `rx_seq_gaps`. docs/**protocol**.md,
"The frame stamp", has the rules. The M4 image did not change and stays
at 0.2.1.

### 0.2.3: the stock driver's format first

2026-12-09, after path 2 passed on the vendor's stock image. The
coprocessor now boots in the stock driver's wire format (8-bit words, no
check field, 256 bytes) and moves to this project's format only when it
sees this project's driver, by hunting after eight invalid exchanges.
The other end can observe this: the vendor's driver gets answers where
0.2.2 and earlier gave none, this project's driver sees nine discarded
exchanges at boot, and `stats` reports `link_format`, `to_stock`,
`to_project`, `format_programmed`, `stock_invalid` and `hunt_solicits`.
docs/STOCK_STARTUP.md has the design. The M4 image did not change and
stays at 0.2.1.

### 0.2.4: reply tags, a clock status, and a watchdog

2026-12-11. The other end can observe three changes:

- **The reply tag.** A host that announces it tags each request, and the
  coprocessor echoes the tag in the reply, so a reply that arrives after
  its caller gave up is refused instead of answering the next call.
  `whoami` reports `reply_tag 1`. docs/PROTOCOL.md, "The reply tag".
- **The clock status.** A tagged clock write is answered with one status
  byte (ok, not ready, timeout, bad size, bad value), and a tagged clock
  read that cannot be answered gets the same byte in place of the date.
  `whoami` reports `rtc_ack 1`. docs/PROTOCOL.md, "Clock status".
- **An independent watchdog**, fed only while the bus thread and the
  peripheral thread both make progress, and a `wdhang` test verb that stops
  one of them to prove it fires. docs/notes/m7/wdog.md.

Who may send a verb is now written down: docs/PROTOCOL.md, "Who may send a
verb". The M4 moves to 0.2.4 with it. It was brought to 0.2.3 earlier the
same day, having been missed at 0.2.2 and 0.2.3, and since then its only
change is a build-time check that its inter-core buffer holds the largest
frame.

### 0.2.5: bench verbs as a build option

2026-12-11. A release for the host modules' 0.2.5; both cores move with
them. With the default build the other end observes nothing new. The same
verbs answer as in 0.2.4, and only the order of their rows in the table
changed. What changed is how the image can be built:

- **`CONFIG_X8_BENCH_VERBS`** (`m7/Kconfig`), on by default in 0.2.5. Off,
  it leaves `crcpol`, `flowhold`, `txfill` and `wdhang` out, and `clk`
  reports without changing the rate. docs/PROTOCOL.md, "Who may send a
  verb". The default became off after the 0.2.5 release, so a fresh
  clone builds the safe form and a bench image opts in.
- **Verb numbers and stream kind bytes are checked at compile time**, so a
  duplicate stops the build.
- **The slow-path source is registered in `m7/src/tenant.c`** as
  `tenant_acq`, not named in `acq_loop`.

The M4's only change is a build-time check that its verb numbers fall in
its routed range.

## The sized return path

**The sized return path** (`V_TXFILL`), which is a measuring instrument and
nothing else.

**Why the link cannot be measured without it.** One exchange carries both
directions at once, and everything this firmware sends unprompted is tiny: a
status package of a few dozen bytes, and verb replies, each of which is an
answer to a question the other end asked. So every throughput figure this
project has ever taken filled the controller-to-coprocessor direction and
left the return direction nearly empty - which on a full-duplex exchange is
not a smaller measurement, it is a different one. A link that is
wire-limited and a link that is limited by whichever side's consumer
saturates first look identical until both directions carry payload.

**What it sends:** a continuous counting pattern on the byte pipe, so many
payload bytes per exchange, until it is told zero.

**A counter and not a constant**, because the pattern has to be checkable. A
block of one repeated byte proves bytes arrived; a counter that steps by one
and never restarts proves they arrived **once, in order** and **without repetition.**
That is the only instrument that would have caught what this transport was
doing until today: re-arming a slot whose contents had already gone out, so
the far end was handed the same subframes twice. Against a counter a
duplicate is a step backwards and a loss is a jump.

**It cannot wedge the link**, unlike the flow-control hold: it adds payload to
exchanges that are happening anyway. If nothing reads the byte pipe the
controller's own queue fills and its driver counts the overflow, which is
that end's business and is reported there.

## The arming-cost verb

`V_DWT`: the arming's cost in core cycles and in load-store stall cycles,
which is the instrument for the 512-byte underruns at a 32 MHz core, and the
magnitude of the short exchanges those underruns turn out to be. Its own verb
rather than more lines in `wire`, because that reply is one frame and refused
whole when it does not fit: **Measured** at 973 bytes of a 1016-byte cap on
2026-12-05, so 43 bytes are left and five more lines there would have stopped
the verb answering. See `verb_dwt`.

The figure in this comment was 133 bytes until it was measured off the wire,
and the one beside `spi_ovr` in `verb_wire` said 883 bytes with about 130
left. Both were taken when they were written and neither was retaken as the
counters grew digits, which is the whole mechanism this margin exists to
guard against.

## The clock verb

`V_CLK`: command the core clock, and report what the part is actually running
at.

**Its own verb because it is the provenance of every other figure**, not because
`wire` had no room. Once one image can run at any rung, the rung a
measurement was taken at stops being a property of the build and becomes
something the firmware has to say - `tools/rungs.py` already compares the
clock an image reports against the clock it was asked for, and that check
changes from a safety net into the only record of which rung a row belongs
to. A reader of `sweep_log.csv` needs that figure to come from one place.

**With no argument it changes nothing** and reports. That is the form to use when
recording conditions, so taking the reading cannot perturb the rate it is
reading.

**The argument is megahertz and** `x8h7_coreclock_set` **takes hertz**, which is the
mistake `verb_exch` made with bytes and words and paid for on hardware on
2026-12-04. The conversion is done once, at the call, with both quantities
named for their unit.

## Framer buffers in tightly-coupled memory

**The framer's buffers live in the tightly-coupled memory.**

This core's default RAM is the 512 KB AXI static memory in the D1 domain -
see `zephyr,sram` in the board's device tree - which reaches the rest of the
chip through the bus matrix and is therefore shared with every other master
on it. The one that matters here is the memory-access engine streaming an
exchange into `rx_buf` while this code is parsing the previous one.

The data tightly-coupled memory is 128 KB at 0x20000000 on a bus private to
the core, 64 bits wide and **zero wait state** at any core frequency. No other
master can reach it, so no other master can contend for it. That is the
whole reason to put these three here.

**Which buffers may move, and which may not.** The engine cannot address the
tightly-coupled memories at all - the link is served by `dma1` through
`dmamux1`, a bus-matrix master with no path to them - so `rx_buf` and
`tx_buf` must stay in the AXI memory or the transfer does not merely slow
down, it fails. They also would not fit: each pair is 128 KB, the whole of
this region. These three are 1 KB each, are named by no engine channel, and
are only ever read and written by this core:

- `g_rx_buf`: the framer copies arriving bytes into it, then re-reads them to
  find frames and to walk the check field
- `g_tx_buf`: verb replies are built in it
- `g_out`: replies wait in it until an exchange can carry them, and are
  copied from it into the outgoing buffer

**So the copy still crosses the bus, once, linearly** - which is the access a
cache line fill serves best - and everything after it runs against memory
nothing else touches: the per-byte parse checks and the check-field walk,
which the brackets put at 88% of a pass.

### And it bought nothing measurable. The move was made to test a theory and the theory was wrong.

It was done to find out whether the frame layer's cost was being stalled by
the memory-access engine streaming an exchange on the same bus. The frame
layer's nanoseconds per byte, 16384-byte exchanges on a 60 MHz core, before
and after the move:

```
link MHz    6.25   8.33   10.0    12.5   16.67   25.0
AXI         2963   1148   1670   14242    2520   1773
this        3133   1156   1663   20354    2657   1775
```

Unchanged within noise at every ordinary clock, and the one anomalous cell
got **worse.** So contention is not what the frame layer is paying for, and the
per-byte cost is computation rather than stalling - which also says the
12.5 MHz anomaly is something else again, still unexplained, with no stall,
drop, resync or negotiation counter moving under it.

**The buffers stay here anyway**, for reasons that are not performance: it frees
3 KB of the region the engine does contend for, and the declaration it needed
- `zephyr,dtcm` in the board device tree - fixes a trap for whoever uses this
section tag next. Without that chosen node the architecture's linker script
omits its whole tightly-coupled group, and the tag silently places into
FLASH: measured at 0x08009d28 with the region reporting zero bytes used, on
buffers this firmware writes every byte that arrives. The build succeeded and
the image grew by exactly these three buffers; only the map file showed it.

## Sizing the outbound queue

Outbound bytes waiting for the master to collect them (`g_out`). The bus
master decides when an exchange happens, so this side can only queue.

**Sized to a whole frame, not to an exchange.** The frame layer can produce a
frame of LINKF_MAX_FRAME, and the whoami answer alone is 258 bytes framed -
measured 2026-11-29 - so a queue the size of one exchange cannot hold it. It
could not hold it, `queue_out` dropped it with nothing to show for the drop,
and `whoami` therefore got no answer at all while every counter in the path
said the request had been served. g_out_dropped exists so the next one is
visible.

The queue is drained across as many exchanges as it takes: see
x8h7_build_outgoing.

**How much may wait for an exchange**, raised from one frame.

At one frame the queue could never hold more than a single subframe's worth,
so a long exchange had nothing to fill it with even once the builder above
learned to emit several. Eight frames lets a burst of replies queue and lets
a filled exchange carry more than one.

**Not the exchange ceiling**, deliberately. Sixty-four kilobytes would be
capacity for a producer that does not exist: the only thing that queues here
today is verb replies, and the acquisition seam that would produce more is
still synthetic. Sizing for a load nobody generates would put the number
beyond what any measurement here could justify - and it would push this
buffer out of the tightly-coupled memory, which holds 128 KB and is shared
with the framer's two.

## The fill pattern ring

The return-path generator's state. See the note beside V_TXFILL.

`g_fill_bytes` is how many payload bytes to add per exchange, and zero is
off. `g_fill_next` is the next byte of the counting pattern and is **not** reset
between exchanges - that continuity is the whole point, because it is what
makes a duplicate or a gap visible at the far end.

**The pattern is written once and read from an offset.** `g_fill_ring` holds the
counting sequence 0, 1, ... 255, 0, 1, ... for one subframe past a full
cycle, so the run of `take` bytes starting at any value `v` is
`&g_fill_ring[v]`, and the builder copies it straight into the slot.

It replaced a scratch page refilled one byte at a time before every subframe.
Sampling the program counter at a 65536-byte exchange put about 70% of the
410 us frame build on that loop and about 20% on the copy after it, and the
build is what the host's request waits on once the host's own check field is
fast (`t_held` 125 us on driver 0026). Filled on the first use, because
nothing reads it before the generator is switched on.

## Where the parse cost goes

**Where the parse cost actually goes.**

The thread-level brackets put 1373 of 1432 microseconds of a pass into
`x8h7_consume_incoming` at a 1024-byte exchange, and 325 into the same call
at 16384 bytes - for the **same** 1016 payload bytes, because the byte pipe caps
one write at 1024 whatever the exchange length. A per-byte cost cannot do
that, so `feed_cycles` and `verb_cycles` split the call further.

`verb_cycles` **nests inside** `feed_cycles`: the frame layer calls on_frame as
it completes each frame. So the framer's own work is the difference, and
reporting the two separately rather than the difference is what lets a reader
see that the nesting was accounted for.

**Declared above the verb that reports them**, rather than beside the functions
that write them further down - which is where they were first put, and the
build refused it.

(The source carried a second copy of the first two paragraphs above
`m4_refuse`, left behind by that move; it now points here too.)

## The status channel's epoch and rate

**The transport saying what it is, on its own channel.**

Neither end of this link announced a restart and neither end looked for one,
which is the defect behind a day lost more than once: the other end holding a
negotiated exchange length and a half-finished handoff from a coprocessor
that had been replaced underneath it.

Two numbers answer two different questions and must not be folded into one:

- `epoch` is identity. It changes when this core restarts and at no other
  time. A reader seeing a value it does not hold knows that everything it
  cached is void.
- `rate_bps` is capability, and it is **measured** rather than derived. The core
  clock was the first candidate and is the wrong thing to report: it makes
  the reader compute a rate from ingredients it has no business knowing -
  cycles a byte, what the check policy costs, the exchange length. One
  measured number accounts for all of them without modeling any of them, and
  this image has been measuring it all along.

Folding both into one field would leave a reader unable to tell "throw
everything away" from "the rate moved", and this core throttles.

**What the rate is divided by**, and it is not the whole thread cost. An idle
link still exchanges, so charging the empty exchanges against zero payload
would report a capability that falls while nothing is being asked of it. The
denominator is the framer's own cost for bytes it was actually given -
`feed_cycles` with the nested verb work taken back out, because what a verb
costs depends on what was asked for rather than on how many bytes carried the
request.

## exchange_max in bytes

**In bytes, because that is the unit the peer announces this key in.**

The driver writes `exchange_max` from its own byte-counted ceiling - see the
status package in
kernel/x8h7/0018-let-each-end-say-what-it-is-and-when-it-restarted.patch -
and this end sent the word-counted constant raw. Read off the board on
2026-12-05: `peer_exchange_max 65536` from the driver beside
`pkg exchange_max 16384` from here, for one link with one ceiling.

The cost is that this end declares a quarter of what it can carry, so a
consumer that sizes its requests from the announcement - which is what the
announcement is for - would refuse every length above 16384 as beyond the far
end's ceiling.

**The same fault was found and fixed sixty lines below and this site was
missed:** see the note at the `wire` verb's `exchange_max`, where two figures
"were printed out of the word-counted constants and read 16384 and 64". That
pass corrected the sites it opened. The constant now carries its unit in its
name so the compiler walks every use.

## exchange_now left out while zero

**Left out while it is zero**, which is its state at boot: the exchange structure
is given its length inside x8h7_bus_start(), and `status_build` runs before
that so the announcement can ride the first exchange. An absent key says this
end is not reporting a length yet, which is so; a zero says it is clocking no
bytes at all.

**Measured on the board** 2026-12-02, before this guard existed. The announcement
went out carrying `exchange_now 0`, the driver compared it against its own
1024 and logged "set exchange_bytes to match or the link carries nothing" -
about a link that was at that moment carrying 1026-byte transfers with no
check errors. Acting on that instruction is what would have broken it.

## One rule for when to speak

In `status_work_fn`: sampled before building, so a tick that moves the rate
puts the new figure into the package this tick sends rather than into the one
after it.

**One rule for when to speak:** the package goes out when its bytes differ from
the ones last prepared. That is what carries a correction out unasked, which
the rate's own threshold did not do - **Measured on the board** 2026-12-02, where
the boot announcement's `exchange_now 0` stood on the driver's side for the
rest of the run because the only thing that marked a package due was the rate
moving, and the rate had not yet been measured at all. The corrected package
was prepared every second and never sent.

## Recovery detector fields in stats

**The recovery detector's worst run, and the bytes that fed it.** **Here** (**in**
`stats`) **rather than in** `wire` **for a measured reason.**

`wire` was 977 bytes of a 1016-byte buffer on 2026-12-06 and returns
`LINKV_S_TOO_BIG` rather than truncating, so these six lines would have
stopped it answering at all. They sit beside `bus_check_errors` and
`bus_malformed` anyway, which are the counters that count the failures the
bytes below are samples of.

`idle_run_max` **is what** `reverts` **cannot say.** A revert needs eight consecutive
invalid exchanges, so a length failing in isolated bursts and a length
failing constantly both report zero reverts - and on 2026-12-05 the second
was read for the first. A maximum of one says the link is working between
failures; a maximum of seven says the detector is being missed rather than
not provoked.

`bad_hdr_first` **and** `bad_hdr_last` **are four bytes each**, little-endian, of a
header that would not parse: `size` in the low half, its check in the high
half, the check being the size exclusive-ored with 0x5555. This is the branch
that reverts 512 through 4096 under load, which `docs/returnpath.md` records
as unexplained - and no counter can separate a header shifted by a byte from
one that is all zeros from one whose check alone is wrong. Those want
different repairs. A zero here with a non-zero `bad_hdr` means the bytes
really were zero.

## What the wire verb's fields distinguish

`verb_wire`: what the transport did, emitted raw.

**These are the numbers that distinguish the failure modes**, and each one was
earned by a failure that looked like something else:

- `exchanges`: both phases completed in order. Zero here with a busy
  controller means the arming window is being missed.
- `resyncs`: a phase ended at an unexpected length. A few at startup are
  normal; a count that tracks `exchanges` means this side is losing step
  every time.
- `short_header`: the controller released slave-select before four bytes.
  This is the signature of arming too late - on hardware it showed as TSIZE 4
  with one frame outstanding.
- `short_payload`: the controller skipped or truncated the payload phase,
  which it does deliberately when it has nothing to send and accidentally
  when it rejected our header's checksum.
- `tx_empty`: an exchange was armed with nothing built, so it carried an
  empty superframe. It was called `overruns` and the previous superframe was
  clocked **again** instead, which delivered every subframe in it twice -
  described in that comment as "harmless once".
- `arm_failures`: the engine refused a reload. This side's fault, not the
  bus's, and it is counted separately for that reason.

(`resyncs`, `short_header` and `short_payload` belonged to the two-phase
exchange; the single-phase machine reports `short_exchanges` instead, as the
comment above `x8h7_check_counts` in `verb_wire` says.)

## Sampling exchanges beside thread_iters

**Sampled** (**into** `exchanges`) **beside** `thread_iters`, **and not in the argument
list** - because the two are a matched pair and the whole point of them is that
they are equal.

Reading `exchanges` from the statistics during the format put several
exchanges' worth of time between the two samples, so on a busy link the
later one was always the larger: 18280 against 18273 at the 120 MHz rung,
read as seven exchanges nobody serviced. The detector that cannot miss was
reporting a loss that had not happened, which sends a reader looking for a
defect in the receive path that is not there - the same mistake the length
field made when it was read once per line.

## Receive ring fields in wire

`rx_parked` is times the engine was left unarmed because the consumer had not
caught up. It is the receive side of the controller's `flow_pause` and it
measures the mechanism working: the link was paced by this side's consumer,
and nothing was lost doing it.

`rx_ring_bytes` **is what the ring uses**; `rx_arena_bytes` is what is reserved
for it. They differ by a lot and are both worth printing: the reserve is
sized so that the **largest** negotiable exchange still divides into two slots,
so at the length in force most of it is idle. A reader who saw only the
reserve would think this transport spends 128 KB on a 4 KB ring; one who saw
only the ring would not know why a longer exchange is accepted at all.

**And neither is comparable to the controller's** `ui_rx_bytes`. These hold whole
exchanges that have arrived and not yet been parsed, on this side, in static
memory. That one holds payload the controller has **already** parsed out of
exchanges and queued for a userspace reader. Different stage, different side,
and the two numbers answer different questions.

## Three fault lines in wire

**Three lines, and the first eleven drafts of this were nine too many.**

This reply is built in one frame and refused whole with LINKV_S_TOO_BIG when
it does not fit. The report was already close to 1016 bytes, so adding eleven
diagnostic lines made the verb stop answering **once the counters grew enough
digits** - it replied cleanly straight after a flash and refused later in the
same session, which reads as a dead link rather than a report that outgrew
its frame.

So only what cannot be inferred stays: `spi_udr` and `spi_ovr` name which
fault stopped a transfer, and `stall_paused` is the only evidence that a
paused exchange was waited out rather than destroyed. The accessors for the
rest are still there and a verb of their own is the place for them.

## The wire reply's measured margin

**Measured margin**, so the next line added here is a decision rather than a
surprise: **Re-measured** off the wire on 2026-12-05 this reply is 973 bytes of a
1016-byte cap, leaving 43. It read 883 bytes with about 130 left when the
four below were added, and the ninety bytes went into digits the counters
grew - so this figure has to be retaken rather than quoted.

**At** 43 **bytes there is no room for a field here.** The five short-exchange
figures asked for on 2026-12-05 would have needed about 138 and went to
`verb_dwt`, which is a fifth of its cap. Eleven lines were added at once
before and the verb began refusing itself whole once the counters grew
digits, which reads from the host as a link that has died.

## The wedge path's counters

**The wedge path**, and these two are read together.

`stall_frozen` climbing with `stall_giveup` at zero is the repair working: an
outstanding count confirmed stopped across consecutive polls, re-armed, and
the link carried on. Both climbing is a length the other end is not
following to, which ends at the fallback.

Four lines were added to this reply on 2026-12-04 after eleven overflowed it:
it is built in **one** frame and refused whole with LINKV_S_TOO_BIG when it does
not fit, which presented as a dead link once the counters grew digits. The
measured margin was 883 bytes of 1016 with those four, so these two fit with
room; anything further added here needs that margin re-measured rather than
assumed.

## New counters go in stats

**This reply is** 39 **bytes from its limit.** **Measured** 2026-12-06: 977 **bytes against
a** 1016-**Byte buffer.**

`LINKF_MAX_PAYLOAD` is the cap and the code below returns `LINKV_S_TOO_BIG`
rather than truncating - so one more counter does not corrupt the reply, it
removes it, and the primary instrument for every link measurement stops
answering at all.

**So new counters go in** `stats`, which has most of a kilobyte free. The six
fields added for the recovery investigation on 2026-12-06 were written here
first and moved for exactly this reason; they would have overflowed it by 78
bytes.

## declared_cap is the absolute cap

**The build's absolute cap**, not the payload region.

This briefly printed the region instead, which made it a duplicate of
`payload_bytes` and identical at 1024 to every capture taken before - so the
change of meaning was invisible and the two could no longer be compared. The
field exists because the cap and the region once disagreed and every frame
this side sent was discarded for it; reporting them as equal by construction
retires the only way to see that again.

## exch converts bytes to words

**The argument is bytes and the call takes words.** **Convert here.**

This verb is the published interface and it has always been given a byte
count - the controller's own module parameter is named `exchange_bytes` and
the host writes the same number into both. But `x8h7_command_exchange` counts
words, and said so in its own comment, while this passed the byte figure
straight into it.

What that did, found on hardware 2026-12-04:

- asked 512: staged 512 **words**, 2048 bytes, against a controller set to 512
  bytes - a real length disagreement, so the controller's idle limit reverted
  it and the sweep read "this end reads 256 after being set to 512"
- asked 65536: 65536 words is past the maximum of 16384, so it was refused
  with a status the host printed as 0x03
- asked 256: staged 1024 bytes, mismatched, and **both** ends reverted to the
  256-byte fallback - which is the number the caller asked for, so the
  agreement check passed and the point was measured. The only length that
  appeared to work was the one whose failure landed on the right answer.

So eight of nine lengths were refused and the ninth was a false pass.

## fill_total at sixty-four bits

`fill_total` **is sixty-four bits wide and was printed through a thirty-two bit
cast.**

It is the only measurement of how many bytes this side produced, and the host
reconciles the pattern against it to size a loss - so the figure wrapping
silently is a loss reported against a total that went backwards. At the
ceiling this link reaches about 1.5 MB a second, which is four gibibytes in
roughly forty-five minutes of saturated traffic, and the uptime here has
passed thirty minutes routinely today.

`tools/linkfill.py` works in modulo-2^32 deltas, so it survives one wrap
inside a capture, and its `--seconds` is bounded at 30 for the same reason.
Neither of those is a reason to keep printing a truncated number: the host's
arithmetic cannot tell a wrap from a counter that was reset, and `%llu` is
already used for `gap_us` sixty lines above, so the width costs nothing to
carry.

## Unreported peer fields

`peer_u32`: a peer field as text, or the word for not having been told.

`struct links_peer` carries a presence flag per field because an absent key
and a zero are different claims - that distinction is the reason this format
exists rather than a packed structure with sentinel values. A report that
prints the held zero throws it away at the last step.

**Measured on the board** 2026-12-02: this verb printed `peer_epoch_valid 0`
about a driver that does not send that key at all, which reads as the far end
declaring its epoch untrustworthy. `peer_crc_policy` was already doing this
correctly, so the two halves of one report disagreed about what an unreported
field looks like.

## The arming-cost verb's reply

**The arming's cost, in its own verb** (`verb_dwt`) **rather than in** `wire`.

`wire` is built into **one** frame and refused whole with LINKV_S_TOO_BIG when it
does not fit. It measures 883 bytes of a 1016-byte cap, and six more lines
whose counters grow digits would spend most of what is left - which has
already presented once as a dead link, when eleven added lines overflowed it
and the verb stopped answering. A verb of its own costs one table row and
leaves that margin alone.

Read as **deltas** across one length's traffic, and never compared against
another image: see X8H7_DWT_LSU in x8h7_slave_priv.h for why.

## Short-exchange fields in dwt

**The short exchange's magnitude**, which named the failure at a 32 MHz core and
could not be read over the link at all until now.

Five accessors existed, were declared in this file, and were called by
nothing - so the figures had to be lifted out of memory over the debug port
to answer a question the link was carrying the whole time. They are here
rather than in `wire` because that reply is built in **one** frame and refused
whole when it does not fit: measured 2026-12-05 it is 973 bytes of a
1016-byte cap, so five more lines would push it past and the verb would stop
answering. This reply is about 180 bytes, and `last_armed` and
`last_remaining` beside them come off the same two registers.

**All five print as a word when nothing is short yet**, for the reason
x8h7_short_seen states: the first short exchange measured moved **zero** words,
which is also what the field holds before any short exchange, so a number
there cannot say which of the two it is.

**The armed fields are gated on the same flag** rather than on their own value,
although a real short exchange is always armed for at least one word and a
zero there could therefore have served as its own sentinel. Reasoning that a
reading cannot occur is what put the ambiguity in the moved fields; one flag
read by all five of them leaves nothing for a reader to infer.

## Many subframes, not one large one

**As many subframes as fit, not one as large as fits.**

`x8h7_build_outgoing` added a single subframe of `min(queued, room)`, and at
any exchange longer than about a kilobyte that is a subframe the other end
**Truncates** - see X8H7_PEER_SUBPKT_MAX. The bytes past 1020 were handed to the
wire, passed the check field, and were dropped inside the driver with nothing
on this side to show it. Reachable before any of today's changes: the queue
holds 1024 bytes, so a take of 1021 to 1024 lost its tail.

An offset rather than a move per subframe: the queue is drained from the
front and shifting it once at the end costs one move instead of one per
subframe, which at a filled exchange is the difference between one and
sixteen.
