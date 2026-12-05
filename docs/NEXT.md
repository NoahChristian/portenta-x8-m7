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

## The flow-control wait no longer has a bound to get wrong

**Fixed 2026-12-02 in driver patch 0019, and the fix was a deletion.** The
wait used to run for 2000 nominal microseconds and then transfer anyway. What
it failed into was an exchange clocked at a coprocessor whose receive handoff
was still occupied, so the earlier exchange was overwritten before anything
parsed it. **A bound here is a rate at which this side chooses to lose data**,
and `rx_dropped` is meant to be zero at every clock rate rather than small at
fast ones.

So there is no bound: if the coprocessor says it is not ready, the controller
does not transfer. A slow coprocessor, a loaded one, or one at a fraction of
its clock now costs throughput and nothing else.

Proved on the board, 4000 milliseconds commanded through the `flowhold` verb
with the command issued from the board so the reads land inside the window:

```
  read  0    3996 ms      <- waited the hold out, within 4 ms
  read  1      15 ms
  flow_pause 2 -> 3,  crc_errors 0,  rx_dropped 0
```

The old driver would have returned that read in about 2 milliseconds and
clocked the transfer anyway. **Issuing the command from the host does not
show this** - two secure-shell sessions cost more than a second, the hold
expires in the gap, and the first two attempts measured 15 milliseconds and
proved nothing.

**And an unbounded wait is still recoverable, which is the question to ask of
it.** The application processor owns this coprocessor's reset line, and a
reset releases the flow line: measured the same day, the core held in reset
through the debug port and the pin read **high**, the inactive level for an
active-low line, steady across two seconds. The pin is a floating input while
the core is reset, so the net is biased high and a reset clears the hold-off
rather than freezing it. Liveness does not depend on the transfer path giving
up.

### What was removed with it, and what is left

- **`flow_us` is gone.** It summed a fixed 5 per poll of a
  `usleep_range(5, 10)` that can sleep longer, so it reported a loop count
  wearing microseconds. **It retracts a figure in `MEASURED.md`**: the 24 MHz
  collapse entry reports "86 of 98 waits timing out, averaging 1778
  microseconds". That average was nominal. The conclusion stands on the check
  fields arriving as 0000 and the request line freezing, but the number is
  wrong and anything derived from `flow_us` needs re-reading.
- **`flow_timeouts` is gone**, because there is no bound for a wait to hit.
- **`flow_waits` became `flow_pause`** and **`flow_asserts` became
  `flow_holdoff`**, named for what they mean rather than for a pin being
  driven. One end holds off, the other pauses, and the two counts are a
  matched pair: 151 hold-offs against 148 exchanges plus 3 commanded holds.
- **Still worth doing: stop polling.** The line is a GPIO, so an edge trigger
  and a wait queue would make the wake-up exact and cost nothing while
  waiting. The polling loop is correct but it wakes every 5 microseconds to
  read a memory-mapped register. This is an efficiency item now rather than a
  correctness one.

**A zero in `flow_pause` does not mean the mechanism is untested.** At idle
the coprocessor collects a finished exchange in about 45 microseconds while
the controller starts one about every 400, so the line is already clear every
time it is read. Back pressure engages under load, which is where it has to
be tested - and the `flowhold` verb is how to engage it without a load rig.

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

- ~~**The single-cell (length by clock) peak**, three to eight times its
  neighbors, moving with the length, with `DWT_LSUCNT` named as the
  instrument that would settle it.~~ **GONE, 2026-12-05, and no firmware
  field was needed to establish it.** The peak lived inside the controller's
  water-mark accident - a burst picked by factorizing length plus two, which
  ranged from 2 to 31 across the ladder - and the word-unit change retired
  that: every length now takes the largest burst. Across 358 swept rows the
  `burst` column holds **one value, 128**, and of 237 cells with a clock
  neighbor on each side **none deviates 1.5x from the mean of its two
  neighbors**, the largest anywhere being 1.26x at 256 bytes. The measurement
  is in `MEASURED.md`. **Do not build the `DWT_LSUCNT` field** without first
  reproducing a peak on the current arrangement; its reason for existing was
  this item.
- **Driver patch 0017 is installed and untested.** `ui_rx_dropped` reads
  zero, which proves only that nothing overflowed: the coprocessor still
  builds replies into an 8 KB queue and emits subframes of at most 1020
  bytes, so nothing has pushed the Linux receive side hard enough to
  exercise either the queue or the partial-read fix.
- **36 `rx_dropped` in 19281 exchanges** at a 60 MHz core with payload
  scaling on. Expected to fall at a higher core clock; worth confirming
  rather than assuming.

## Frame-level retransmission, costed and not recommended

**Asked 2026-12-05: is there a mechanism that resends what a length change
drops, and would a 65536-to-256 transition turn one loss into 255 small
retransmissions?** There is no such mechanism, and the 255 is the right order
of magnitude for what adding one would cost. Both halves are worth writing
down, because the second is the argument against building it.

### What exists today, so the gap is stated before it is costed

Three facts, each from one place in the tree:

- **A failed check discards the superframe and asks for nothing.**
  `m7/src/x8h7_slave.c`, the `bad` branch of the consumer: the payload is
  dropped before its header is parsed, because a four-byte header guarded by
  one exclusive-or of its own length will usually still check out over
  corrupted bytes.
- **The outgoing slot is freed on clock-out.** `shared/x8h7_xchg.c`,
  `x8h7x_exchange_done`: "THE OUTGOING SLOT HAS BEEN CLOCKED, so it is free."
  The slot is released before and regardless of what the far end made of it,
  so no copy is retained to resend.
- **No acknowledgment travels back.** The check verdict appears only in the
  receiver's own counter. Neither end can learn that a particular exchange was
  lost, so there is no event to retransmit on.

The one exception is not retransmission: a SHORT exchange re-arms the same
buffer at the same length, because that is the case where this side can tell
its own data did not all leave. It never breaks a superframe into smaller
sends.

Retry in this system lives at the verb layer and nowhere else: the caller
re-issues a request whose reply timed out, matched by request identifier. That
costs one round trip. Below that, loss is deliberate - the acquisition seam is
a depth-one overwriting queue, so a slow consumer loses samples rather than
stalling acquisition.

### The ratio, which is what makes this expensive

Losses are EXCHANGE-sized and recovery would be FALLBACK-sized, and the two
differ by two orders of magnitude.

| | bytes |
|---|---:|
| region in a 65536-byte exchange | 65528 (length less header and check) |
| subframe overhead, each | 4 |
| largest link frame / its payload | 1024 / 1016 |
| maximal subframes in one ceiling exchange | 63 |
| region in a 256-byte fallback exchange | 248 |
| frame bytes per fallback exchange | 244 |

So one failed ceiling exchange loses **64008 bytes of payload, 62.5 KiB, in a
single event**. Re-sending it means putting 64512 frame bytes back on the
wire, and at 244 frame bytes per fallback exchange that is **265 exchanges**.
The figure in the question was 255; the mechanism it describes does not exist,
but its arithmetic was within four percent of what building one would cost.

**And the first thing it runs into is not cost but impossibility.** A
1024-byte frame does not fit a 248-byte region. Retransmission across a length
drop therefore needs one of:

- **Fragmentation.** A new frame type carrying a fragment index, plus
  reassembly buffers at both ends. The frame layer has none: `len` counts a
  whole payload and resync is a one-byte shift, so there is no continuation
  concept to extend.
- **Holding the queue until the length recovers.** Unbounded latency, and
  there is no deadline available to bound it with - back pressure on this link
  has no deadline by decision, so a retransmit timer may not fire against a
  held pause. Memory grows for as long as the hold lasts.
- **Capping every frame at 244 bytes.** That forfeits the 1016-byte payload
  the 1024-byte exchange was chosen for in the first place, which is the
  property that lets one application frame cross in one exchange.

### What the rest of it would cost

**Memory.** Covering a single ceiling exchange needs 64 KiB retained per
direction - one superframe, since that is the unit that is lost. The arenas
are already `X8H7X_RX_DEPTH_MIN * XCHG_STRIDE` each, 128 KiB apiece and
256 KiB together, which is most of the 275.8 KiB the image uses of its 512 KiB
region. Adding 64 KiB each way takes it from **53.9% to 78.9%**, and that is
for a window of ONE exchange: a window deep enough to cover a burst would not
fit at all. What is left over is what the acquisition tenant this platform
exists to carry would have to live in.

**Time, and the first draft of this attributed it to the wrong thing.** It
said the frame check is bit-serial and the dominant per-byte cost on the
coprocessor. Both halves are wrong:

- **The frame check has been table-driven since 2026-12-01.** `linkframe.c`
  carries a 256-entry table that `linkf_selftest` rebuilds from the bit-serial
  definition and compares entry by entry. The bit-serial version is exactly
  the fault that move fixed: it cost 934 microseconds against a
  934-microsecond exchange and was dropping four received superframes in five.
  Its per-byte cost now is a table lookup, so removing the frame check
  entirely would save little.
- **The per-byte cost is not known to be anything on the coprocessor.** The
  figure - 1.028 microseconds a byte plus 103.5 fixed, 67469 microseconds for
  a 65536-byte exchange at 32 MHz - is `us_per_xfer`, the APPLICATION
  PROCESSOR's wall time divided by transfers. The coprocessor's own cost is
  measured separately as `co_thread_us` and `co_isr_us` and is not this
  number. What the per-byte term is spent on is the open item recorded above
  in this file, where cache maintenance was ruled out by two orders of
  magnitude and nothing has replaced it as the explanation.

So the honest cost: re-sending one ceiling exchange costs **another 67
milliseconds of link time at 32 MHz**, on top of having paid it once -
whatever that time turns out to be spent on. Naming the frame check as the
cause was a plausible chain rather than a traceable one.

**And whether the frame check is still needed is its own open question**,
separate from this one and not answered by the exchange check being on. The
exchange check covers integrity, in hardware, for free. What the frame check
still does is confirm a candidate frame start in a byte pipe that has no
message boundaries of its own, which is what makes the one-byte resync safe: a
two-byte preamble can occur inside payload data, and the check is what tells a
real frame start from a coincidence. Retiring it would need that job reassigned
rather than dropped.

**The acknowledgment channel is the cheap part**, and worth saying because it
is the part one expects to be expensive. An acknowledgment can be a NEW FRAME
TYPE rather than a header change: `len` counts only the payload, so an unknown
type is skippable, and unknown types are counted rather than silently dropped.
That means no flag day and no pairing bump - unlike anything that touches the
frame header or the exchange length, which must move on both ends at once.

**But the channel cannot run when it is needed.** This side sends only when
clocked, by raising its request line. During a length mismatch there are no
valid exchanges in either direction, so an acknowledgment for a lost frame
cannot leave until the link is healthy again - which is after the retreat to
the fallback. **Retransmission would therefore always happen at the fallback,
always at the worst ratio above.**

### Why it is the wrong instrument for the loss it would be aimed at

**The measured losses are concentrated in the length-change window, not spread
over running traffic.** On 0.1.10 at 480 MHz, one nine-length ladder produced
256 check errors with `check_dropped` 256 and `settle_forgiven` 264 - every
one of them inside the nine change windows, and none outside. A mechanism that
recovers in-window losses at a 269:1 ratio is paying the worst price for the
one case whose cause is addressable directly.

**And the frame is the wrong granularity even for random corruption.** A bad
exchange check discards all 63 frames in that exchange, so per-frame
acknowledgments would be acknowledging 63 frames that were lost as one event.
The granularity that matches the loss is the exchange, and an exchange-level
"resend superframe N" needs exactly the retained superframe that
`x8h7x_exchange_done` frees on clock-out.

### What to do instead, cheapest first

1. **Make the loss visible to the application.** There is no sequence number
   anywhere in the frame layer, so a consumer cannot tell that a gap happened
   at all - it sees a shorter stream. One counter per direction in a new frame
   type is skippable by an old peer, costs no retained buffers, and lets a
   tenant decide for itself whether to re-request. This is the item worth
   doing and it is not retransmission.
2. **Attack the change window rather than its consequences.** The state
   machine already holds a length RISE until both rings are idle. Whether a
   FALL can be arranged the same way has not been tried, and if it can, the
   window that produces these losses shrinks rather than being paid for.
3. **Only then consider retention**, and at the exchange rather than the
   frame, with the ratio above as the thing to be beaten.

**Not blocked on anything.** This is a decision not taken, costed so that
taking it does not start with the arithmetic.
