# Notes on `m7/src/x8h7_slave.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## The four files, since 2026-12-09

The transport was one 3,743-line file until 2026-12-09. It is now four,
sharing `x8h7_slave_priv.h`, with `x8h7_slave.h` as the interface the rest
of the image uses:

| File | Holds |
|---|---|
| `x8h7_slave.c` | the buffers and their carving, the arming, the completion interrupt, and `program_peripheral` |
| `x8h7_slave_thread.c` | the thread: parsing, building, the stall path, the request line, and `x8h7_command_exchange` |
| `x8h7_slave_start.c` | clocks, pins, the direct memory access channels and starting the thread |
| `x8h7_slave_stats.c` | the counters' accessors |

**The cut follows what the compiler inlines.** At `-O2` a function called
from another file is no longer inlined, so everything the arming and the
completion interrupt inline stayed with them: `program_peripheral` is still
in `x8h7_slave.c`. The thread's own inlined helpers moved with the thread:
`recarve_fall`, `request_release` and `request_assert`. The two helpers
both sides inline, `rx_carve_plan` and `cyc_add`, are `static inline` in
the private header.

**The pin and controller handles are one static copy per file**, in the
private header. As statics they are build-time constants the compiler folds
into the code. As externs, every use would load them from memory, the arming
included.

**What the split changed in the image**, by symbol size against the image
built from the commit before it:

- `x8h7_spi_isr` (`0x23c`) and `arm_or_park` (`0x274`), the completion
  interrupt and the arming, are the same size;
- `slave_loop` grew 44 bytes, from `0x5fc` to `0x628`. The counters it
  updates are now defined in another file, so it loads each one's address
  separately instead of reaching them from one base address;
- `x8h7_bus_start` calls `rx_carve_apply`, `dwt_lsu_init` and
  `program_peripheral` where it used to inline them. That costs nothing
  measurable, because it runs once;
- all function code together grew 28 bytes, from 88,796 to 88,824.

The thread's throughput after the split is in `docs/MEASURED.md`,
2026-12-09.

## Transport design and history

The slave-select edge driven transport.

**Superseded**, 2026-12-01: **The exchange length is negotiated at runtime**, so the
paragraph below is history rather than instruction. It has run on hardware at
256, at 1024 and at 4096; driver patch 0008 is applied; and this side no longer
arms X8H7X_EXCHANGE_BYTES - it arms the length in force, which either end can
change without a flash. The requirement that the two sides move "in the same
change" is exactly what patch 0014 and the `exch` verb remove. What has **not**
changed is that they must agree at every instant; what changed is that
recovering from a disagreement no longer needs a reflash. Kept because the
measurement it records is still the provenance for this transport working at
all.

**Run on hardware at** 256 **bytes**, and the header used to say it never had. On
2026-11-29 the health gate passed on it, `whoami` crossed the byte pipe and
returned, and the transport carried every exchange. **It has **not** run at the
1024 bytes it is now built for**: that needs driver patch 0008 on the other
side in the same change, because this side arms its transfer for exactly
X8H7X_EXCHANGE_BYTES and whichever side is left behind leaves the other
mid-transfer with nothing crossing afterwards and no error at either end.

This replaces a transport built on Zephyr's serial peripheral interface API,
which cannot express this protocol. The reasons are recorded in
docs/**measured**.md and are worth restating because they decide the shape of
everything below:

- Arming through that API costs a mutex and a peripheral reconfiguration, which
  does not complete before the controller's next falling edge, so the exchange
  after it opens with an unarmed engine. Measured while this transport still
  followed the document's two-phase exchange: the peripheral armed too late and
  caught three of four header bytes - TSIZE 4, CTSIZE 1 - then waited forever.
  **One phase widens that window** from the gap between two phases to a whole
  slave-select assertion, and the cost of missing it is unchanged.
- `spi.h` has no slave-select callback of any kind for peripheral mode, and
  `spi_stm32.c` exposes no slave-select edge. There is no hook to re-arm at,
  and the peripheral path waits `K_FOREVER` by design.
- Direct memory access is refused outright in peripheral mode by that driver:
  "SPI DMA is only supported for full-duplex controller mode".

So the peripheral is driven directly here, and the exchange boundary is an
interrupt rather than something inferred from a completion.

**How the edge is available at all.** PA15 is the hardware slave-select input,
muxed to the serial peripheral by pin control. The external interrupt
controller watches a port and pin independently of that mux, and Zephyr's
`gpio_pin_interrupt_configure` only programs the interrupt controller - it does
**Not** change the pin's mode, which was checked in `gpio_stm32.c` rather than
assumed. So the pin stays slave-select for the peripheral **and** delivers edges
here.

`gpio_pin_configure_dt()` **must never be called on this pin.** That is the call
that would re-mux it to a plain input and silently take slave-select away from
the peripheral.

**Two interrupts, and only one of them acts.**

The **peripheral**'s end-of-transfer interrupt drives the cycle: it asks the
exchange state machine in shared/x8h7_xchg.c what to arm next, arms it, and
wakes the thread. It does not parse, does not build, does not take a lock and
does not touch the protocol layers. All of that happens on the thread, against
the buffer set that is not being clocked - which is why there are two of each.

The **slave-select** edge only counts. It writes nothing to the peripheral. It is
kept for the one case completion cannot see: the controller releasing chip
select before the agreed length, which raises no end-of-transfer at all.

**The edge used to drive the cycle, and that was the defect.** Measured
2026-11-29: 217 of 336 times the handler ran, the controller had already
asserted chip select for the next exchange before the handler reached its
first register read - so aborting there destroyed a transfer in flight, every
time. Proved by arming once and touching nothing afterwards, which delivered a
complete 256-byte exchange with a valid header.

**The buffers are uncached.** This core has a data cache and the direct memory
access engine does not see through it, so a cached buffer gives the far end
stale bytes and gives this side bytes the engine already replaced. They are
placed in the uncached section rather than flushed and invalidated by hand,
because a flush in the arming path is exactly the work this design exists to
remove.

## The back-pressure line

The back-pressure line. Asserted while the receive ring has no free slot for
the completion **after** the one the engine is armed for, so the controller stops
starting exchanges before one arrives that could not be parsed.

**It leads by one exchange rather than by zero**, which is what the ring is for.
Asserting it when a finished exchange is waiting for the thread, which is what
this did while the handoff was one deep, is as early as a two-buffer transport
can manage and still too late: the line cannot retract an exchange the
controller has already begun, so the slot that exchange will fill has to be
spare already.

**And it is not the last defense.** If the consumer falls far enough behind that
the ring fills anyway, the engine is left unarmed - see `arm_or_park` - so
there is no case in which bytes are taken in and then discarded. The line asks
the controller to wait; the park makes waiting the only thing it can do.

**It is only half the mechanism, and the half that is safe alone.** Driving this
line costs nothing if the controller ignores it, which the running driver does
today: the bridge claims the pin at probe and never reads it. So this firmware
can ship before the driver patch, and the driver patch can ship before this
firmware, and neither order breaks the link - unlike the exchange length, where
both ends must change together or the peripheral stalls mid-transfer.

## Buffer sizing and cache maintenance

**Sized for the maximum, not for the length in force**, because the length is
negotiated at runtime and a buffer cannot be resized while the controller may
begin an exchange at any moment. Four of them at the maximum is the standing
cost of being able to change the length at all.

Non-cached because the memory-access engine and this core's data cache would
otherwise disagree about what is in them: a write sitting in the cache is
clocked out as whatever the memory underneath still held. The controller at the
other end does its own cache maintenance per transfer instead, which is a
per-byte cost it pays and this side does not.

**Cached, with maintenance by hand** - changed 2026-12-01, and measured rather than
assumed.

Uncached was the safe choice and it was expensive: with the work brackets
added, parsing one 1024-byte exchange cost 1472 of 1505 microseconds at a 120
MHz core, which is 178 core cycles for every payload byte, against a table
lookup and a copy that should need about ten. Building showed the same shape at
long lengths - 3113 microseconds of a 3800 microsecond pass at 16384 bytes,
nearly all of it zeroing padding. Both figures are reads and writes crossing
the bus one access at a time with no line fill, which is what uncached memory
means on this part.

So the maintenance is done here instead, once per exchange over the length that
was actually clocked, rather than per byte by the hardware:

- the incoming buffer is **invalidated** after the engine has filled it and before
  this core reads it, or a stale line shadows what arrived
- the outgoing buffer is **flushed** after this core fills it and before the engine
  reads it, or the engine clocks what memory held before

**Get either order wrong and the failure is silent**, which is why the previous
choice was uncached. The check field is what makes it loud: a flush that did
not happen clocks stale bytes, and the controller counts them as a check error
rather than delivering them.

**Aligned and padded to a cache line.** A line is 32 bytes on this core and
invalidating a range discards whole lines, so two buffers sharing a line would
let maintenance on one throw away the other's bytes. The stride rounds the
exchange maximum up to a line so buffer 1 starts on its own.

## The stride is in bytes

**In bytes, and the multiplication is the whole point.** `X8H7X_EXCHANGE_MAX_WORDS`
counts **words**, so this was carving the arena for 16384 bytes where a maximum
exchange needs 65536 - a quarter of the room, with a long exchange writing past
the end of it. The expression was valid arithmetic and the firmware compiled
and linked clean.

**That makes three sites of this one confusion**, found one at a time: here, the
`wire` verb's two reported figures, and the status announcement in
m7/src/main.c, which was still sending words under a key the driver sends bytes
in until 2026-12-05. The constant carries its unit in its name now, so a fourth
site cannot be written without the compiler naming it.

## Split caching, measured

**Split, and the split is measured.** Caching both directions was tried at a 120
MHz core on 2026-12-01 and only one direction gained:

```
parse, 16384 bytes   665 -> 325 us   cached wins, a clear halving
build, 16384 bytes  3113 -> 3463 us  cached LOSES
```

Caching the outgoing buffer cannot win, which is obvious once measured: this
core writes every byte of it, so the flush writes every line back and the bus
carries exactly what the uncached writes carried, with the maintenance walk
added on top. The incoming buffer is read, where a line fill serves 32 bytes
for one bus access.

So the outgoing buffer stays uncached and needs no maintenance, and the
incoming one is cached and is invalidated before each read.

## The receive arena

**The receive arena**, carved into slots at the length in force.

**What this replaces:** `rx_buf[2][XCHG_STRIDE]`, two buffers sized for the ceiling
whatever length was running. That gave the consumer exactly one exchange of
slack, and one was not enough - see the ring's own reasoning in x8h7_xchg.h.

**It is the same memory.** The arena is two ceiling-sized slots, which is what the
pair it replaces cost, so depth is bought with arithmetic rather than with RAM:
at the 65536-byte ceiling it still divides into exactly two, and at the shorter
lengths the link actually negotiates it divides into as many as the ring will
use.

**Static and carved by hand, not taken from a heap**, and that is a decision rather
than an omission. There is exactly one allocation in the life of this firmware
and it changes only when the exchange length does, so an allocator would add a
failure path, a fragmentation question and a footprint that cannot be read off
the link map - and it would buy nothing, because nothing else on this core
wants the memory back. The controller end does allocate at runtime, because
there the memory really is shared with the rest of a system.

**The invariant the carve rests on:** **A slot may be larger than the length in
force, never smaller.** So a carve that enlarges slots must happen **before** the
length rises, and one that shrinks them only **after** it falls. Every uncommanded
length change is a fall - the fallback and the idle-run revert both go down -
so the only rise is a commanded one, which is why `x8h7_command_exchange` is
where the enlargement is arranged and refused.

## Re-dividing the arenas

**Re-divide both arenas for the length in force, when both rings are idle.**

**This was removed once and is back deliberately.** `5effd78` on 2026-12-02 took it
out, and the reason it gave was sound at the time: "every way of making the
division safe needed the rings idle, every way of waiting for that took
exchanges, and the far end gave up first."

**Two things changed after that commit and both are why this is worth retrying.**
`8f17e2e` on 2026-12-04 added X8H7X_SETTLE_LIMIT - 256 forgiven exchanges after
a length comes into force - which is precisely a budget for the wait that
defeated this. And the far end's give-up was measured on 2026-12-06 to be **eight
consecutive** invalid exchanges with a valid one clearing the run, not eight
cumulative, so a wait interrupted by any working exchange does not accumulate
toward it.

**Why it is worth the risk at all.** The division is made once at boot for the
ceiling, which yields 131072 / 65536 = **two** slots - and `x8h7x_rx_hold` holds
the controller off while fewer than two slots are free, so with a depth of two
the hold-off is asserted on every exchange for ever. Measured 2026-12-06:
`flow_holdoff` and `exchanges` were both 173920, exactly equal. The controller
pauses mid-transfer as a matter of course, and those paused transfers are what
this tree had been reading as short exchanges. At the fallback the same arena
divides into `X8H7X_RX_DEPTH_WANT` slots using one kilobyte of its 128, so the
depth is there for nothing.

**Nothing is forced.** Both rings are **asked**, and each refuses while anything is
outstanding - that refusal is the whole safety argument, and it is theirs
rather than a condition tested here. A refusal is counted and retried at the
next arming; it is never waited for, which is what the removed version did
wrong.

**The depths move together or not at all.** If the receive ring accepts and the
transmit ring refuses, the receive depth is put back before returning - safe
because the accept proved nothing was outstanding, so the restore cannot be
refused. Leaving the two at different depths would leave slot addresses that no
arming computes.

**A fall is the unarranged case** and the one this exists for: the fallback and the
idle-run revert both go down, and a slot **larger** than the length in force is
safe, so a fall can be taken whenever a quiet arming turns up. **A rise** is
arranged by `x8h7_command_exchange`, which refuses a length the arena cannot
serve at all, and the park below is the backstop that stops the link rather
than arming a slot too small for the length.

**Measured** 2026-12-06: **A fall is never taken from here, and here is why.**

`recarve_applied` 4 against `recarve_deferred` 33834 after one ladder. Every
rise was applied and no fall was, so after one visit to the ceiling the arena
stays divided for 65536 - depth two, back pressure asserted again - and never
comes back down.

"**a quiet arming**" **does not exist on a running link**, which is the mistake in the
paragraph above. `x8h7x_rx_depth` refuses while anything is outstanding, and at
every arming the ring holds the slot just filled, which the thread has not
taken yet, plus the slot allocated for the arming about to happen. So
`rx_in_use` is at least one whenever this is reached from a completion. Boot
works because nothing is armed yet; a rise works because the state machine
holds it until the ring is empty.

**So the fall belongs to the thread, not here**, and it now lives there:
`recarve_fall` runs on the thread's pass immediately after its own release,
which is the one moment the ring is empty, because the thread is what empties
it. Attempting it from a completion handler cannot work however the condition
is written, and that - rather than the deadline the 2026-12-02 commit named -
is what defeats it here.

This path keeps the rises, which it takes without trouble, and keeps counting a
refusal so the pair of numbers still says which half is working.

## Falls taken from the thread

**The fall, from the thread, which is the only place it can be taken.**

`recarve_for_length` above runs from the completion handler and takes every
**Rise**, because the state machine holds a rise until the ring is empty. It can
never take a **fall:** measured 2026-12-06 at 4 applied against 33834 deferred,
because at every arming the ring holds the slot just filled, which the thread
has not taken yet. `rx_in_use` is `rx_filled + rx_parsing`, so it is at least
one there, always.

**The thread is what empties the ring**, so it is the one caller that can observe
it empty - immediately after its own release, before it claims a slot to build
into.

**Why both indices must already be zero**, which is the whole safety argument and
is stricter than what the rings themselves check. `x8h7x_rx_depth` and
`x8h7x_tx_depth` reset their indices to zero, and the engines are armed into
whatever slot those indices named a moment ago. Slot 0 is the base of the arena
at every division, so it is the **one** slot whose address a carve does not move -
and an exchange in flight into slot 0 is therefore untouched by one. In flight
into slot 1 it would keep writing to the old slot 1 address while the ring
expected the next fill at the new slot 0, and the bytes would be read from a
slot nothing had written.

Both indices come round to zero every `depth` exchanges and advance together -
one receive and one transmit per exchange - so a pass that finds them elsewhere
simply tries again. At the fallback that is about every 600 microseconds,
against a fall that happens once per revert.

**Under one lock with the carve**, because a completion landing between the test
and the division would fill slot 0 and advance the index out from under it.

**A pass that finds the indices elsewhere is not counted as deferred.** This is
called on every thread pass, so counting those would bury the number that
matters - a ring **refusing**, which is what `recarve_deferred` is for.

## The completion-cycle counters

The completion-driven cycle's own counters.

`eot_n` is exchanges the peripheral reported finished, and is the number that
says this transport is running at all. `nss_edges_n` is chip-select releases
seen. `spi_spurious_n` is this peripheral's interrupt firing for something
other than completion, which is where an overrun or underrun shows up instead
of being silent.

eot_n climbing with nss_edges_n is a working link. nss_edges_n climbing while
eot_n stays put means exchanges are being started and not finished.

**That last sentence is withdrawn, and** `nss_edges_n` **is not counted by default
any more.**

It describes a line that is released once an exchange. This controller releases
it once per 32-bit **word** - about 17,200 times inside one 65536-byte exchange -
so the two counters never move together and the difference says nothing about
exchanges being started and not finished. Reading it that way cost a wrong
diagnosis on 2026-12-05, where a normal 54-millisecond exchange was read as a
chip-select storm.

The edge is also the most expensive event in this firmware. See X8H7_NSS_COUNT
below for the count, the cost and what turning it off predicts; it is 0, so
`nss_edges_n` stays at 0 and `x8h7_nss_counted` exists so a reader of the verb
is told that rather than shown a zero.

## The four peripheral faults

**The four faults** SPI_SPURIOUS_N **used to lump together**, counted apart and
published, added 2026-12-04.

Every exchange above the 256-byte fallback fails its check field at the
controller while the coprocessor reports the exchange **short** - its engine moved
a different number of frames than were armed. Those two facts together say the
peripheral stopped before the armed count, and the next question is which fault
stopped it. `spi_spurious_n` was incremented for all four and **published
nowhere**, so the one counter that distinguishes an engine underrun from an
overrun from a frame error could not be read at all. Four numbers, four
different repairs:

```
ovr   the receive engine did not take a word before the next arrived -
      this side was too slow to drain
udr   the transmit engine did not supply a word in time - this side was
      too slow to fill, which is what a mid-transfer gap in the
      controller's queue refill would produce
fre   the frame the controller clocked did not match what was expected
modf  the chip-select line moved when this side did not expect it
```

## Overrun and the held receive request

**An overrun since the last arming, and how many times the peripheral was reset
for one.**

**Measured** 2026-12-07 at a 4 MHz core and a 6.3 MHz link: after the first
overruns the peripheral holds its receive engine request asserted with nothing
to read, `RXP` clear. Every arming of the receive engine is then drained by
that request before the controller clocks, so the next exchange finds the
engine finished, overruns again and is read as all zeros - and the link stays
dead after the core returns to 480 MHz. Five of six trials at that rung did
this.

Clearing `SPE`, with or without toggling `RXDMAEN`, does not clear the held
request: it drops while the peripheral is off and is back the moment it is
enabled. `arm_exchange` already did both on every exchange, which is why the
link never recovered by itself. A reset of the block through the clock
controller does clear it, and the link resumed on the same run of the firmware
after one, done by hand over the debug port. See docs/**measured**.md, 2026-12-07.

Set by the error branch of the interrupt handler, read and cleared by
`arm_exchange`, which runs with interrupts off.

## Bytes of a header that would not parse

**The first four bytes of a header that would not parse**

The one thing no counter in this file can say, and the evidence the open
question in `docs/returnpath.md` needs. Lengths 512 through 4096 establish with
zero short exchanges and zero transmit underruns, then revert under load - so
what fails them arrives on exchanges that completed at the armed length and
carried four bytes that are not a header.

**What the four bytes decide**, and they want different repairs:

- a recognizable header shifted along by a byte or two is a framing offset, and
  the repair is in the resynchronization
- all zeros is a transmit side that was never fed for this exchange
- a plausible size whose check field disagrees is corruption on the wire
- uniformly changing garbage is a clock or a setup-time problem

The header is `size` as a 16-bit value then its check, which is the size
exclusive-ored with 0x5555 - so the first two bytes against the second two is
enough to tell a corrupt size from a corrupt check.

**The first is kept as well as the last** because they answer different questions:
the first failure after a length change is the one that explains the change,
and the last is whatever the link settled into. By the time a reader asks,
those are rarely the same exchange.

## Counting declared stops

**Consecutive declared stops since the last valid exchange.**

This counted **polls** and it restarted an idle link every few minutes.

**Measured** 2026-12-05, 0.1.11 at a 32 MHz core, parked at the fallback with
nothing driving it: boot epoch 148 to 151 in ten minutes, every restart reason
"exchanges stopped completing and no length restored them", and `stall_frozen`
reading 0 - so no stop had ever been declared and the backstop fired anyway.

**Why.** The poll count was cleared only by a valid exchange, while
`stall_frozen_passes` is also cleared by the three early returns in
`stall_reason` that mean "nothing is frozen": parked, nothing armed, and
nothing clocked into this exchange yet. An idle link sits in the third of
those. So the frozen run kept resetting while the poll count kept its value,
nothing valid arrived to clear it, and it crept to the limit on a link with no
fault at all.

**Counted in declared stops instead**, which cannot happen on an idle link because
declaring one requires the outstanding count to be **below** the armed count and
frozen across consecutive polls. An idle link reads `remaining == armed` and
returns early.

**And only** STALL_STOPPED **counts**, never STALL_UNARMED. An arming that did not
finish says nothing about the length - the recovery for it is to re-arm and
leave the length alone - and at 32 MHz it fires on nearly every exchange: 430
of 444 on the image that measured this. Escalating on those would restart the
part for the ordinary cost of running slowly.

## Per-slot length and check

**Per slot**, because the slot is what the thread is handed.

`rx_len_of` is how many bytes that slot was armed for, and `rx_bad_of` whether
its check field disagreed. Both travel with the slot so the thread never reads
a figure belonging to a later transfer.

**The length in force is not this length** once a size change is staged. The
completion handler applies a staged length and then wakes the thread, so by the
time the thread looks, `x8h7x_exchange_words` reports the length the **next**
exchange will use. A thread that bounds the buffer it is holding by that number
bounds it by the wrong one, in the unsafe direction on every increase. It is
read from the peripheral's own transfer-size register, so it is what the
hardware was told to move.

**Written in the interrupt, read on the thread**, and the ordering needs no
barrier: this core takes the completion interrupt at a priority the thread
cannot preempt, so the thread does not run between the ring accepting a slot
and these two stores. The thread's own reads are taken with interrupts locked,
which is what the wrappers below are for.

## Interrupt and thread load

How much of this core's time the link costs: cycles inside the completion
interrupt, and cycles the thread spends servicing a completed exchange.

**Why this is measured here and not with zephyr's thread statistics.** The
runtime-statistics option reports per-thread usage against the idle thread,
which answers "how busy is this core" - and almost all of that is this link, so
the two would read the same today and diverge silently the moment anything else
runs on the core. These two accumulators attribute the cost to the link
whatever else is added later, and they need no build option, so a reader cannot
turn the measurement off without noticing.

**Both halves are needed and neither is the answer alone.** The interrupt does the
arming and the check field; the thread does the parsing and the building.
Reporting only the thread would miss the half that runs at interrupt priority,
and that half is what competes with everything else on the core.

64-**Bit accumulators fed by** 32-**Bit differences.** `k_cycle_get_32` wraps about
every nine seconds at this core's rate, so the difference across one section is
correct while a running total in 32 bits would not be.

## What the thread figure cannot say

**What the thread's figure cannot say on its own**, and why these exist.

`thread_cycles / exchanges` was read as the cost of servicing one exchange. It
is not: it accumulates elapsed time per **loop iteration** and is divided by
exchanges, so a thread that runs two iterations per exchange is reported at
twice its per-iteration cost, and a thread that never catches up is reported at
the exchange period whatever its work costs. At 120 MHz it read 1469
microseconds against a 1476 microsecond period, which is consistent with one
exchange costing that much **and** with the thread simply running all the time -
two different findings the counter cannot separate.

The same figure also moved with the **link** clock, 1469 microseconds at 12.5 MHz
against 940 at 25 MHz for the same payload on the same core. A cost per
exchange cannot depend on the wire rate, so the figure was tracking the period
rather than the work.

So: count the iterations, and bracket the two places the work actually happens.
Iterations against exchanges settles which claim is true, and the two brackets
attribute the cost instead of leaving it to be guessed at.

## The load-store stall instrument

X8H7_DWT_LSU - **The core's own load-store stall counter**, over the arming.

**What it is for.** 512 bytes at a 32 MHz core loses between 0.02% and 1.2% of its
checks to transmit underruns, and which of those two it is depends on **code
layout:** two images differing only in whether a diagnostic counter increments
every poll or once on a crossing measured thirty times apart, each
reproducible. A margin that thin is decided by cycles spent stalled on memory,
and `DWT_LSUCNT` counts exactly that - cycles the core spends waiting on a load
or a store, which no counter in this firmware could see.

**Why the arming is where it is measured.** The failure is a transmit FIFO that was
not primed when the controller started clocking, and the arming is what primes
it - the function's own comment says a reconfiguration that does not finish
before the controller's next falling edge opens the next exchange with an
unarmed engine. So the quantity wanted is how long an arming takes and how much
of that is memory stall.

**It perturbs what it measures, and that governs how it may be read.**

Adding anything to this path changes its layout, and layout is the variable
under suspicion. So:

**A figure from this build may not be compared with a figure from another build.**
Two images are two layouts and the difference between them is the effect, not
the measurement.

**What is valid is a comparison across lengths within one image.** The layout is
fixed once the image is built, so 256 against 512 against 1024 on this image
isolates the length, which is the axis the defect lives on.

The reads themselves are two debug-block register accesses inside the window -
one cycle counter read and one write clearing the stall counter - and no cached
memory is touched there. Every accumulator store happens **after** the peripheral
is enabled and the fence has run, which is outside the window that must not be
widened. That placement is the whole reason this can be in the arming path at
all.

`LSUCNT` **is eight bits and wraps at** 256 **stall cycles.** An arming that reads 255
is counted in `lsu_sat` and its total is a floor rather than a figure, which is
why that count is published beside the others instead of being left for a
reader to wonder about.

**Left at** 1 **while** 512 **bytes is unsorted**, which is also why the firmware version
is parked. Set it to 0 to get the uninstrumented layout back; it is kept either
way, like X8H7_ARM_ONCE above, because the question returns whenever this
transport is changed.

## Arming order

Arm one exchange: abort whatever the peripheral was doing, start both engines,
declare the length, then enable the peripheral and let the engines fill the
queue before any clock arrives.

**Called from the interrupt.** Everything here is register writes and `dma_reload`,
which exists so a configured channel can be given a new address and length
without reconfiguration. `dma_config` is not on this path; it runs once at
init.

**The order is the whole point, and it is now the vendor's order.**

Taken from `HAL_SPI_TransmitReceive_DMA` in the vendor's own driver for this
part, which does: start the receive engine, start the transmit engine, set the
transfer size, then enable the peripheral **last** - and sets `CSTART` only inside
`if (hspi->Init.Mode == SPI_MODE_MASTER)`.

**Why this order works.** A peripheral-mode transmit engine cannot move a byte
until the peripheral is enabled, because the request that moves each byte comes
from the peripheral. So with both engines already started and their requests
already enabled in CFG1, enabling the peripheral is what releases the first
request - and it is served immediately, while the controller has not yet
asserted slave-select, let alone produced a clock edge. The queue is therefore
full before the first edge without anything being written by hand.

**What was here before, and why it went**

This function used to enable the peripheral **first**, write the exchange's first
byte straight into the transmit register, and give the engine `len - 1` bytes
starting at the second. That existed to fix a real measured failure: an even
earlier version started the engines and then enabled the peripheral and
immediately set `CSTART`, which left the queue empty at the first clock -
thirty-five exchanges, under the document's two-phase exchange, every header
arriving complete and every payload short.

**Measured** 2026-11-29, first hardware run: the primed version moved **nothing.** Both
engines sat at their full remaining counts with their enable bits set, the
receive buffer was all zeros, and 24 slave-select edges were counted. See
docs/**measured**.md.

The prime was a patch for a window that the old ordering created. Enabling the
peripheral before the engines are running is what leaves the queue empty;
arming first removes the window, so the hand-written byte has nothing left to
fix and the engine gets the whole buffer.

`CSTART` **is not set here at all.** The vendor's driver sets it only for a
controller, and the reference header describes it as "Start effective transfer
on wire for Master configuration". A previous comment in this file asserted the
opposite - that in peripheral mode it is a gate the hardware needs before it
will look at the clock - and that claim had no support in the vendor's code,
which never sets it for a peripheral.

## The instrument must be defined

**The instrument must be decided, not assumed absent.**

`#if X8H7_DWT_LSU` on an **undefined** identifier is 0 in C, silently - and the
first version of this put the define 400 lines below here, beside X8H7_ARM_ONCE
where it read naturally. Both brackets compiled out, the build was clean, the
link ran normally, and the verb reported `arm_n 0` as though nothing ever
stalled. An instrument that reports zero because it is not there is the false
clean this tree keeps paying for, so the condition is asserted rather than
trusted.

## Aborting the peripheral

**Abort.** Not just clearing the enable bit.

`SPI_AbortTransfer` in the silicon vendor's driver clears the enable bit, **gates
both engine requests**, and clears every status flag. This path used to do only
the first of those, and left the request lines enabled permanently from
initialization - so the peripheral could be asserting a stale request while the
engines were being reloaded underneath it, and a flag latched by the previous
attempt was never cleared by anything.

**One access per register, not one per bit.**

Every LL_SPI_* helper above was `SET_BIT`/`CLEAR_BIT`, which is a read, a mask
and a write. Twelve of them touched three registers, so eleven of the twelve
reads were re-reading a register the line before had already had. Read off the
disassembly of m7-32-28073af.elf: twenty read-modify-writes on this peripheral
per exchange, of which thirteen reads and twelve writes were redundant. The
whole arming path measures 1392 core cycles, which is 14.3% of a 32 MHz core at
the 3295 exchanges a second this link runs at.

**The three registers are not the same kind**, so they collapse differently and the
difference is the correctness argument:

**Ifcr** is write-to-clear - every bit is write-only and a read returns zero
(reference manual, SPI/I2S interrupt and status flag clear register). So the
seven clears were each reading zero and **or**-ing one bit into it, and one **write**
of all seven masks is exactly equivalent. There is no bit in it whose previous
value matters, which is what makes a plain write safe here and unsafe for the
other two.

IER and CFG1 hold live state - CFG1 carries the data size, the queue threshold
and the check width, and IER carries interrupt enables this path does not own.
Both keep a read-modify-write, one each instead of three and two.

**Order does not matter among the flag clears**, although the comment this replaces
said they followed the silicon vendor's abort "in the same order": they are
independent write-to-clear bits and one store clears them in the same cycle.

## Reset after an overrun

**After an overrun, reset the peripheral before arming it.**

The abort above clears `SPE` and both request enables, and that is not enough
after an overrun: the receive request can stay held with nothing to read, and
every arming below is then drained before the controller clocks. Only a reset
of the block clears it. See `spi_ovr_since_arm`.

The reset returns every register of the block to its reset value, so
`program_peripheral` writes back what `configure_peripheral` set at start; the
request enables, interrupt enables and transfer size are written below, by this
function, on every arming anyway. The block's bus and kernel clocks, and its
pins, live outside it and are not touched by its reset.

**It widens this arming**, which the comments below say must not be widened, and it
is done anyway because the exchange that overran is already lost. Whether the
wider arming costs the exchange after it as well is not measured; `spi_resets`
and the check-error count beside each other will say.

## The engines count bytes

**The two units, converted once and named.**

`dma_reload`'s size argument is in **bytes** - Zephyr's own documentation says so -
while the peripheral's transfer-size register counts data frames, which are
words at a 32-bit width. Both were given `a->len` and both took 63 at the
fallback: the register was right and the engines moved 63 bytes of the 252 they
had to. The transmit engine then underran within the first burst, the exchange
never completed, and the controller read 252 zero bytes with a check field of
zero.

## No stall stores in the arming

**Nothing of the stall path's is touched here, and that is deliberate.**

0.1.10 cleared `stall_frozen_passes` and `stall_last_valid` at this point,
between the transfer size and the enable below, on the grounds that a fresh
exchange has no frozen history. It cost 512 bytes its data.

**Measured** 2026-12-05 at a 32 MHz core and a 12.5 MHz bus, five runs each in the
same 1.5-second window: 0.1.8 took 0 bad checks of 1454, and 0.1.10 took 4 to
47 of about 1400 - between 0.28% and 3.29%, with the stall path's own counters
**Flat**, so the verdict never fired and the cost was in the arming rather than in
the recovery.

**Why two stores could do that.** Both are to statics that nothing else touches
between polls of the idle thread, 50 milliseconds apart, so their cache lines
are cold on every arrival here - two line fills from a 32 MHz bus inside the
one window this function says must not be widened: "a full reconfiguration
between exchanges does not finish before the controller's next falling edge, so
the exchange after it opens with an unarmed engine."

**And the invalidation was not needed anyway.** A new arming reloads the
outstanding count to the armed value, so the next poll takes the `first >=
armed` branch in `stall_reason` and clears both counters there - on the
thread's own time, where a cache miss costs nothing. The only case the stores
covered is a fresh exchange that has already clocked down to exactly the
remaining value the previous poll saw, and `stall_last_armed` below covers that
without spending anything per exchange.

## Arm or park

**Arm, or leave the engine idle because there is nowhere to put an exchange.**

**Every arming goes through here**, from the completion handler, from the consumer
when it frees a slot, and from the stall recovery - so the two things that must
happen at an arming boundary and nowhere else both happen in one place.

**The first is the park**, and it is what makes "no packet is dropped" a property
of the code rather than a hope. An exchange can only arrive in a slot the
engine was armed into; armed with no slot free, the bytes would have to be
thrown away on arrival. So nothing is armed: the controller is already being
held off, it waits without a bound, and the transfer does not happen until this
side has room for it.

**The second is the carve.** The length in force may have changed in the arming
just computed, and the arena has to be divided for it before anything is armed
at it. Only a **fall** can arrive here unarranged - the fallback and the idle-run
revert both go down, and a slot larger than the length in force is safe, so a
division that cannot be made now is simply retried at the next arming. **A rise**
is arranged in `x8h7_command_exchange`, which refuses a length the arena cannot
serve, and the state machine holds the rise back until the ring is empty - so
when one arrives here the division is free to move every slot.

**Called with interrupts off**, always: from the completion handler, which has them
off by being it, and from the consumer under its own lock. Two armings of one
peripheral at once tear down a transfer that is still running, which leaves the
engines reloaded under a live exchange and nothing crossing afterwards in
either direction.

## Re-dividing at an arming

**The arena is re-divided here, again, and the history is the point.**

This comment used to read "**the arena is not re-divided here, and that is the
whole point**", while the header above this function went on listing the carve as
one of the two things that happen at an arming. The header was the remnant and
the body was current: the re-division was taken out by `5effd78` on 2026-12-02
after it cost two rungs of a sweep and three wrong explanations, because every
way of making the division safe needed the rings idle, every way of waiting for
that took exchanges, and the far end gave up first.

**It is back, and not because that reasoning was wrong.** It was right about the
version it describes, which **waited.** This one never waits: it asks both rings,
takes a refusal as an answer, counts it and moves on. What makes the retry
worth having is that the boot-time division for the ceiling yields a depth of
two, and `x8h7x_rx_hold` holds the controller off below two free slots - so
that depth asserts back pressure on every exchange, for ever, at every length.
`flow_holdoff` and `exchanges` were measured **equal** on 2026-12-06.

See `recarve_for_length` for the two things that changed after 2026-12-02 and
make the retry defensible rather than hopeful.

**Rises only from here**, which is the argument above read back: a fall cannot
succeed in a completion handler, so asking for one is a carve plan and two
refused calls per arming. 22193 of those were counted in one ladder before the
zero below was passed.

**A carve moves the ring to slot** 0, **and the arming has to follow.**

`a` was filled by the ring before this call, with the slot indices in force
then. A carve resets both rings to slot 0 and places only the slots of the new
depth, so an index the arming still holds can name a slot the new division does
not have, whose address is left over from the old one.

Measured 2026-12-07, rising from 32768 to 65536 bytes: the arming kept index 3,
`rx_slot_at[3]` still held its 32768-byte place at 96 KB into the arena, so a
65536-byte receive armed there ends 32 KB past the arena, over the thread
objects and kernel timeouts that follow it. The system work queue was found
halted on an unaligned-access fault. A rise from 256 hid it, because every slot
of that division starts low enough for 65536 bytes to end inside the arena.

## Holding off on a park

**And the controller is told**, which the park did not do and which cost a sweep to
find.

A park leaves nothing armed. A controller that has not been held off clocks an
exchange into a peripheral with no engine behind it, gets nothing back, and
counts a bad exchange - eight of those and its own idle run drives it to the
fallback length, which is the one state neither end can recover from by itself.

**Measured** 2026-12-02 at the 120 MHz rung: every length above 256 was refused
with "this end reads 256 after being set to 512", because the park taken to
re-divide the arena for a longer exchange made this side deaf for exactly the
window in which the controller was switching to it. At 480 MHz the same window
existed and was short enough to survive, which is how a nine-length sweep
passed over it.

The line is honored without a bound since driver patch 0019, so a controller
told to wait does wait, and the window stops being visible to it at all.

## Completion drives the cycle

Slave-select went high: an exchange ended.

**How many bytes moved is read from the peripheral**, not assumed from what was
armed. The remaining-count register is what told us, on hardware, that a
previous design had caught three of four header bytes - and a transport that
assumed four would have reported a clean exchange of garbage.

**Completion drives the cycle.** **The pin edge only reports.**

The peripheral raises end-of-transfer when it has moved the frames it was armed
for, and **that** is what hands the buffer up and arms the next exchange. It cannot
fire part way through a transfer, because it is the end of one.

**Why it is not the pin edge any more.** It used to be, and that was the defect.
Measured 2026-11-29: the handler ran on chip-select release and its first act
was to abort - and 217 of 336 times the controller had **already** asserted chip
select for the next transfer before the handler reached its first register
read. So each exchange was torn down while the following one was running,
forever. Proved by arming once and touching nothing afterwards: a full 256-byte
exchange completed both directions with a valid header and end-of-transfer set.
See docs/**measured**.md.

**What the pin edge is still for.** **A short** exchange - the controller releasing
chip select before the agreed length - never raises end-of-transfer, so
completion alone cannot see it. The edge handler counts those. It does not
abort and does not re-arm, because that is exactly what destroyed the link.

**That gap is now closed**, and the note it replaces was right about where the fix
belonged and wrong about what would trigger it. It said recovery "belongs on
the thread with a timeout, where it can act on a stall it has confirmed rather
than on an edge it has misread" - correct, and the edge count turned out to be
unusable for a second reason: in a genuine stall no edges arrive either,
because nothing is clocking, so the count reads the same as for a quiet link.
What discriminates is the peripheral's own outstanding-frame count sampled
twice. See **the stall path** below.

## The arm-once measurement

X8H7_ARM_ONCE - **A measurement, not a mode.** Leave it 0 for normal operation.

Set to 1 and this handler only counts: it does not read the counters, does not
abort, does not re-arm, and does not touch the peripheral at all. One exchange
is armed at startup and then left completely alone.

**What it separates.** After four images the receive path had never captured a
frame - `RXP` clear, `RXPLVL` zero, `OVR` clear, receive buffer all zeros -
while the application processor's controller was clocking 256 bytes per
transfer, thousands of times, with no errors of its own. Two explanations
remained and no register could tell them apart:

```
the peripheral cannot receive in this configuration at all
the peripheral can, and this handler destroys each transfer
```

With this set to 1, nothing of ours runs during or after a transfer. If the
receive buffer then holds a real superframe header, the peripheral was always
fine and the arming path is the fault. If it stays zero, the fault is in the
configuration and the arming path was never the problem.

It is kept rather than deleted because it is the only way to ask that question,
and the question will come back whenever this transport is changed.

## Counting slave-select edges

**Counting slave-select edges costs** 196,500 **interrupts a second, so it is off.**

The controller negates chip select once per 32-bit word. That is its
configuration, read out of its own registers on 2026-12-05 - `CONREG` holds a
burst length of 31, so one burst is one word, and `CONFIGREG` has `SS_CTL` set,
which negates the line between bursts. Counted at both ends of a 256-fold span
of length to be sure of what the bit does: 63.99 rising edges an exchange at
256 bytes against 64 words, and about 17,200 at 65536 against 16,384.

`nss_edges_n` is incremented in exactly one place, inside the handler, so its
delta is a count of handler **entries** rather than an estimate from the wire.
Measured with the generator armed at the fallback length: 373,385 entries in
1.9 seconds, which is 196,500 a second, and about 318,000 at the ceiling
against a bus-imposed limit of 12.5e6/32 = 390,625.

**What one entry costs**, from the disassembly of the image that was running. The
handler itself is five instructions and cheap. The path is not: the slave
select is PA15, so the group service routine is EXTI15_10, which **loops** over all
six lines in the group - and line 15 is the last of them, so every entry walks
the whole group. Each iteration calls `stm32_exti_is_pending`, which takes and
releases a **hardware semaphore** shared with this part's second core before
touching the pending register. Thirteen blocking peripheral reads and eight
writes per edge, so hundreds of cycles, against this file's own measured 1360
cycles for `arm_exchange` and its twenty-odd accesses.

**And it cannot do the job it was written for.** The handler exists for "the
controller releasing chip select before the agreed length, which raises no
completion at all" - but the controller releases after every word
unconditionally, so a release carries no information about an exchange ending
early. The peripheral is in software slave-select mode and ignores the pin,
which is why a 65536-byte transfer survives 16,384 negations and why
`short_exchanges` stays 0 through all of them.

**So it is a switch and not a deletion**, for the reason this project has written
down about configuration: the off form keeps the reasoning where a reader will
meet it. Set it to 1 to get the counter back for a diagnosis; `X8H7_ARM_ONCE`
needs the edge too and turns it on by itself.

**What turning it off predicts.** The edge rate does not fall with the core clock,
because the bus clock sets it - so a slow rung pays the same interrupt load out
of fewer cycles. At 400 cycles an entry this wants more than a 64 MHz core can
supply.

**That prediction had nothing left to predict**, corrected 2026-12-05. It was
written as "480, 240, 120 and 64 MHz are swept while 32 MHz answers nothing
with its wire healthy", and that was the state on fw 0.1.7. The envelope sweeps
of 2026-12-04 put 480, 240, 120, 64 **and** 32 MHz at 54 points each, every one of
them carrying all nine lengths at all six bus clocks - on fw 0.1.8, which
configured this interrupt. So the rung this switch was aimed at was already
working with the handler present, and the arithmetic above over-predicts what
an edge costs by an amount nothing here has measured. The envelope's edge is 24
MHz.

**What was measured after the removal**, at 480 MHz: the exchange rate moved 0.4%
and the return path collapsed to the same size and shape. The switch is kept at
0 for the idle time it returns, not because it fixed a rung. docs/**measured**.md,
2026-12-05, carries both cells.

## Where the edge switch is defined

**The edge is wanted by two things**, so the brackets test this rather than either
switch alone: the counter above, and `X8H7_ARM_ONCE`, whose measurement mode
counts the edge instead of counting completions.

**Defined here, below both switches and above every bracket that tests it.** The
first version had the define at this point and a bracket on it four hundred
lines earlier, which compiled out silently - `#if` on an undefined identifier
is 0 in C. The off form built and ran correctly anyway, because the accidental
answer and the right one were both 0; setting `X8H7_NSS_COUNT` to 1 failed the
build in one go and is how it was found. There is an `#error` on it beside the
handler for the same reason `X8H7_DWT_LSU` has one.

## Counting check errors for any field

**Any check field**, for the same reason as the setup in `configure_peripheral`:
this read `== X8H7_CHECK_FIELD_CRC16` while the 32-bit field was selected, so
the counting compiled out.

**The two sites failed differently and that is why both survived.** With the setup
compiled out the unit was off and the controller saw a check word of zero,
which was loud. With the counting compiled out the unit is on and correct - the
registers show a 32-bit check, the right polynomial and both all-ones init
patterns - and the only consequence is that `check_errors` can never leave
zero. The error count is the quality figure printed beside every rate in the
sweep, so a counter stuck at zero has a reader conclude the wire was clean at
every length and every clock in the table.

Found by deliberately mismatching the two ends' lengths and watching the
controller count errors while this end counted none.

## The thread stack

**The stack goes in the tightly-coupled memory too**, because every local in the
framer's loop and every call frame on the way into it lives here. A path placed
in that memory for its data and its instructions, running on a stack in the
bus-side memory, would still take a cached access per local - which is most of
what the inner loop touches.

Z_KERNEL_STACK_DEFINE_IN rather than K_THREAD_STACK_DEFINE, which takes no
section argument, and rather than Z_THREAD_STACK_DEFINE_IN, which looks like
the obvious choice and is declared only when CONFIG_USERSPACE is set. Without
userspace a thread stack and a kernel stack are the same object, and this is
the variant that exists in that configuration.

It being absent did not read as absent: the compiler parsed
`Z_THREAD_STACK_DEFINE_IN(slave_stack, SLAVE_STACK, ...)` as a function
declarator and complained about a numeric constant where it wanted a
parenthesis, forty-five columns into a line whose real problem was a missing
definition.

**Noinit**, not bss: a stack has nothing to initialize, and zeroing it at boot
would be work for no reason.

## Lengths in the builder

**Three lengths, and this function needs two of them in bytes.**

`x8h7x_exchange_words` reports the **transferred** length in words. The builder
writes bytes, and it must not write into the last word - that is the check
field, which the peripheral fills from its own register after the engine has
read everything else.

Both of these were wrong at once before the accessor was renamed: the word
count was used as a byte count, and the region subtracted only the header. So
the builder was handed a capacity of 64 where it had 256, and whatever it did
write would have run over the check word. Either alone fails every exchange.

32 **bits, and in** 16 **this was right by accident at the ceiling.**

At 16384 words the length is 65536 bytes, which is 0 in 16 bits, and 0 - 4 - 4
wraps to 65528 - which is exactly the right region for a 65536-byte exchange.
So the builder produced correct superframes at the ceiling through two
canceling overflows. Widened so the number comes from the arithmetic rather
than from the wrap, because the next length added to this ladder has no reason
to be so lucky.

## The startup build

**A length that cannot hold a header and a check word is not a length, and this
is reached at every startup.**

`build_into(0)` is called **one line before** `x8h7x_init`, because the controller
may clock an exchange the moment the peripheral is armed and init is what arms
it - so slot 0 has to carry a superframe before then. At that point the
transport still reports 0 words, so `in_force` is 0 and the region below
underflows.

In 16 bits that underflow wrapped to 65528, which is a plausible region and -
because a slot is exactly 65536 bytes - a memset of it stayed inside the arena.
The fault was therefore invisible for as long as these two were narrow.
Widening them for the ceiling turned it into a memset of 4294967288 bytes
before the link had started: the part came up idle, clocked 252 zero bytes with
a zero check field, and answered no verb. Measured 2026-12-04, twice.

So the guard is explicit rather than left to a type's width. The buffers are
zeroed bss, so a header declaring no payload is a complete and correct empty
superframe for this one call.

## The cost of clearing the region

**This one call is the measured per-byte cost of a build**, and the reason
m7/prj.conf asks for speed over size. Under `-Os` picolibc compiles its
`__OPTIMIZE_SIZE__` branch - four instructions and one byte an iteration - and
the `bld us/x` column of docs/returnpath.md gives the marginal cost as 8.33 ns
a byte at two independent length steps, which at 480 MHz is 4.00 cycles a byte.
At the ceiling the region is about 65280 bytes and that is 262144 cycles an
exchange.

**A hand-written word-wide fill here does not work**, and was tried: the compiler
recognizes a zero-fill loop and turns it back into a call to `memset` - into
**Two** calls, in fact, once it splits the aligned middle from the ends. The fix
has to be in `memset`.

## Declaring what was built

**Declare what was built, not the maximum.**

This used to always declare the full region, on the reasoning that a constant
declared length keeps the arming free of any dependence on the bytes just
received. That reasoning does not apply: the arming uses the peripheral's
transfer size, which is constant regardless, and the declared length only tells
the other end how many payload bytes to parse.

And always declaring the maximum made every frame illegal. The application
processor's driver bounds the declared size at `X8H7_PKT_SIZE`, which is the
exchange less **eight** - 248 at this size - while the full region is the exchange
less the four-byte header, 252. So every frame this side built declared 252 and
was discarded by the driver's own header check:

```
x8h7: header claims 252 bytes, buffer holds 248, discarded
```

Found 2026-11-29, by the header validation this project added to that driver,
which counted 177 discards before anything else noticed - see docs/**measured**.md.

Declaring the real length also means the other end parses only the subframes
that exist instead of walking the whole region.

## Locking the thread's calls

The thread's way into the exchange state machine, with interrupts held off.

**Why a lock is needed where the header says none is.** `x8h7x_exchange_done` is
documented as interrupt-safe because it takes no lock and touches only its own
struct. That is true and it is not sufficient: the **thread** touches the same
struct, and the fields overlap exactly. `pending_bytes` and `pending_delay` are
written here and cleared in the completion handler; `idle_run` is a
read-modify-write here and a plain store there.

**What goes wrong without it** is not corruption, it is a dropped recovery. A
completion landing in the middle of `note_invalid` can clear the fallback this
side just staged while the revert stays counted - so the counter reports a
return to the fallback that never happened, which is the one mechanism the
whole scheme depends on and the one number that would say it failed. An
increment of `idle_run` can be lost the same way, delaying the recovery instead
of dropping it.

These are short - a handful of stores - so holding interrupts off across them
costs less than one byte's wire time at any clock this link runs.

## The stall path

**The stall path**, which is the only thing that can recover a link whose exchanges
have stopped rather than gone wrong.

**What stalls, and why nothing else sees it.** This peripheral is configured for
software slave-select management, so it shifts on the clock and the exchange
ends when the armed frame count has moved - it does not resynchronize on a
chip-select edge. Armed for more frames than the controller goes on to clock,
it simply waits, with frames outstanding and no end-of-transfer. The completion
handler never runs, so the thread is never woken, so every detector that counts
completed exchanges counts nothing. A run of zero invalid exchanges is not a
healthy link here; it is equally a link that has stopped.

**And the wait is circular**, which is why it cannot clear itself. The controller
clocks an exchange when this side asks for one, and this side asks from the
thread - which is blocked. So a stalled peripheral needs clocks it has no way
to request.

**Why the slave-select edge count is not the trigger.** It was the obvious one and
it cannot work. Edges advancing says the controller finished some transfer; it
says nothing about whether one is running right now, and the edge handler's own
note records that the next transfer is usually already under way by the time it
runs - 217 of 336, measured. Re-arming on that would tear down live transfers,
which is the defect this file was restructured to remove. Worse, in the genuine
stall **no** edges arrive either, because nothing is clocking - so the edge count
reads identically for a stall and for a quiet link, which are the two states
that must be told apart.

**What does discriminate:** the peripheral's own outstanding-frame count, sampled
twice. It is the same register the completion handler reads.

```
remaining == armed, twice      nothing has been clocked into this
                               exchange. A quiet link. Leave it alone.
remaining falling              frames are moving. Leave it alone; this
                               is the case that must never be touched.
remaining < armed, unchanged   part of an exchange arrived and then the
                               clock stopped. Confirmed stall.
```

## The frozen-count limit

**How long a frozen outstanding count is given before it is called a stop.**

**The fault this closes**, measured 2026-12-04 and recovered only by a reflash.
Returning from 65536 bytes to the fallback, the coprocessor was left armed for
16383 words while the controller clocked 64. Nothing completed, so no
completion arrived to arm the next exchange; neither end's idle run could
advance, because advancing one needs an exchange to finish. The controller's
`transfers` showed no delta at all over two seconds and the link never came
back.

**What held it there** was the chip-select test below, which returned "paused,
leave it alone" with **no bound.** That verdict is right for the case it was
written for and there is no bound at which it stops being right, because a
pause the controller will end is a pause this side must wait out however long
it lasts - so the bound cannot be a time.

**The bound is progress, not time**, and that is what this gets right where the
withdrawn attempt did not. A refill pause ends by itself: the count resumes
falling. So the question is not "how long has it been paused" but "has it moved
since the last time anybody looked" - and these polls are 50 milliseconds
apart, which is four orders of magnitude longer than a queue refill. Eight
consecutive polls with no movement is four hundred milliseconds in which an
engine that was going to resume has not, at any core clock and any bus clock
this link runs.

**Why the first attempt at a bound regressed**, since it used this same eight. It
bounded the chip-select branch and then called `x8h7x_note_stopped` on every
firing, and that function spends a credit from the settling window. During a
legitimate change to 65536 bytes the frozen condition genuinely obtains,
repeatedly, for as long as the controller has not followed - so the window's
256 credits were spent (261 were counted), the length reverted before the
controller could follow, and 65536 bytes stopped establishing three times out
of three. The bound was not the error; spending the settling window on a
condition that recurs every poll was.

So recovery here is decoupled from the window: a frozen count re-arms and asks
for a clock, and the length is only abandoned once a **run** of recoveries has
produced no valid exchange. See X8H7_STALL_GIVEUP.

## The stranded limit

**The same test while the controller still holds the transfer**, and it waits
twenty-five times as long because being wrong here destroys an exchange.

Chip select asserted means the exchange is **live:** re-arming calls dma_reload,
which disables the stream, so the transmit engine stops supplying words while
the controller is still clocking. The controller then receives a tail this side
never sent and a check field computed over a different extent.

**Measured**, 0.1.9's first form, 32 MHz: ignoring the level entirely produced 533
short exchanges, 544 transmit underruns and 535 check errors in one sweep - one
event counted three ways. 512 bytes took it worst at 1.4% of checks bad,
against 0.000% on 0.1.8 over enough traffic to have seen it. 512 bytes is two
controller queue loads, so it has exactly one refill pause and that pause sits
in the middle of a short exchange.

Two hundred polls is about ten seconds. A queue refill is microseconds and the
pauses that broke the first form were inside 400 milliseconds, so this is three
orders of magnitude clear of both - and the fault it still catches needed a
human with a flashing cable, so ten seconds is not a cost worth trading data
integrity against.

## The give-up limit

**How many declared stops before the length itself is abandoned.**

Counted in **stops** - see `stall_stops` - and not in polls. Polls were tried and
restarted an idle link every few minutes, because the poll count survived the
early returns that mean "nothing is frozen" while the frozen run did not.

Each stop already costs the bound above it - eight polls with the line
released, two hundred with it asserted - so eight stops is between three and
eighty seconds of a link that re-arms, asks for a clock and gets nothing valid
back. That span is wide and it does not matter: what the limit has to separate
is a length change, which produces one or two stops before a valid exchange
resets the count, from a length the other end never follows to, which produces
them without end.

`x8h7x_note_stopped` **is called exactly once per run**, here, which is what keeps
the settling window intact. The window exists to forgive the mismatched
exchanges of a switch in progress; one verdict per run of recoveries is a
judgment about the length, which is what the window is meant to be spent on.

## The wedge limit

**And the last resort**, because the fallback is not guaranteed to reach the other
end either.

The fault above left both ends armed at different lengths with no exchange able
to complete. Going to the fallback is this side's half of the repair and it is
the right first move - but if the controller is itself stuck clocking something
else, no length this side chooses will produce a valid exchange, and before
this bound the only cure was a person reflashing the part.

So after this many unproductive recoveries the part restarts, leaving a note
saying why in a register the reset does not clear. The boot epoch already makes
a restart visible to the far end, and `whoami` reports the reason - so the
fault explains itself after the fact instead of being rediscovered as a dead
link. This is the same mechanism and the same reasoning as the mute limit
above; only the fault being escaped differs.

Twenty-four **declared stops**, which is three times the fallback limit above, so
every cheaper repair runs first and the fallback gets a long run of exchanges
to work before this is reached.

**Counted in stops because polls restarted an idle link.** The first form of this
counted polls spent frozen and cleared them only on a valid exchange, which on
an idle link never comes - so the count crept to its limit with no stop ever
declared and restarted a part that had nothing wrong with it, three times in
ten minutes. A stop cannot be declared on an idle link at all, because
declaring one needs the outstanding count **below** the armed count and frozen
across consecutive polls, and an idle link reads them equal.

A commanded hold is exempt below, exactly as it is for the mute limit, because
back pressure has no deadline.

## Withdrawing the wedge restart

X8H7_WEDGE_RESTART - **Withdrawn**, 2026-12-05, **and left as a switch.**

**The restart is off.** The counters above still count, so the condition stays
visible; nothing reboots the part.

**Why it was withdrawn.** It fired on an **idle** link at a 32 MHz core, parked at the
fallback with nothing driving it, and it did so repeatedly: boot epoch 148 to
151 in ten minutes on the first form, then within twelve seconds of boot on the
second. Every restart reason read "exchanges stopped completing and no length
restored them". The part had nothing wrong with it that a restart could help,
and a backstop that restarts a working link takes the link down on a schedule.

**Two forms were tried and both were wrong in the same way.** The first counted
**Polls** spent frozen and cleared them only on a valid exchange, which an idle
link never produces - so the count crept up while the frozen run itself kept
resetting. The second counted **declared stops**, which looked like the fix and is
not: every poll at or above the frozen limit returns STALL_STOPPED, so stops
and polls are the same thing once the limit is crossed, and a limit of 24 is
1.2 seconds rather than the minutes intended.

**What has to be understood before it comes back:** why a frozen outstanding count
below the armed count is being declared on an idle link at all. That is the
condition the stall classifier exists to detect, and on an idle link it should
not be reachable - `remaining == armed` returns early. Until that is answered,
any limit is a guess about a condition nobody has explained.

**The fault it was built for is still real:** the 65536-to-fallback return could
leave the part armed against a controller clocking a different length, and
before 0.1.10 that needed a reflash. The measurement is in docs/**measured**.md
under the sixteenth pass. It fired correctly for that once, which is why it is
a switch rather than a deletion.

## The mute limit

**A bound on how long this side may have something to say and be unable to say
it.**

In plain terms: the other side owns the clock, so this side gets a word in only
by raising its request line and being clocked. If something goes wrong such
that the line is down while a reply is waiting, this side is mute - and from
the other side the link looks perfect, because the exchanges it starts still
complete and still pass their check. It just gets no answers. Before this bound
the only cure was a person resetting the part by hand.

The idle timer above fires every X8H7_STALL_MS, so the limit is a count of
those wake-ups: 200 of them is about ten seconds of having a reply ready and no
way to announce it. Ten seconds is far longer than any legitimate wait - a
reply is built and announced inside one pass - and short enough that a bench
session does not lose an afternoon to it.

**Why restarting is the right answer and not a retry.** Being mute is not a state
this side can inspect from inside: every counter that would say which queue is
stuck is published by a verb, and a verb needs the channel that is broken. A
restart costs a second of traffic, returns the part to a state that is known,
and is counted - the boot epoch already makes restarts visible to the other
side, which is how this will be noticed next time rather than found by hand.

The reason is stored where a reset cannot reach it, so the part can say why it
restarted once it is talking again. See bootepoch.h.

## The outstanding count's floor

**One, not zero, is the floor this count reaches when it finishes.**

This test was `first == 0u`, and it is why an idle link declared a stopped
exchange on every poll for ever.

**Measured in two configurations, years apart in this project's own record, and
the floor is** 1 **in both:**

```
8-bit frames, TSIZE 256   CTSIZE read 1 - docs/MEASURED.md:1188
32-bit words, TSIZE 63    CTSIZE reads 1 - the twenty-first pass
```

So with the check field enabled the outstanding count stops at one rather than
at zero, and the last frame is the check unit's, which never passes the
memory-access engine - which is what this file already says about the armed
length being one less than the transferred length.

**And the manual says why it cannot be read between transfers at all.** `SR.CTSIZE`
is "Number of data frames remaining in TSIZE" and `CR2.TSIZE` is "Number of
data at current transfer": both describe the **current** transfer, and nothing
reloads CTSIZE when TSIZE is written. The vendor's own driver never reads it -
zero occurrences in 2600 lines of stm32h7xx_hal_spi.c - and decides "in
progress" from `CR1.CSTART`, which is a controller-mode bit this peripheral
never sets. There is therefore no in-progress signal available here, and
chip-select edges are not one either: a healthy 512-byte exchange was measured
at 22.7 releases.

**What this costs, stated:** a genuine stall with exactly one frame outstanding is
read as a finished exchange here and will not be recovered. That is accepted on
measurement rather than on taste - the test it replaces declared a stop on
every poll of every idle link, which restarted the part every few minutes until
the restart was withdrawn.

## Chip select decides the bound

**An unchanged count is not enough, and chip select is what decides.**

A count that has stopped falling has two causes and they want opposite
treatment:

the controller **abandoned** the exchange - chip select released partway - and the
peripheral is stranded armed for frames that will never arrive. Re-arming is
the recovery.

the controller **paused** mid-exchange - chip select still asserted - because it
has clocked everything its queue held and is refilling. Re-arming here calls
dma_reload, which **disables** the stream, so the transmit engine stops supplying
words while the controller is still clocking: the peripheral underruns, the
exchange is destroyed, and the controller receives a tail this side never sent
and a check field computed over a different extent.

**Only the second is reachable above the fallback, and that is why** 256 **bytes was
the only length that worked.** The controller's queue is 64 words - `fifo_size`
for this part in spi-imx.c - so a 256-byte exchange is exactly one load and is
clocked end to end with no pause. There is no instant at which a partial count
can sit still, so this path could never see one. Every longer length is two or
more loads and has a refill pause in the middle of every exchange, which this
read as a stop.

Measured 2026-12-04: commanding 512 bytes produced nine transmit underruns -
`spi_udr` - and nine short exchanges, the first of them armed for 63 words with
**One** word moved while the length in force was still the fallback. One word moved
is a stream disabled from underneath a live transfer, not an engine that could
not keep up.

**So the level chooses the bound, and it does not choose whether.**

Two attempts got this wrong in opposite directions and both were measured on
hardware.

0.1.8 returned "paused, leave it alone" for as long as the line was asserted,
with **no bound.** Returning from 65536 bytes that left the part armed for 16383
words against a controller clocking 64, nothing able to complete at either end,
and a person reflashing it.

0.1.9's first form read the level and let it decide **nothing**, treating a count
frozen across consecutive polls as stopped either way. That fixed the wedge and
broke the data: at 32 MHz it produced 533 short exchanges, 544 transmit
underruns and 535 check errors, which are one event counted three ways - this
side re-arming under a live transfer, exactly as the paragraph above describes.
512 bytes carried it worst, at 1.4% of checks bad against 0.000% on 0.1.8 over
enough traffic to have seen it.

**What the level is actually evidence of:** whether cutting the exchange now would
cut a **live** one. Asserted means the controller still holds the transfer, so
re-arming destroys it. Released means nothing is in flight and re-arming costs
nothing.

So the level sets how long to wait, not whether to act:

```
RELEASED, frozen 8 polls (400 ms)   nothing is live, so recovery is
                                    free. A refill pause cannot be
                                    here at all - it holds the line.
ASSERTED, frozen 200 polls (10 s)   cutting this costs an exchange,
                                    so the bound is three orders of
                                    magnitude past any refill, which
                                    is microseconds. Ten seconds of
                                    a frozen count under an asserted
                                    line is the wedge and nothing
                                    else.
```

Both ends of that are measured rather than chosen: 400 ms is where the refill
pauses of a 512-byte exchange live, and the wedge needed human intervention, so
anything under a minute is an improvement on it.

**Read raw, and low is asserted.** Fixed 2026-12-07.

This read `gpio_pin_get_dt(&nss) == 1`, on the belief that the device tree's
active-low flag would invert it. It does not: Zephyr applies that flag only to
a pin that went through `gpio_pin_configure`, which is what records it in the
port's `invert` mask, and this pin never does - see the note in
`x8h7_bus_start`. So the call returned the **physical** level, and a released line
read as asserted.

Measured on 0.1.12 at a 64 MHz core, returning from 65536 bytes to the
fallback: the peripheral was armed for 63 words with 50 still outstanding, PA15
read high in GPIOA_IDR, and `stall_paused` rose on every frozen poll. The
strand took the 200-poll bound, ten seconds, where a released line's eight
polls apply, and the verb sent after the return gave up after its two seconds.

**Every result that credits this level was taken through the inverted read**, from
the ninth pass onward, so each of those bounds was in fact applied to the
opposite level. docs/**measured**.md, 2026-12-07, says which results that touches.

## Announcing a reply when idle

Nothing is wrong: the link is either quiet or still moving, and both are fine.

**But ask whether this side has anything to say before going back to sleep**,
because going straight back is a deadlock and it cost this bench a day.

The application processor owns the clock. This side cannot send whenever it
likes; it raises a request line, and the other side then clocks an exchange in
which both directions cross at once. So there are only two ways a reply gets
out: raise the line and wait to be clocked, or ride an exchange the other side
started anyway.

Raising that line used to happen only at the **bottom** of a pass, and a pass only
begins when an exchange completes. Put those together on a link that has gone
quiet with the line down, and a reply that becomes ready can never be
announced: asking for the wire is the last step of work that only starts after
something has already been sent. A hand that goes up only when called on, and
is called on only when it is up.

Measured at a 32 MHz core and a 25 MHz bus: exchanges the other side started
completed and passed their check, so from there the link read as healthy, and
every question timed out because this side put nothing in them. Only a reset
cleared it.

One line of defense is not enough here, so the watchdog below bounds how long
this may last even if some other path reaches it.

**Not while an exchange is being clocked.** This wait is 50 ms, and one exchange
can outlast it: 65536 bytes at 6.3 MHz is 83 ms. Then the timeout lands inside
the exchange that carries the reply, `tx_waiting()` still counts that reply
because a slot is waiting until its exchange completes, and the edge raised
here makes the controller clock one exchange more as soon as this one ends.
During a return from a long length that extra exchange runs at the old length
into a part already armed for the new one: about 240 short exchanges, each
failing its check, and a stranded remainder for the stall path. Measured
2026-12-07, docs/**measured**.md.

Nothing is lost by waiting. A reply armed into the running exchange goes out in
it, and one queued behind it is announced at the bottom of the pass that
exchange's completion starts. The mute count is left where it is, because a
link being clocked is not mute.

## A hold is not being mute

**A deliberate hold is not being mute**, and the two look identical from here.

While this side is holding its own flow-control line down, the other side is
supposed to wait, and it is supposed to wait with no deadline - the handshake
says "not now" and promises nothing about when. Releasing may be a second or an
hour away. So nothing in this transport may time out against a hold, and a
watchdog that restarted the part during one would break the very property the
hold exists to test.

Today the verb that takes a hold caps it at 5 seconds and this limit is about
ten, so a hold cannot reach it. That is two unrelated constants happening not
to collide, which is not a reason - it is a coincidence waiting for somebody to
raise the cap. Stated here instead.

## Recovering from a stop

**A stopped exchange means the length is wrong**, so go to the fallback. A
peripheral that was never armed says nothing about the length - the arming
itself failed - so re-arm at the length in force and leave it alone. Falling
back there would abandon a length that may be perfectly correct for a fault
that was on this side.

**Through the policy layer, not straight to the fallback.** This read
`x8h7x_fallback(&xchg)` and was the path that reverted every commanded length:
during a switch the peripheral is armed for the new count while the controller
is still clocking the old one, so the exchange stops - and an immediate
fallback here beat the settling window that every other failure path respects.
Measured at 119 stalls in the 140 exchanges of one switch.

**One verdict per run, not one per poll.**

`x8h7x_note_stopped` spends a credit from the settling window, and the frozen
condition recurs on every poll for as long as the controller has not followed a
length change. Calling it each time spent all 256 credits during a legitimate
change to 65536 bytes - 261 were counted - and the length reverted before the
controller could follow, so the ceiling stopped establishing three attempts out
of three. That is the withdrawn attempt at bounding this, and the bound was not
what was wrong with it.

So a stop re-arms and asks for a clock, which is free and is what a switch in
progress needs, and the length is only judged once a **run** of recoveries has
produced no valid exchange. The run is reset by the first valid one. See
X8H7_STALL_GIVEUP.

**Counted here, and only for a declared stop.** An arming that did not finish is
STALL_UNARMED and fires on nearly every exchange at 32 MHz - 430 of 444 on the
image that measured it - so counting those would escalate on a link whose only
fault is running slowly.

## Invalidating in bytes

`done_len` **is in words and this call takes bytes.**

It read `ROUND_UP(done_len, XCHG_LINE)`, which at the 256-byte fallback
invalidated 64 bytes of 256 - a quarter - so everything past the first 64 bytes
was read from whatever the cache still held.

**Why nothing noticed.** The bus peripheral computes the check field over the
wire, so no code on this core reads a received exchange end to end; and every
payload exercised so far is a verb request of eight bytes, which lives inside
the first 64. It was found on the branch that computes the field here instead,
where the check covers all 252 bytes of the body: failures went from 4 in 958
exchanges on an idle link to 367 in 726 once real requests were driven,
because an unchanged buffer reads the same stale as fresh and only **new** content
exposes it.

So this is latent on this branch rather than harmless: the first payload longer
than 64 bytes that something on this core reads would get stale bytes.

## Freeing the slot after the parse

**The slot is not freed until the parse is done**, which is at the bottom of this
pass, and that is a change from what this transport used to do.

With two buffers the line was dropped **here**, before the parse, because holding
it through the parse would have idled the link for the whole of this thread's
work. That was safe only through an ordering nobody had written down: the
release happened as a pass **started**, so it also meant the previous pass had
finished reading the buffer the engine was by then armed into. Depth makes the
rule sayable instead - a slot is in use while it is being parsed, and the
controller is held off only when the ring is actually short of one - so at any
depth above the minimum the link is not idled at all.

## The length a slot was armed at

**The length this exchange was armed at**, handed over with the buffer, **not** the
length now in force.

They differ, and on every size increase. The interrupt applies a staged length
and then releases the semaphore, so this thread always wakes with the **new**
length in force while holding a buffer clocked at the **old** one. Asking for the
current length here computed a region of 1020 for a buffer that carried 256
bytes, and the parser then walked 768 bytes that were never clocked in this
exchange - stale content of a buffer sized for the maximum - and handed
whatever they decoded to a peripheral as subframes.

It is read off the peripheral's own transfer-size register in the completion
handler, so it is what the hardware was told to move rather than what any
software copy believes.

`carried` **is in words**, because it comes off the peripheral's transfer-size
register and that counts **data frames** - which are words at a 32-bit width. The
region is bytes, so it is four times that less the header.

The check word needs no subtraction here, unlike on the build side: the engine
never moved it, so the count the register reports already excludes it.

## Keeping a bad header's bytes

**Keep the bytes of a header that would not parse, because no counter can
substitute for them**

This is the branch that reverts 512 through 4096 under load, and
`docs/returnpath.md` records the mechanism as unexplained: those lengths
establish with zero shorts and zero underruns, so whatever fails them is here,
on exchanges that **completed** at the armed length and then carried four bytes
that are not a header.

A count cannot say which of those it is, and the candidates need different
fixes: a header shifted by a byte or two is a framing offset, all zeros is a
transmit side that was never fed, a plausible size with a wrong check is
corruption on the wire, and uniform garbage is a clock problem. Four bytes of
evidence separates them; four more counters would not.

**The first is kept as well as the last.** The first failure after a length change
is the one that explains the change; the last is whatever the link settled
into, and by the time anybody reads a counter the two are usually not the same
exchange.

## Declaring only real payload

Declared only when there is payload, because an empty frame is not an item of
traffic.

This end having nothing to say is ordinary: the exchange is full duplex and the
far end may be streaming into a side that has no reply to make. The right
content for this side is then an empty frame - a header declaring no payload,
which the far end reads as nothing to take - and that is already what the armed
slot holds, because the completion handler zeroes the header of every slot it
finishes clocking. So leaving it undeclared loses nothing: the next exchange
still clocks a well-formed empty frame, and the slot stays available to the
producer.

Declaring it cost the link instead. At the minimum depth the ring has one spare
slot, so one undeclared-payload frame counted as occupancy filled it;
`tx_waiting` asks whether any slot holds **payload**, so it then reported nothing
waiting and no request for a clock went out. With nothing clocked, no
completion freed the slot and no exchange published a receive slot, so this
thread ran no further pass - measured on the board at a 32 MHz core clock and a
25 MHz bus, where the link stopped with both rings idle, the flow line clear
and the request interrupt frozen.

## Enabling any check field

**Any check field at all**, not only the 16-bit one.

This read `== X8H7_CHECK_FIELD_CRC16` while the selection below it had already
moved to `X8H7_CHECK_FIELD_CRC32`, so the whole block compiled out and
`LL_SPI_DisableCRC` ran in its place. The peripheral then appended no check
word while the controller computed and expected one, and the registers said so
plainly once they were read: the check size left at its reset value of 8 bits
and the enable bit clear, beside a data size that had correctly become 32.

The width is chosen inside, from the selected field, so adding a third field
cannot silently turn the unit off again.

## Software slave-select

**Software slave-select, which is what the vendor's firmware uses.**

`SPI_NSS_SOFT` in `MX_SPI3_Init` of the vendor's own coprocessor firmware,
which runs on this board, on these pins, against this controller driver -
re-proved on 2026-11-29 by reverting to it and watching the link answer
immediately.

**What it changes.** With software management the peripheral does not gate shifting
on its slave-select input at all: it shifts on the clock, and the exchange is
bounded by the transfer size. With hardware management - which is what this
line used to select - the peripheral requires its own slave-select input to be
asserted before it will shift, and on this board it never shifted.

**Measured** 2026-11-29. With hardware slave-select: the peripheral enabled, pins
muxed, queue full, 24 slave-select edges counted, and both engines still at
their full counts with the receive buffer all zeros. Not one frame moved in
either direction. See docs/**measured**.md.

**The edge interrupt is unaffected.** It comes from the external interrupt
controller, which watches the pin independently of which peripheral owns it -
that was proved by the same measurement, where edges were counted while the
data path was dead. So this side still learns when an exchange ended and still
re-arms on it.

The vendor also leaves PA15 as a plain input rather than handing it to this
peripheral. That is consistent with software management ignoring the pin, and
is not required for the bus to work.

## The burst length is in bytes

**The burst length is in bytes, not in transfers**, and this was 1.

The framework divides the burst by the element size to decide between a single
transfer and a burst of 4, 8 or 16, and refuses outright when the burst is not
a whole number of elements:

```
if (z_burst % z_size != 0) { return -ENOTSUP; }
```

At a one-byte element 1 % 1 was 0 and the quotient was 1, so a literal 1 asked
for single transfers and got them. At a four-byte element 1 % 4 is 1, so the
configuration was **refused** - and the refusal is the whole failure that followed.
`configure_dma` returned -**Eio**, `x8h7_bus_start` gave up before `x8h7x_init`,
nothing was ever armed, and the part sat in the idle thread with no fault,
raising no request and driving nothing onto the bus. The controller then read
252 zero bytes every exchange, and the only symptom anywhere was a check field
of zero against a value that turned out to be exactly the check of an all-zero
buffer.

Written as the element size so the quotient is 1 whatever the width becomes,
which is what asks for single transfers.

## Byte length truncation at the ceiling

**This truncates at the ceiling and that is a known, open fault.**

At 16384 words the length is 65536 **bytes**, one past what 16 bits hold, so this
returns 0 and the exch verb reports a length of zero - which is why 65536 is
the one length tools/linklen.py still refuses while every length from 256 to
32768 carries the link clean. The negotiation itself counts words for exactly
this reason; it is the byte-valued copies of it that are too narrow.
tools/linkcheck.py already asserts the pair: the ceiling is past 16 bits of
bytes and the same length in words still fits.

**Widening this alone is not the fix**, measured 2026-12-04. Changing this return
and its three holders in main.c to 32 bits produced an image that answered no
verb at all - no reply to whoami, with zero check errors and zero resyncs, so
nothing was arriving rather than arriving corrupt. The cause was not found and
the change was reverted rather than left in. So the ceiling needs a pass of its
own that follows every byte-valued length through both trees, not a type change
at the accessor.

## The commanded hold

Hold the back-pressure line asserted for a while, on command.

**This exists because the mechanism is otherwise untestable from outside.** In
normal running the line is asserted between an exchange completing and the
thread collecting it, which at 480 MHz is a few microseconds against a transfer
roughly 1425 microseconds away - so the controller has never once found it
asserted, and its `flow_waits` counter has stayed at zero.

A reader of that zero would conclude the controller honors the line and has
simply never needed to wait. A controller with the pin misrouted, the polarity
inverted, or the wait optimized out reports the same zero, so nothing in it
supports that conclusion.

Holding the line deliberately for longer than one transfer interval forces the
question: the controller must either count a wait or start a transfer with the
line still asserted.

**It does not touch the handoff**, so no data is at risk while it is held - this
asks the controller to wait, it does not make this side unready. If the
controller ignores the line the link simply runs as it does today, which is why
this is safe to leave in a shipped image.

Bounded at five seconds, so a command that is never followed up cannot wedge
the link for longer than a person waits before looking.

## Releasing a hold on a timer

**A timer, not a poll in the thread loop**, and the first version got this wrong in
a way that made the test instrument lie.

Releasing the hold from the thread's own loop cannot work, because the thread
runs when an exchange completes or when its 50 ms stall wait expires - and a
held line is precisely what stops exchanges completing. So a commanded hold of
1 ms stayed asserted until the controller's own 2 ms bound expired, and every
short hold was recorded as a timeout. The branch the test existed to
demonstrate, a wait the line clears on its own, could not happen at all.

The mechanism being tested never had that circularity: its release comes from
the thread collecting a buffer that has already arrived, which needs no further
exchange.

## Refusing an unservable length

**A length the arena cannot serve is refused here**, and this is the only end of
the negotiation that can refuse it for this reason.

The arena divides into at least two slots at every length the protocol itself
allows, so today this refuses nothing - the largest length is 65536, which is
exactly one stride, and the arena is two of those. It becomes reachable the
moment the arena is made smaller or the minimum depth larger, and then it is
the difference between a refusal the operator reads and an exchange armed at a
length its slot cannot hold.

**It is a refusal and not a carve.** Carving cannot happen here: this runs inside
the verb dispatch, which runs inside the parse of the exchange that carried the
command, so a slot is being held at this instant and the ring would rightly
refuse to have its addresses moved. The carve happens in the completion
handler, at the arming where the new length comes into force - and the state
machine holds a **rise** back until the ring is empty, so that arming is one where
every slot can be moved.
