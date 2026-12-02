# What is left

Why this file exists: the list of open work had only ever been said out loud,
which means it survived exactly as long as the conversation it was said in.
Everything here is either a measurement that has not been taken or a defect
that has been located and not fixed. Anything already settled is in
`MEASURED.md` and does not appear again here.

Each item says what it is blocked on, because the blocking is the part that
gets forgotten and then rediscovered.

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

### The firmware's clock set path, which is now the only thing left wrong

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

### ~~Make the frame bigger, which is where streaming speed now lives~~

> **CLOSED 2026-12-01: the frame is not a lever, and this item's premise was
> wrong twice.** The whole section is kept because the sequence of wrong
> answers is the useful part — each was measured, and each was superseded by a
> better-conditioned measurement rather than by an argument.
>
> The final reading: the cost is **about 0.93 us per byte at 25 MHz with an
> intercept near zero**. There is no fixed per-transfer cost left to amortize,
> so enlarging the frame spreads nothing. 4096 measured **2.2% worse** than
> 1024. The ~62 us of genuinely fixed cost was already recovered by the
> 256-to-1024 move.
>
> **And the per-byte term is not what the text below assumes either.** It
> says "Direct memory access is already in use, so the overhead is setup and
> completion, not byte copying". Direct memory access *is* in use — confirmed
> from the interrupt counters, 1.82 memory-access completions per transfer
> with the controller's own interrupt never having fired once — so the
> per-byte cost is **not** the processor copying bytes. What it is has not
> been established; cache maintenance inside the mapping was the obvious
> candidate and is wrong by two orders of magnitude (32 cache-line operations
> cannot account for 594 us). **That is the open question, and it is now the
> largest single item on the link**: about 0.60 us per byte, roughly twice the
> wire cost at 25 MHz.
>
> **Separated into two terms on 2026-12-01, by sweeping both axes.** At one
> length, time
> against one-over-clock is a straight line whose slope is the bit-times the
> controller spends and whose intercept is everything the clock does not
> touch; one axis could never separate those, which is why the 0.60 was a
> single lump. From the three lengths that line describes to within 1% (1024,
> 2048, 8192): the controller spends **1.48 bit-times per bit the frame
> contains**, and the clock-free cost is **0.416 us a byte** with no
> measurable constant. At 25 MHz that is 0.320 us of frame bits, **0.154 us of
> dead clock time** and **0.416 us of work on this side** - total 0.890,
> predicting 1.124 MB/s against 1.089 to 1.143 measured.
>
> So three quarters of the non-wire cost will not move for any clock change,
> and the quarter that would is idle clock rather than work. The remaining
> question is narrower than it was: what the 0.416 is, knowing it is
> clock-free, not the processor copying bytes, and not cache maintenance. The
> full table is in docs/MEASURED.md.
>
> **And it is not Linux. Measured the same day, both cores.** Linux uses
> between 0.8% and 23% of one of its four cores across the whole table, so it
> has headroom everywhere. The coprocessor's exchange thread is at **99%** for
> most of it, and above the rate it can service it overwrites receive buffers
> it has not read - **four exchanges in five at 1024 bytes and 25 MHz**. The
> link runs at the rate that core can service rather than the rate the wire
> can carry, which makes the coprocessor the binding constraint and the unused
> flow-control line the lever. Its completion interrupt is a clean 26 to 35
> microseconds an exchange whatever the length.
>
> The exchange length became negotiable on 2026-12-01 so that this can be
> measured across both axes without a flash per point. Every figure below was
> taken at a length baked into two images.
>
> **Negotiation runs on the board as of 2026-12-01 and both directions of its
> failure are proved.** 1024 through 8192 were commanded and used with no
> revert and no stall; then a command was dropped deliberately and both ends
> reached 256 on their own — the coprocessor through its thread timeout
> (`stalls 8`), the host through a run of eight invalid exchanges — with the
> coprocessor running throughout and no reset. So the size axis is now swept
> from the host, and nothing below is blocked on a flash.

**The highest-value item in this file.** The per-transfer overhead is measured
at 216 us against 123 us of wire, and it is charged **per transfer, not per
byte** - so a protocol that moves 248 bytes at a time pays it 3900 times a
second. Direct memory access is already in use, so the overhead is setup and
completion, not byte copying, and it does not shrink by tuning.

```
                              now     1024 B    4096 B
at 16.67 MHz               732 kB/s  1436 kB/s  1873 kB/s
at 25 MHz                  832 kB/s  1868 kB/s  2677 kB/s
```

**Measured 2026-12-01, and the projection above is wrong.** 1024 bytes is now
running on both sides, and the transfer costs about **1122 us** against
491.5 us of wire - so **630 us of overhead where 256 bytes gave 216**. The
per-transfer cost grows with the frame, which is exactly the risk the table's
own caveat named. Measured engine rate went 755 to **913 kB/s**, about
**21%**, where the table projected 732 to 1436.

A two-point fit puts the growth near 0.54 us per byte, which added to wire
asymptotes around **980 kB/s** rather than the wire's 2083 - so 4096 and
16384 are worth far less than projected. **Two points cannot distinguish a
line from other shapes**, so the next move is a third point (512 or 2048, one
flash each) rather than planning from this. Full numbers in `MEASURED.md`.

**Closed 2026-12-01 with nine lengths and seven clocks, and no flash for any
of them.** The two-point fit's 0.54 us a byte of growth was close: the
measured total is 0.890 us a byte at 25 MHz, of which 0.320 is the frame's own
bits, so 0.570 is growth - and the asymptote it predicted, around 980 kB/s,
came out at **1089 to 1143 kB/s** across 1024 to 65532. The shape question
the caveat raised is answered too: the growth is a straight line in the
length, and splitting it by clock shows 0.154 us a byte of it is dead clock
time and 0.416 is clock-free. See the table entry in `MEASURED.md`.

**It also reorders the two remaining levers.** A faster clock cuts the 0.48 us
per byte of wire and leaves the 0.54 us of overhead untouched, so the clock is
now the larger lever rather than the smaller one - about 19% at 25 MHz against
the frame's remaining few percent.

**That per-transfer cost IS bandwidth, not a separate tax on it.** Stated by
the owner 2026-12-01 and worth having in the words that make it obvious:
setup time is what cuts bandwidth at small payloads, which is why 248 bytes
move 518 kB/s on a wire that carries 2083. There is no sense in which the
overhead and the throughput are different problems.

**REORDERED 2026-12-01: the check field and the clock come first.** The frame
raise was ready before either and the old order reflected that, but the clock
multiplies every figure in the table above, so measuring frame sizes before
settling the rate means taking every table twice. The gate and the table are
separate: patch 0007's four intervals are re-read after each change as a cheap
diagnostic, and the comparable tables are built once at the settled rate.
Driver patch 0009 - the check field's software half - is written and compiled
as of 2026-12-01 and is safe to carry applied, because the field is off by
default.

**And 1024 is as far as the vendor's parse path goes unchanged.** Found
2026-12-01: `pkt_parse` holds `x8h7_pkt_t p;` on the kernel stack, and that
type carries `data[X8H7_PKT_SIZE]`, so the stack frame grows with the
exchange. The running kernel reports `CONFIG_FRAME_WARN=2048`, a 16 KB stack
from 4 KB pages, and `CONFIG_VMAP_STACK=y` - so 2048 is the first size the
build warns about, 16384 is the entire stack, and an overflow hits a guard
page and panics rather than corrupting quietly.

**Driver patch 0010 moves that buffer off the stack, and measurement showed it
is not sufficient - the prediction that it removed the ceiling was wrong.**
Built at 16384 in both directions 2026-12-01: the frame in `pkt_parse` is
present with the buffer on the stack and gone without it, so 0010 does what it
targets, and **three other oversized frames remain** - `x8h7_h7.c:373` and
`x8h7_uart.c:625` at 16416 bytes, and the packet dump's own buffer at 8208.

**The coupling is the type.** `x8h7_pkt_t` carries `data[X8H7_PKT_SIZE]` and is
used as a stack local and as a per-device structure member across six modules,
so the exchange size is wired into all of them. A bridged peripheral's
subframe does not need to be exchange-sized. **So patch 0011 is to size
`x8h7_pkt_t` by a subframe limit of its own**, which makes the exchange a
bandwidth lever with no stack consequence anywhere, rather than moving six
objects off six stacks.

**And a second cap, independent of all of this:** `X8H7_UI_DATA_MAX` is
`1 * 1024` in `x8h7_ui.c`. Our streaming traffic goes through that byte pipe,
so a larger exchange carries our own payloads no further until that constant
moves too - a frame-size step taken without it would have measured a bigger
exchange carrying the same payload.

What shrinks it: our firmware serves only `0x09` and `0x0A`, so the modules
holding most of those sites need not be loaded at all. The practical remainder
is `x8h7_h7.c:298`, the dump buffer, and the byte pipe's cap.

The arithmetic ceiling is a 65535-byte exchange, from the two 16-bit fields,
leaving 65519 bytes of application payload. **The gain is gone well before
it**: above about 16 KB there is roughly 3% of the wire left while latency
grows linearly to 21 ms for one exchange, which every bridged peripheral read
would pay too. So 16384 is the largest size worth measuring, and the ceiling
is an argument for size negotiation rather than a target. Full table in
`MEASURED.md`.

- **~~What it needs:~~ no longer a pairing fixed at build time, as of
  2026-12-01.** It
  used to need the coprocessor's buffer and the driver's `X8H7_BUF_SIZE`
  changed **together**, in one change, because each side armed or clocked a
  compile-time constant. Both now hold the length as runtime state, so a size
  change is a verb plus a parameter write and a disagreement is recovered
  rather than reflashed.

  **The failure that made it a pairing is unchanged and still the thing to
  fear**: the two sides must agree at every instant, and when they disagreed,
  four bytes went out against a 256-byte transfer and nothing crossed in
  either direction - a dead link that cost a day to trace, because both sides
  looked correct on their own. What changed is only the cost of getting out of
  it. Note also that the coprocessor does **not** stall in every direction of
  mismatch, which that account assumed: with software slave-select management
  it is a clock counter, so it can concatenate several of the host's transfers
  into one exchange and complete normally on garbage.
- **Both sides are reachable:** the firmware builds here, is matched to the
  running revision, and flashes with no Linux downtime; the driver series is
  tracked in `kernel/x8h7/`.
- **Also worth doing, and nearly free:** ask for **25 MHz** rather than 20 in
  the device tree overlay. The module clock is 50 MHz and the controller only
  divides it, so 20 is served with 16.67 and 25 lands exactly. The overlay
  mechanism is proven - `tools/x8pstore.py` builds and installs one, and a
  bad overlay is skipped rather than fatal.
- **The projection is an upper bound, not a measurement.** It assumes the
  216 us does not grow with the frame, which is true of descriptor setup and
  false of the cache maintenance inside the mapping. ~~There is no size to
  sweep until the firmware changes~~ — **as of 2026-12-01 there is: the
  exchange length is a module parameter on the host and a verb on the
  coprocessor, so the size axis sweeps without a flash.** The caveat itself
  was right and for the wrong reason: the cost does grow with the frame, but
  not through cache maintenance, which is far too small to account for it.

### The throughput half of the measurement

**The remaining Stage 1 measurement, and the numbers around it are now
encouraging rather than alarming.** Corrected 2026-11-29 after counting
transfers instead of inferring them:

```
transfers a second, measured      2090      (2.00 per read, counted)
usable payload in a transfer       248 bytes
so a streaming floor of            518 kB/s
the converter's top rate           512 kB/s  MET by the slowest regime measured
four channels at 4 kSPS             64 kB/s  an eighth of it
request-reply, for comparison      259 kB/s  one payload per round trip
the wire ceiling at 16.67 MHz     2083 kB/s  so 26% in use
```

That 518 kB/s agrees closely with the **0.512 MB/s measured through the byte
pipe on 2026-11-24**, by a different route - that sweep used 1016-byte
payloads at 10 MHz where this uses 248-byte payloads at 16.67 MHz. Two
independent arrivals at the same number is the strongest thing here, and that
entry's reading of it was the more cautious one: at the converter's top rate
the link is fully committed, with nothing left for anything else on the bus.

An earlier version of this item divided by round trips and concluded the top
rate was not reachable. A round trip is **two** transfers, and in a streaming
pattern every transfer can carry a full payload, so the right divisor is
transfers. The 518 kB/s is a **floor**: those 2090 transfers a second were
achieved with a 731 us wait in the middle of every pair, which streaming does
not have.

- **What it needs:** no longer Stage 1.5. **Updated 2026-11-29: the byte pipe
  answers.** The verb table on the coprocessor's first core serves it, so the
  second core and its erased flash bank are not in the way - `whoami` crosses
  and returns, and `m7load.py gate` passes on it. What the throughput number
  still wants is a verb that returns a payload of a commanded size, so the
  sweep has something to vary; `stats` and `whoami` each answer at one fixed
  length.
- **What it would decide:** how much margin there is above the converter's top
  rate, and therefore where the reduction boundary goes. The question is no
  longer whether the link can carry it.

### Account for the rest of the 936 microseconds a read costs

**Not urgent, and no longer the Stage 1 question.** The "factor of 2.3
regression against the vendor image" was withdrawn on 2026-11-29: the two
images run different protocols - a two-phase header-then-payload exchange of
tens of bytes against our one fixed 256-byte transfer - so the round-trip
times were never comparable. Counted in bytes a second, ours moves about five
times what that image did. See `MEASURED.md`.

A read is **2.00 transfers of 256 bytes** with **1.00 interrupt**, counted
rather than inferred. The budget, each part measured:

```
measured round trip                                   935.8 us
  wire, two transfers at 16.67 MHz                    245.8 us
  the coprocessor's handler                            ~32 us
  three in-band thread wakeups                         ~89 us
  not yet accounted                                   ~569 us
```

- **Eliminated:** frequency scaling and idle states (no frequency driver
  exists, the deep idle state's usage count is zero, pinning moved 935.8 us to
  936.0 us); the coprocessor's firmware (32 us, from comparing three handlers
  of very different weight on the same Linux path); and the co-kernel in both
  forms - as "real-time is slower", which was unfounded, and as "three
  deferred in-band wakeups", which is a real mechanism worth about 89 us.
- **The remainder is very likely the controller driver**, and this project
  measured its efficiency on 2026-11-24: about 1.79 us per byte where 10 MHz
  allows 0.8, plus a fixed cost near 40 us per transfer. Carried to 16.67 MHz
  that closes most of the gap. **So the figure to attack is bytes per read,
  not latency** - and our fixed 256-byte transfer moves 512 bytes to carry a
  two-byte sample.
- **To settle it** needs per-transfer timing. `# CONFIG_FTRACE is not set`, so
  enable tracing the next time a kernel is built rather than as a job of its
  own. A write-only operation would also price one transfer without a
  turnaround, and the board's python is a trimmed build with no `fcntl`, so
  the clock's set cannot be driven from a script there.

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

### The coprocessor re-arms the receive buffer the thread is still reading

**Found 2026-12-01 by reading the buffer logic while explaining the drop
counter.** The completion handler captures `finished_buf = xchg.active` and
hands that index up as `completed_buf`. `x8h7x_exchange_done` flips `active`
only when the thread has a newly built outgoing buffer ready; with nothing new
to send it counts an **overrun** and leaves `active` where it is. `arm_active`
then arms `x->active`, which is the index just handed up, so the next
exchange's direct memory access writes into the buffer the thread goes on to
parse at `m7/src/x8h7_slave.c:1108` and `:1170`.

`overruns` read **58140 of 92135** exchanges, so this is the ordinary case.

**The check field cannot see it.** The field is verified by the peripheral
against the contents at completion; the contents change afterwards. So a torn
superframe can be parsed with a passing check and its subframes delivered.
That is the sense in which a checked transport with silent drops is
incoherent, and it is a correctness defect rather than a rate problem.

**The one-line fix has a cost that was deliberately avoided.** Flipping
`active` unconditionally removes the race, and the header already records why
it does not: the other set holds the previous superframe, so it would be
clocked out a second time. Trading a duplicate outgoing frame for the removal
of a receive race looks right, but it is a protocol decision and the
duplicate would need a sequence field or an idempotent reader to be safe.

### The received-frame path costs more than an exchange, so good frames are dropped

**Measured 2026-12-01.** With the exchange fixed at 1024 bytes and the clock
at 25 MHz, the coprocessor's cost per exchange runs 251 microseconds at 8
payload bytes and 934 at 1015, against a 933-microsecond exchange period - and
the drops begin exactly where those cross: 0% at or below 128 payload bytes,
33% at 256, 81% at 1015. Nothing applies back pressure, so the surplus is
discarded unseen by the sender.

Three costs, all in `shared/linkframe.c`: `linkf_rx_feed` appends one byte at
a time and calls `parse_front` after each, `linkf_crc16_update` is bit-serial
at eight iterations a byte, and `consume` does a `memmove` per frame removed.
About 173 microseconds for each additional 30-byte frame delivered, which is
roughly 11000 cycles on a core whose cycle clock reads 64 MHz.

Four remedies, cheapest first: flip the buffer (above); read the
flow-control line, which is wired, claimed at probe and never used; make the
framer table-driven and bulk-fed; and settle whether the coprocessor can run
above 64 MHz on this board, since the part allows 480 and this board runs no
phase-locked loop. The last is the largest lever and is a board question
rather than a code one.

**The last one is done, the same day, and it closed the drops.** The loop is
now fed from the internal oscillator - 64/8 = 8 MHz, times 120 = 960, over 2 =
480 MHz - so the unverified crystal never entered it. `cpu_hz` reads
480000000 and timekeeping was checked against real time to prove the hardware
followed the configuration. **Every drop cell went to zero** across 256 to
2048 bytes and 6.25 to 25 MHz; at a 1024-byte exchange the parse fell from
934 microseconds to 248 against a 934-microsecond period, so 27% of the core
with 3.8 times the headroom, and the completion interrupt from 26 to 35
microseconds down to 4.8.

Transfer times did not move at all, so this bought headroom rather than
throughput. The remaining three remedies are therefore tidy-ups rather than
necessities - except that the check value should become optional regardless,
which is the next piece of work.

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

### ~~The coprocessor's hardware check value does not match ours~~ — RESOLVED 2026-12-01

> **Fixed the same day it was found.** The register needs the polynomial's
> implicit leading term written out: the chip vendor's own driver computes
> `1 << ((crc_length >> SPI_CFG1_CRCSIZE_Pos) + 1)` and comments that the most
> significant bit is mandatory, so for a 16-bit check the register takes
> **0x11021**, not 0x1021. Writing the bare polynomial produced `0x0E73`,
> which a sweep of 12544 parameter and span combinations matched to no
> standard check of anything — the signature of a malformed polynomial rather
> than a disagreement about parameters. See `X8H7_CHECK_POLY_REG` in
> `shared/x8h7.h`.
>
> The check field has since run clean over 2850 exchanges at 25 MHz with zero
> errors, and `tools/x8h7-params.conf` ships `crc_enable=1`. **This matters
> beyond its own entry:** the negotiated exchange length is only safe with the
> check field on, because with it off a mis-framed link can still present a
> plausible header. An audit on 2026-12-01 read this entry as current and
> concluded `crc_enable=0` was the only operable configuration, which it is
> not.

**Found 2026-12-01, with both halves of the check field enabled.** The
instrument works: with the field on this side and off the coprocessor, every
exchange was refused and counted, `crc_checked` equal to `crc_errors` exactly,
which is a wire-format disagreement rather than corruption. With the field on
**both** sides the link does not carry at all - transfers complete and all 70
of them were refused:

```
exchange check field 0E73 does not match 3223 computed over 1024 bytes
```

- **the coprocessor reports no error of its own**, so the value we send is
  accepted and the failure is coprocessor-to-host only
- **not a byte order swap** - 0x3223 swapped is 0x2332
- three resets changed nothing, so it is not the desynchronization
  `x8h7-resync` repairs

**What it is blocked on: the reference manual.** The host computes
CRC-16/CCITT-FALSE over all 1024 exchange bytes and is pinned to the published
check value at probe, so this side is not in question. What the peripheral
actually computes over, with 8-bit data frames and a 16-bit check field, was
never read out of the manual - `HARDWARE_FROM_MANUAL.md` has no entry for that
unit. Candidates: the initial pattern not taking, a different span (payload
without the header, or including the two check bytes), or the register
resetting per transfer rather than per exchange.

- **The next move is a read, not a flash.** Turn the per-transfer dump on,
  capture one received exchange, and recompute the value under each candidate;
  whichever yields 0x0E73 names the difference. The dump is runtime switchable
  and its buffer was bounded in patch 0011. Reading the peripheral's own
  registers over the debug port is the other read available.
- **Three candidates and an erase cycle each is the wrong way round**, which is
  why nothing was reflashed to find out.
- `tools/crc-enable.conf` holds the driver half, flipped to its off form with
  the reason beside it rather than removed.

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

## The transport has no way to say what it is or what changed

**Decided 2026-12-02. This is the next piece of work.** Nothing is blocking
it.

Neither side announces a restart and neither side looks for one. Every
reflash, module reload and silent revert leaves one end reasoning about an
image that no longer exists, and it has bitten most days of this project -
four firmware flashes and a driver reload in one day, with Linux holding a
negotiated length and a half-finished handoff from a coprocessor that had
been replaced underneath it.

### What to build: a self-describing status package on peripheral 0x09

Key-value text, in the SHAPE of `whoami` but not the `whoami` verb:

    epoch 7
    rate_bps 1100000
    rate_gen 12
    crc_policy mandatory
    exchange_max 65532

Both directions. The controller reports its own epoch so the coprocessor
learns the driver was reloaded, which it currently cannot know.

**Why this shape.** A reader ignores keys it does not know and an absent key
means this end does not report that, so neither side needs a flag day to add
a field. The alternative is a versioned binary layout with a table of
sentinel values meaning things - `0xA5A55A5A` means one thing and
`0xA5A5A5A5` another - kept in step across two repositories under two
licenses.

**Why 0x09 and not `whoami`.** `whoami` is an application verb on 0x0A,
served by the verb table on top of the frame layer. The driver has no frame
parser, no check field over frames and no verb dispatch - it dispatches
subframes to peripheral hooks. Reading `whoami` to configure the transport
would mean userspace reading an application verb and writing a transport
parameter back down, which is the application telling the transport how to
behave. Peripheral 0x09 is already the driver's own identity channel: it
queries `X8H7_H7_OC_FW_GET` at probe, parses the reply and exposes
`chip_uid` from it. `whoami` keeps version negotiation and the conformant
refusal, and does not become load-bearing for the transport.

**A new opcode, not a change to FW_GET.** The vendor's flashing script reads
`/sys/kernel/x8h7_firmware/version`, fed by that reply, so its format stays
byte-compatible.

### `epoch` is identity, and must not track throttling

It changes when that end RESTARTS, and nothing else. A core that throttles
up and down would otherwise drive it without bound, and a reader cannot tell
"everything I cached is void" from "the rate moved" if one field carries
both. Capability changes bump `rate_gen`; `epoch` stays rare.

Open question, deliberately left: a boot **counter** says how many times, which
has diagnostic value given how often this has bitten, and needs storage that
survives a reset - which this part does not have, see the `ramoops` entry
above. A **random** per-session value needs no storage and cannot wrap or be
reset misleadingly, and says only "different". Decide before building.

### The metric is a measured rate, not a clock

**`cpu_hz` is the wrong thing to report** and the first draft of this plan
had it. It makes the reader compute capability from ingredients it has no
business knowing: cycles per byte, what the check policy costs, cache state,
the exchange length. The question the transport actually asks is "how many
payload bytes a second can you service right now", and that is one number.

The coprocessor already MEASURES it - `feed_us / feed_bytes`, which this
project has been reading all day. Reporting the measurement rather than the
clock is strictly better because it accounts for clock, check policy, length
and anything else without modeling any of them.

This removes three things from the plan: a `cycles_per_byte` constant in the
repository, `cpu_hz` as the control input (it stays in `whoami` as
diagnostics), and any driver-side estimate of the far end's speed.

### Announcement, not discovery

The coprocessor emits one 0x09 status subframe on its FIRST exchange after
boot. The reader sees an epoch it does not hold and invalidates. That is the
announcement, and it costs one subframe per boot rather than any polling.
Because the package is small, re-reading it after a resync or a stall is
cheap, so a missed announcement is self-healing.

NOT in the superframe header: it is four bytes, a size and a check field,
with no spare room, and widening it is a flag day on both sides for
something a subframe carries.

### Requesting a rate: the half to leave until the reporting half works

Shape: one side asks for N bytes a second, the other replies with what it
**will** do, and the asker adapts. Never request-causes-action - raising a clock
costs power, heat and a voltage scale the asker cannot see, and a reboot is
never something a far end should do to itself because it was asked.

**And the coprocessor cannot change its core clock at run time today.**
Zephyr exposes no system-clock `set_rate`, and every microsecond figure and
every timeout in that image is compiled against
`CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC` - change the clock underneath and the
instrument and the stall bounds are wrong by the ratio. The levers it can
actually offer are the check policy, the exchange length, and a declared
rate so the other end stops asking for more. Core frequency and memory
layout need the time-base problem solved first, which is work and not a
flag.

## The flow-control wait measures nominal time, not real time

**Defect, located 2026-12-02, not fixed.** In driver patch 0015:

    unsigned waited = 0;
    while (gpiod_get_value(spidev->flow_ctrl_gpio)) {
      if (waited >= X8H7_FLOW_WAIT_US_MAX) { ... break; }

`waited` is a sum of **nominal** poll intervals. `usleep_range(5, ...)` does not
sleep five microseconds - hrtimer granularity and scheduling make it tens -
and `gpiod_get_value` is a memory-mapped input/output (MMIO) read of
comparable cost. So:

- **`flow_us` is fiction.** It is built from the same sum. 2558320 over
  57134 waits reported 44.8 microseconds average; the real figure is
  several times that.
- **The bound has never been 2000 microseconds.** Four hundred iterations at
  a real 30 to 60 microseconds each is 12 to 24 milliseconds. That is why
  only 0.23% of waits expired while the framing needed 14 to 51
  milliseconds: the bound was accidentally an order of magnitude more
  generous than it claimed.
- **It retracts a figure in `MEASURED.md`.** The 24 MHz collapse entry
  reports "86 of 98 waits timing out, averaging 1778 microseconds". The
  average was nominal. The CONCLUSION stands on the check fields arriving as
  0000 and the request line freezing, but that number is wrong and anything
  derived from `flow_us` needs re-reading.

Fix, in order:

1. **Measure real time** - `ktime_get` before, `ktime_us_delta` against the
   bound. Then the bound means what it says.
2. **Stop polling.** The flow line is a GPIO; make it edge-triggered and wait
   on a completion with a timeout. The wake-up becomes exact and the bound a
   real kernel timeout, which removes the quantization rather than tuning
   around it.
3. **Compute the bound** as `exchange_bytes / reported_rate * S`, the rate
   coming from the status package above. No constants.

## The receive buffer depth is why a bound has to exist at all

**Structural, not scheduled.** Two receive buffers mean the exchange thread
can be at most ONE exchange behind. The flow line and its fail-open bound
exist to paper over that, and a fail-open bound is a choice to drop data
when the guess is wrong - 36 drops in 19281 exchanges, measured.

The arithmetic says where the guess stops being possible. At a measured ~60
cycles a byte with a safety factor of two:

| exchange | 480 MHz | 60 MHz | 4 MHz |
|---:|---:|---:|---:|
| 1024 B | 0.3 ms | 2 ms | 31 ms |
| 65532 B | 16 ms | 131 ms | **2.0 s** |

**This is a library and there is no production clock** - it could be 4 MHz.
At that end a computed bound is seconds, which means a dead far end goes
unnoticed for seconds. More depth, or a proper queue, makes the bound stop
being load-bearing.

## The bandwidth sweep is owed again, and every existing one predates the fix

**Nothing blocking.** Payload only began scaling with exchange length on
2026-12-02, so **every table in `sweeps/` was taken with ~1010 payload bytes
an exchange whatever the length** - they measure wire overhead amortization,
not capacity. What is needed:

- the full six clocks by five lengths, with the writer filling exchanges
- at two or more core clocks, because the core is the thing that saturates
- **lengths chosen by how `length + 2` factorizes, not by roundness.** The
  controller picks its DMA burst from the transfer length; 16384 gives a
  six-byte burst and 16428 gives thirty-one, worth 22% of wire throughput.
  256, 1024, 4096, 16384 and 65532 were all chosen before anyone had read
  that loop.
- payload and wire rates reported side by side, which is now meaningful

## Still open, unchanged

- **The single-cell (length by clock) peak**, three to eight times its
  neighbors, reproducible, moving with the length. Ruled out by measurement:
  the clock divider path, iteration count, sample size, payload volume, all
  three memory layouts including everything in tightly-coupled memory, an
  interrupt storm, resync churn, compaction, check failure, the stall path,
  length renegotiation and the system tick. The instrument not yet used is
  the core's own `DWT_LSUCNT`, which counts load and store stall cycles - one
  firmware field, no probe.
- **Driver patch 0017 is installed and untested.** `ui_rx_dropped` reads
  zero, which proves only that nothing overflowed: the coprocessor still
  builds replies into an 8 KB queue and emits subframes of at most 1020
  bytes, so nothing has pushed the Linux receive side hard enough to
  exercise either the queue or the partial-read fix.
- **36 `rx_dropped` in 19281 exchanges** at a 60 MHz core with payload
  scaling on. Expected to fall at a higher core clock; worth confirming
  rather than assuming.
