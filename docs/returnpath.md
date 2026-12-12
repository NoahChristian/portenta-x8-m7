# The coprocessor-to-host direction, measured for the first time

Why this file exists: the whole recorded envelope - every row in
`sweep_log.csv` and all eight `measured_<N>MHz.md` files - was taken
driving the host-to-coprocessor direction, because that is the
direction `tools/linktable.py` writes in. The deliverable is streaming
acquisition, which is the other one. This file is what happened the
first time it was driven, on 2026-12-05 at a 480 MHz core, firmware
0.1.11, image `c5ba84b2`.

The headline, as of 2026-12-08: **the coprocessor-to-host direction
carries every length from 256 to 65536 bytes under sustained traffic,
with no revert, no bad check and no underrun, and at 65536 bytes it
moves 1.416 MB/s of payload** - 12.5 MHz link clock, 480 MHz core,
driver 0027, coprocessor image `938cba92`. On driver 0026 the transfer
itself was 98.7% of each exchange, so the link clock is what sets the
rate. `docs/MEASURED.md`, 2026-12-07 and 2026-12-08, carries the
captures.

What broke it from 2026-12-05 to 2026-12-07 was the controller's idle
header. With nothing queued it clocked four zero bytes, which is not an
empty superframe, so every exchange where only the coprocessor had
anything to send counted as invalid at the coprocessor; once the
settling window was spent, eight in a row reverted the length. Driver
patch 0024 sends a proper empty header. The section dated 2026-12-07
records the fix. Everything between here and there is the search for
it, kept for its eliminations and its withdrawn claims, not as a
description of the link now.

Still open: the ceiling short-exchanging with no traffic at all
(2026-12-06) did not recur on 0024, but `short_exchanges` was not read
there, so it is not settled; and two single-exchange losses, one at
256 and one at 512, are unexplained. `tools/linklen.py` has gated both
directions since 2026-12-08, reading the coprocessor's
`short_exchanges` among its counters, and passed 9 of 9 lengths that
way on the board the same day.

## The instrument, and why it needs two measurements

**The counting pattern has existed since the verb table was written and had
no reader until this day.** `V_TXFILL` (0x17) tells the coprocessor to fill
every outgoing exchange with an incrementing byte. `g_fill_next` is never
reset between exchanges and never restarted on re-arming - deliberately,
because restarting it would look exactly like the duplicated exchange the
pattern exists to detect - and `g_fill_total` is a cumulative byte count
beside it.

`tools/linkfill.py` reads it. Two measurements, because neither is enough
alone:

- **The pattern locates and counts events.** A discontinuity in the
  incrementing byte is a gap or a duplicate, at a known offset in the
  stream.
- **`fill_total` sizes them.** The pattern is eight bits wide, so a gap of
  exactly 256 bytes is invisible and a lost 65528-byte region reads as a
  jump of 248. Only the generator's own byte total says how much went
  missing.

Both are read inside one capture on one descriptor - the arming frame, the
stream and the disarming frame all cross the same open file - because three
separate round trips would leave two intervals in which the generator runs
with nothing reading, and the loss measured would be dominated by the tool.
`tools/board/linkfill_board.py` carries that reasoning at length.

**Verb-layer proof before any ladder was walked:** 1,519,846 bytes captured
at 256 bytes and 480 MHz, zero loss, pattern unbroken, the two independent
measures agreeing exactly. 3171 exchanges a second, about 760 kB/s of
payload. `check_errors` and `spi_udr` did not move across 1.5 MB of
saturated traffic.

## The ladder, armed

`tools/linkfill.py --ladder` moves both ends to each length in turn,
arms the generator, captures for the window, and brackets every counter
across **the capture**. Six rungs, two seconds each, 240 bytes of fill:

```
  length    fill   received      lost  breaks  reverts  bad_rx     udr
     256     240    1511199         0       0        0       0       0
     512     240    1393090     17520       1        1      73      42
    1024     240    1371490     30480       1        1     127      42
    4096     240    1325170     69600       1        1     291      83
   16384     240    1234930    127200       2        1     529     210
   65536     240     763330    489360       1        1    2041     292
```

**Moving both ends cost 0 check errors across all six changes.** Five of
five non-fallback rungs reverted to the fallback during the capture, one
revert each. Reproduced: a nine-rung run reverted 8 of 8, and two later
six-rung runs reverted 5 of 5.

**256 is a clean control under the same tool and the same fill**, which is
what separates an instrument defect from a link one.

The loss accounting closes. Lost bytes divided by 240 against `bad_rx`:
73/73, 127/127, 290/291, 530/529, 2039/2041 - five rungs spanning 28x in
loss. Every lost exchange's worth of fill corresponds to one coprocessor
receive check error.

#### The first version of this table was a false clean, and the lesson is
#### about where a bracket goes

Its one counter column was headed `check_errors at the change` and
bracketed the **establish**. It printed zero at all nine rungs, and zero
was true: moving both ends really is free. The cost appears once the
generator is armed, which is after the window that column covered - so the
table reported a clean change beside a loss it had no column for, and
invited the reader to conclude the loss had no cause. Every counter in the
table above is a delta across the capture.

**The same error retired an earlier conclusion.** It had been recorded that
767 check errors from a `tools/linklen.py` run "live in the length-change
windows". They do not. Establishing costs zero. Those 767 accrued during
`linklen`'s own per-length traffic, about 43 a length, in the
host-to-coprocessor direction, with `size_reverts` at 0 throughout, so no
revert was involved either.

## The control that was missing, and what it settled

Everything above was measured with the generator armed, so the revert was
attributed to the traffic. That attribution rested on the length having been
stable beforehand, and the only evidence for it was an establish that reads
the length back within about fifty milliseconds. **A length that collapsed on
its own two seconds later would have produced exactly the same table.**

`--idle` establishes each length and then holds it for the same window with
no fill, no reader and no writes:

```
  length cp_exch drv_chk  missed cyc/arm bld us/x  reverts  bad_rx  udr
     256      10      10       0  1387.0      3.6        0       0    0
     512       7       7       0  1429.4      5.1        0       0    0
    1024       6       6       0  1434.8      8.7        0       0    0
    4096       6       6       0  1436.3     34.3        0       0    0
   16384       6       6       0  1412.2    136.7        0       0    0
   65536       8       8       0  1421.8    546.5        0       0    0
```

**65536 bytes held for two seconds: zero check errors, zero underruns, zero
reverts.**

**That result is narrower than it first appears, and reading the arming path
afterwards is what caught it rather than any gate.** Look at
`cp_exch`: six to ten exchanges, against 5146 in the armed run at the same
length. The control holds the length for two seconds of elapsed time and
about eight exchanges. So what it establishes is that a length survives eight
exchanges, not that it survives two seconds of them, and the armed run
differs from it in two ways at once - there is payload, and there are some
seven hundred times as many exchanges. This control separates neither.

What does separate them is already on record. `tools/linklen.py` drives
host-to-coprocessor traffic at every length and does NOT revert -
`size_reverts` 0 across 9 of 9 lengths - while the coprocessor's own
`check_errors`, which that gate never reads, took **about 43 a length**. So
errors at length are present without the generator. Driving the return path
multiplies them by about fifty, which is what puts eight of them
consecutively and trips the idle limit.

**The question is therefore not what the generator breaks.** It is why any
length above 256 is marginal in both directions at all, with those 43 as the
baseline that was always there and was never read.

## The sequence, with both of its constants read out of the counters

1. Both ends establish at the length. It is stable, per the control above.
2. The generator is armed, and the coprocessor reverts to the fallback.
   **This step is the one still unexplained.**
3. The driver then reverts too, after **eight** invalid exchanges.
4. The rest of the window runs at 256 - which is why the received byte
   totals differ so little between rungs.

**Step 3's eight is derived, not looked up.** While the driver is still at
the length and the coprocessor has already left it, one driver transfer
spans `size / 256` coprocessor exchanges, so

```
missed = (size / 256 - 1) * (long transfers the driver still completed)
```

where `missed` is the coprocessor's completed exchanges minus the driver's
checked ones. Measured `missed` of 4, 19, 114, 496 and 2031 gives that last
factor as 4, 6.3, 7.6, 7.87 and **7.96**. It converges on `X8H7_IDLE_LIMIT`,
which `kernel/x8h7/0014-negotiate-the-exchange-length-at-runtime.patch:109`
defines as 8.

**And `forgiven` is exactly 256 at every reverted rung** - the coprocessor's
`X8H7X_SETTLE_LIMIT` (`shared/x8h7_xchg.h:312`) spent in full, waiting for a
controller to follow a length that this end had already abandoned.

So two independent constants, one in each tree, were recovered from counter
deltas taken at opposite ends of the link. That is also what makes the
sequence a measurement rather than a story.

## What was eliminated, so it is not hypothesized again

The leading hypothesis when this started was that building a long fill
payload ran past the gap between exchanges and the engine was reloaded
late. It is wrong, and three columns say so:

- **The arming path does not scale.** `cyc/arm` is flat at about 1361 core
  cycles from 256 bytes to 65536, a 256x span of length. `arm_cyc_max`
  since boot is 1642.
- **Nothing saturated and nothing blocked.** `lsu_sat`, `tx_blocked` and
  `rx_parked` are zero at every rung in both tables.
- **The build does not sit in the window that matters.** `build_into` runs on
  the thread, into a slot `x8h7x_tx_claim` hands out and never the armed one,
  with the interrupt lock held across the claim alone. The re-arm is done by
  the completion handler, and the work in it is length-independent.

**One elimination in this list was wrong and is withdrawn.** It read: "a 512-byte
exchange costs 5.1 microseconds to build and reverts; a 256-byte one costs
3.6 and does not. The difference is 1.5 microseconds against an exchange that
occupies 164 microseconds of wire" - and concluded that a timing margin was
ruled out. **The comparison is against the wrong interval.** What a late
arming races is not the exchange's own duration but the gap between one
exchange completing and the controller's next falling edge, and that gap does
not scale with the length. `arm_exchange` states the consequence directly: "a
full reconfiguration between exchanges does not finish before the
controller's next falling edge, so the exchange after it opens with an
unarmed engine."

The same comment carries a precedent with this run's signature. 0.1.10 added
**two stores** between the transfer size and the enable, and measured at a 32
MHz core it cost 512 bytes between 0.28% and 3.29% of its checks, with the
stall path's counters flat. The 512 rung above is 73 bad of 5921, 1.2%, stall
counters flat. Microseconds in that window are known to cost percent-level
check errors on this board, so a timing margin is the leading candidate
rather than an excluded one.

Two earlier hypotheses were also disposed of along the way. **Host-side
queue overflow** - `ui_rx_dropped` is 0. **Driver-side corruption** - at
65536 the driver checked 3117 exchanges and found 30 bad, under one percent,
while the coprocessor logged 2062; the damage is overwhelmingly at the
coprocessor's receiver.

**And the slave-select edge interrupt, eliminated 2026-12-05 by removing
it.** 196500 handler entries a second was the largest single load on the
coprocessor and the obvious candidate for a core with no time left. Firmware
0.1.11 does not configure the interrupt at all. Run against it with the same
tool, the same fill and a longer window:

```
  length    fill   received      lost  breaks  reverts  bad_rx     udr
     256     240    3789526         0       0        0       0       0
     512     240    3674799     19680       1        1      82      39
    1024     240    3696159      7920       1        1      32       0
   65536     240    3005520    494799       1        1    2062     360
```

Three of three non-fallback rungs reverted, one revert each, 0 check errors
across the four length changes, 256 still clean. **The collapse is the same
size and the same shape**: 2062 coprocessor check errors at the ceiling here
against 2041 in the armed table above, with a quarter of a million interrupts
a second no longer being taken.

**The exchange rate did not move either**, which is what says the core was
keeping up with the edges rather than drowning in them. One cell at 480 MHz,
256 bytes, 12.50 MHz, five runs of thirty seconds: 303.5 us an exchange
against 304.679 us recorded the day before with the interrupt present, and
zero bad checks in 494670. The controller owns the clock and sets the pace;
the handler was costing idle time, not throughput. `docs/MEASURED.md` carries
the cell.

**What that frees is still worth having, and it is a different rung's
problem.** 13% to 40% of the core at 480 MHz, from 210880 edges a second at
300 to 900 cycles each. At 32 MHz the same arithmetic runs the other way: the
link clock alone produces 390625 edges a second inside a transfer, needing
117M to 352M cycles against a 32M budget, so the core could not service the
handler at the rate the wire produced it whatever else is wrong there.

## A separate finding: the honest per-exchange build cost

The armed table's `bld us/x` reads about 6 microseconds at every rung,
because almost every exchange in it happened at 256 after the fallback. That
column is an average over a collapsed link. `--idle` is where the figure is
readable, and it is **linear in the length at about 8.3 ns a byte**:

| length | build, microseconds |
|---:|---:|
| 256 | 3.6 |
| 512 | 5.1 |
| 1024 | 8.7 |
| 4096 | 34.3 |
| 16384 | 136.7 |
| 65536 | **546.5** |

Four times the length, four times the cost, across the top three rungs.
That is the frame layer's check in `shared/linkframe.c`, which `01a684e`
named as the dominant per-byte cost on this core.

**How that check was described here was wrong and is corrected.** This
paragraph called it **bit-serial** and called a table-driven one *planned*.
The table landed on 2026-12-01 in `ff4b906`, thirty-seven minutes after
`01a684e` named the bit-serial version: `linkframe.c` carries a 256-entry
table that `linkf_selftest` rebuilds from the bit-serial definition entry by
entry, and `tools/crctable.py --check` asserts it from outside the build.
`docs/retransmission.md` corrected the same claim on 2026-12-05 and this file
repeated it.

**It is not the frame check at all, and the second attribution was also
wrong.** When the bit-serial claim was withdrawn the cost was re-attributed
to the table lookup, on the reasoning that four cycles a byte is about what
one costs. Settled by disassembly on 2026-12-06: `linkf_crc16_update` is nine
instructions a byte in instruction-and-data tightly-coupled memory, and **it
is not on the per-exchange path** - its only callers are `linkf_encode` from
the verb reply and `linkf_rx_feed` from a subframe, so it runs per subframe
and per verb, not over the superframe.

The 8.3 ns is **`memset`**. Zephyr defaults to `CONFIG_SIZE_OPTIMIZATIONS`,
which compiles everything `-Os`, which defines `__OPTIMIZE_SIZE__`, which is
the macro picolibc tests to pick its byte-at-a-time string routines - four
instructions and one byte an iteration, with the word-wide copier absent from
the image. `build_into` clears the unused tail of every transmit slot, and
that one call is the whole length-proportional cost. Four instructions, four
cycles, which is why the arithmetic matched a lookup so well.

Fixed by `CONFIG_SPEED_OPTIMIZATIONS` in `m7/prj.conf` on 2026-12-06:
`memset` became sixteen bytes an iteration through paired double-word stores,
and the measured build cost at a 32 MHz core fell from **55.6 to 32.1
microseconds** an exchange at the fallback.

**Two withdrawn attributions for one measurement is the lesson here.** Both
were arrived at by asking what, among the code already in mind, costs about
four cycles a byte - and a byte loop in the C library was not in mind either
time. The reading that settled it came from the disassembly of the image,
where the cost is visible without being guessed at.

546 microseconds a 64 KiB exchange is 1.3% of the 42 milliseconds that
exchange occupies on the wire at 12.5 MHz, so it is not what breaks the link
today - but the core clock is meant to descend to 32 MHz and below, where the
same work costs fifteen times as much and the wire does not get slower.

## What is still open

**SUPERSEDED 2026-12-06, AND SPLIT IN TWO.** This section asks one question
where there are two, and the two have different answers. The lengths from
512 to 4096 establish with zero short exchanges and zero underruns; the
ceiling short-exchanges and underruns with no traffic at all. See "the open
question was two questions" below, which also retires the tail-clear account
and records that short exchanges advance no recovery counter. Kept because
the eliminations under it still hold and are still worth not repeating.

**Why any exchange length above 256 takes check errors at all**, which is
the question the generator made visible rather than the one it created.

**The arming path was read on 2026-12-05 and is not where it is.** Recorded
so it is not read again for the same reason:

- `arm->offset` is 0 at every arming and has been since the two-phase
  exchange was retired; three selftests assert it.
- `arm->len_words` is `exchange_words - 1`, derived in one place, with the
  one-word difference explained where it is taken - the check unit appends
  that word out of a register and the engines never see it.
- The two units are separated and named. `len_bytes` goes to both engines
  because Zephyr's reload counts bytes; `len_words` goes to the transfer-size
  register because it counts data frames. They were once both given the same
  number, and the field rename is what keeps them apart.
- The slots are fixed at the largest length the build allows, so no division
  depends on the length in force. `arm_active` carries why, and what the
  three attempts to make it depend on the length cost.
- `tools/linkpair.py` passes: both trees agree on all fourteen paired
  constants, including the 32-bit word, the 4-byte check field, the 256-byte
  fallback and the idle limit of 8.

**And two attractive explanations are dead by a counter already in the
table.** `short_exchanges` is 0 in every run, so every exchange completed its
full armed length and the controller did not release chip select early - which
retires the theory that above 64 words, the depth of the controller's own
queue, it re-asserts chip select once a burst and cuts exchanges short.
`arm_failures` is 0, so no arming was refused by the engines.

**That first elimination holds at one core clock, added 2026-12-05.** Every
run behind it was taken at a 480 MHz core. Measured at a 32 MHz core the same
day, `short_exchanges` is **1610 against 1610 check errors** - one short
exchange for every failed check. So exchanges being cut short is retired at
480 MHz and is live at 32, and a counter read at one core clock settles
nothing about another.

What is left is the re-arm window, for the reasons under the withdrawn
elimination above.

## The window sweep, which answered one question and raised two

Run the same capture at 65536 and at 512 with the window set to 0.1, 0.5 and
2.0 seconds, to find out whether the first armed exchanges fail or whether
the rate degrades into failure.

```
 length   window  received   lost  reverts  bad_rx   udr  cp_exch  armings  drv_chk
  65536     0.1s       720      0        0       0     0       15       15       15
  65536     0.5s      1920      ?        1    2056   591     2320    15376    26231
  65536     2.0s       the coprocessor stopped answering; see below
    512     0.1s      2400   3840        1      16     0       36       39       31
    512     0.5s    268560  12000        1      50    42     1179     1182     1175
    512     2.0s   1419759   3840        1      16     0     5942     5944     5936
```

**It is a margin, not a structural fault.** A quantity computed wrongly from
the length would have failed the first armed exchange, and the first armed
exchange is clean.

**How clean was overstated here once, and the correction is the reason the
bracket was fixed.** This paragraph read "fifteen consecutive armed exchanges
at 65536" off the `cp_exch` column. Those fifteen span the whole capture call
- the half-second drain before the generator is armed, the window, and the
tail read after it is disarmed - so only about one of them was armed. Bracketing
the driver's counters around the window alone, on the board, gives the real
figures:

```
 window  armed exchanges in it  coprocessor bad_rx  reverts
   0.1s                      1                   0        0
   0.2s                      3                   0        0
   0.3s                      5                   0        0
   0.5s                      9                2062        1
```

**Clean through five armed exchanges at the ceiling, with zero check errors
at either end, and collapsed by nine.** Both ends revert after eight
consecutive invalid exchanges - `X8H7_IDLE_LIMIT` in the driver patch and
`X8H7X_IDLE_LIMIT` at `shared/x8h7_xchg.h:259`, both 8 - and 2062 errors is
far past that, so once it starts it cascades rather than tripping a threshold
cleanly.

**So what to look for is a resource that lasts five to eight exchanges at
65536 bytes and does not run out at 256.** That is a much narrower question
than the one this file opened with, and it is the useful residue of the day.

### What the sixth exchange does is still unknown, and here is what it is not

Four mechanisms eliminated, each against a counter rather than by argument:

- **The arming path's length arithmetic.** Read in full; `offset` is 0,
  `len_words` is derived once, the two units are separated, the slots are
  fixed at the maximum. `tools/linkpair.py` passes on all fourteen paired
  constants.
- **The stall detector falsely re-arming under a live transfer.** This was
  the best theory of the day: `X8H7_STALL_MS` is 50 and a 65536-byte
  exchange at 12.5 MHz takes 41.9 milliseconds, so a fixed-period poller and
  the exchange duration are within 20% of each other, where at 256 bytes the
  exchange is 300 times shorter than the poll. The file's own comment
  describes the damage exactly - `dma_reload` disables the stream under a
  clocking controller, giving an underrun, a destroyed exchange and a check
  field over a different extent. **It is wrong because the quiet verdict
  `continue`s before reaching the re-arm**, and `stalls`, which counts every
  non-quiet verdict, read 0 across the runs that collapsed.
- **Exchanges being cut short.** `short_exchanges` is 0 in every run, before
  and after three restarts - **at a 480 MHz core, which is every run in this
  file.** At a 32 MHz core, measured 2026-12-05, it is 1610 against 1610
  check errors, so this one is eliminated for this rung and not for that one.
- **The receive ring, the transmit ring and the engines.** `rx_parked`,
  `tx_blocked`, `rx_dropped`, `rx_oversize`, `arm_failures` and `spi_ovr` are
  all 0; `rx_high` is 1, so the consumer never fell behind by a slot.

**What was confirmed, and is worth keeping.** `stall_paused` reached 400,
which is the controller pausing mid-exchange with chip select still
asserted - the refill pause this file predicted from `spi-imx.c`'s 64-word
queue, now observed rather than inferred, and reachable only above the
fallback. `stall_stranded` reached 2, matching the two collapses: that
verdict needs a frozen count under an asserted line for 200 polls, which is
ten seconds, so it is a responder to the collapse and far too late to be its
cause.

### The debug-port measurement, taken 2026-12-05, and what it cost in retractions

`tools/m7peek.py --samples` reads a set of addresses repeatedly inside ONE
attach, because an attach costs about three seconds and the event lasts
milliseconds. Measured: 1.7 ms a snapshot on an idle link, 6.7 ms under load,
against a 65536-byte exchange that occupies 42 ms of wire. Run concurrently
with `--ladder 65536`, sampling `eot_n`, `check_errors_n`, `spi_udr_n`,
`dwt_arm_n` and `nss_edges_n`.

**What the healthy regime looks like, which no verb could have shown.** One
completion every eight snapshots - about 54 ms - with armings tracking
completions one for one, and `check_errors_n` and `spi_udr_n` flat at zero
across **52 consecutive exchanges at the ceiling**.

**A structural fact that was not known before.** `nss_edges_n` climbs by about
2150 per snapshot throughout, healthy or not, which is roughly 17,200
chip-select edges for each 65536-byte exchange. The exchange is 16384 words.
**So the controller asserts and releases chip select about once per 32-bit
word**, not once per exchange, and does it sixteen thousand times inside a
transfer the coprocessor sees as one. That is worth knowing on its own and it
is why `short_exchanges` can be 0 while chip select is released constantly.

**The collapse is abrupt and has no precursor in any of the five counters.**
Between one snapshot and the next - 6.7 ms - `eot_n` jumps by 19, errors by 11
and underruns by 3, and the regime becomes the fast short one. Every counter
reads the same across the fifty milliseconds before it as it does fifty
exchanges earlier, so nothing sampled here gives any warning of it.

**And the onset is stochastic, not a count.** This run ran 52 clean exchanges
at 65536 before breaking; the half-second window above broke inside 9. So the
"clean through five, collapsed by nine" framing earlier in this file is
**withdrawn**: those were short windows catching a random onset early, not a
threshold being crossed. What is true is that the length runs clean until it
does not.

### The chip-select edges are not a fault. The controller negates it once per word

Read straight out of the running controller's own registers on 2026-12-05 -
`ecspi3` is `30840000.spi` per `/proc/iomem`, mapped and read while the link
was up:

```
CONREG     0x01f030f1      BURST_LENGTH field 31, so one burst is 32 bits
CONFIGREG  0x00000100      SS_CTL = 0x1
```

`BURST_LENGTH` is `bits_per_word - 1`, so **one SPI burst is one 32-bit
word**, and `SS_CTL = 1` means chip select is **negated between bursts**. Put
together: chip select is asserted and released once per word, at every
length.

**Confirmed behaviorally rather than taken from the field definitions.** At
256 bytes - 64 words - with the generator armed, 59 exchanges produced 3749
rising edges: **63.5 edges an exchange against 64 words.** At 65536 bytes it
is about 17,200 against 16384 words. The relation holds across a 256-fold
span of length, so no manual is needed to settle what the bit means.

**Why a 65536-byte transfer survives 16384 chip-select negations.** The
coprocessor's peripheral is in software slave-select mode -
`LL_SPI_SetNSSMode(spi, LL_SPI_NSS_SOFT)` - so it ignores the pin completely.
The transfer is bounded by the transfer-size register and nothing else, which
is also why `short_exchanges` can be 0 while the line toggles sixteen
thousand times inside one exchange.

#### Three things in this tree are built on a premise that is now wrong

**The first of the three is closed, 2026-12-05, and the other two are not.**
The interrupt was removed: `X8H7_NSS_COUNT` is 0, `X8H7_NSS_IRQ` brackets the
configuration out, and the handler is not in firmware 0.1.11's image. What
that measured is recorded above, under the elimination by removal - the
exchange rate did not move and the return path collapsed to the same size and
shape. The account below is kept as written, because it is what the removal
was predicted from and the prediction is the part that did not hold.

**One: the slave-select interrupt cost about 300,000 interrupts a second and
could not do the job it was there for.** It was configured
`GPIO_INT_EDGE_RISING`, so `nss_rising` ran once per word: at 65536 bytes
that is 16384 per exchange and one exchange per 54 milliseconds, so about
**303,000 interrupts a second**; at 256 bytes with the generator armed, about
2000 exchanges a second times 64 edges, so about **128,000 a second**. The
handler incremented one counter.

Its stated purpose was the case completion cannot see - "the controller
releasing chip select before the agreed length, which raises no completion at
all". **It could not detect that.** The controller releases chip select after
every word unconditionally, so a release carries no information about whether
the exchange ended early - the handler saw the same event 16384 times in a
healthy exchange. So the interrupt was expensive and its one purpose was void.

**It was aimed at the 32 MHz rung, and that rung was already working.** 32 MHz
carries all nine lengths at all six bus clocks - 54 points, 9 bad checks of
32281, `docs/MEASURED.md`, twelfth and fourteenth passes of 2026-12-04 - and
it did so on firmware 0.1.8, which configured this interrupt. The envelope's
edge is 24 MHz.

The edges were counted. At 256 bytes with the generator armed, over 599
snapshots in one attach: 5835 completions and 373,385 rising edges.

```
edges an exchange   373385 / 5835 = 63.99      against 64 words
edges a second      373385 / 1.9 s = 196,500   (attach is 0.1 s of the 2.0)
cross-check         5835 / 1.9 s = 3071 exchanges a second
                    3071 * 64 = 196,544 words a second
```

At 65536 bytes the same ratio gives about 17,200 edges an exchange and one
exchange every 54 milliseconds, so about **318,000 a second**.

**The rate is set by the LINK clock and not by the core clock**, which is the
whole point. One edge a word at a 12.5 MHz bus is a ceiling of
12.5e6 / 32 = **390,625 edges a second**, and the two measured figures are
50% and 82% of it. Descending the core clock does not reduce the edge rate by
one edge; it only reduces the cycles available to serve each one:

| core | cycles an edge at 196,500/s | at 318,000/s | at the 390,625 ceiling |
|---:|---:|---:|---:|
| 480 MHz | 2443 | 1509 | 1229 |
| 240 | 1221 | 755 | 614 |
| 120 | 611 | 377 | 307 |
| 64 | 326 | 201 | 164 |
| **32** | **163** | **101** | **82** |
| **24** | **122** | **75** | **61** |
| 16 | 81 | 50 | 41 |
| 8 | 41 | 25 | 20 |
| 4 | 20 | 13 | 10 |

**The boundary of the recorded envelope is in this table.** 480, 240, 120, 64
and 32 MHz are swept, 54 points each, and every one of them carries the whole
ladder; 24 MHz is the degradation edge, 16 and 8 MHz establish the fallback
alone and fail most of it, and 4 MHz does not service the bus at all. The bold
rows are the last rung that carries every length and the first that does not,
and between them the budget falls from about 80-160 cycles an edge to about
60-120.

**And this table over-predicts the cost, which is recorded here rather than
resolved.** The 32 MHz rung was swept on firmware 0.1.8, which configured this
interrupt, so it carried every length at every bus clock on the 82-to-163
cycle budget its row gives - against the 300 to 900 cycles an edge the
disassembly below charges for one. Both cannot be right, and which of them is
wrong is not established.

#### What one edge costs, from the disassembly of the image that is running

Asked directly: are these all single-cycle operations? The handler is. The
path to it is not, and the path is almost all of the cost.

**`nss_rising` is five instructions** and they are the cheap kind. Its
counter is touched every five microseconds at this rate so its cache line
stays resident, putting the body at something like six to ten cycles:

```
08001ec4 <nss_rising>:
  ldr  r2, [pc, #8]      ; literal 0x24040d30
  ldr  r3, [r2, #0]      ; nss_edges_n
  adds r3, #1
  str  r3, [r2, #0]
  bx   lr
```

`gpio_stm32_isr` is about fifteen instructions of list walking, and
`_isr_wrapper` about ten. All of that is tens of cycles.

**The cost is `stm32_intc_gpio_isr`, and it is a loop over every line in the
interrupt group.** The slave select is PA15, so line 15, so group EXTI15_10 -
six lines, and line 15 is the LAST of them, so every interrupt walks all six
before it finds the one that fired. Each iteration calls
`stm32_exti_is_pending`.

**And `stm32_exti_is_pending` takes a hardware semaphore.** Not a register
read - `z_stm32_hsem_lock`, against the semaphore block at 0x58026400 that
this part shares with its second core:

```
08004808 <z_stm32_hsem_lock.constprop.0>:
  mov.w r3, #1048576       ; the spin limit
  ldr   r1, 0x80000300     ; LOCK | COREID | PROCID
  ldr.w r0, [r2, #0xa4]    ; read HSEM_RLR9 - the atomic take
  cmp   r0, r1
  beq   done               ; acquired
  subs  r3, #1 / bne       ; else spin, up to 1048576 times
```

So one chip-select edge costs, in peripheral accesses on the D3-domain
peripheral bus:

| | reads | writes |
|---|---:|---:|
| `is_pending` x6 lines: semaphore take, EXTI pending, semaphore release | 12 | 6 |
| `clear_pending` for the one line that fired | 1 | 2 |
| **per edge** | **13** | **8** |

**Thirteen blocking reads and eight writes, for one counter increment.** This
bench's own figure for what a peripheral access costs here is
`arm_exchange`'s measured 1360 cycles for its twenty-odd accesses plus two
engine reloads, so tens of cycles each. Twenty-one accesses puts one edge in
the hundreds of cycles, and the honest range is **300 to 900** rather than the
150 guessed above.

**That revises the load upward, not down.** At 196,500 edges a second and 400
cycles an edge the interrupt alone wants 79 million cycles a second: 16% of a
480 MHz core, 33% of 240, 66% of 120 and **more than all of a 64 MHz one**. At
900 cycles it exceeds a 120 MHz core. **The observed envelope does not agree.**
It stops between 32 and 24 MHz, and 64 and 32 MHz both carried every length at
every bus clock on an image that configured this interrupt. So the arithmetic
here is an upper bound on what an edge costs that the measurement contradicts,
and not a reading of where the boundary is.

**For scale, against the thing this platform exists to do.** The demonstration
tenant is a four-channel converter streaming at up to about 32 kSPS, which is
128,000 samples a second. The link takes **196,500 interrupts a second** to
count chip-select edges at the fallback length, and about 318,000 at the
ceiling. So the transport's bookkeeping interrupt fires more often than the
acquisition it is carrying produces samples, and it does it to maintain one
counter that no decision reads.

**The semaphore is the part to be alarmed about.** It is correct code - the
EXTI registers are shared between the two cores, so Zephyr serializes them -
written on the assumption that an EXTI interrupt is an occasional event. Here
it was taken and released seven times per chip-select edge, about 1.4 million
times a second, and had the second core ever held it this handler would have
spun up to a million iterations inside an interrupt.

**The test that would settle it was not a clock change, and it has been run.**
The interrupt incremented one counter and could not detect what it was named
for, so removing it was a small change with a quantified prediction: the 32 MHz
rung carries traffic afterwards, or this account is wrong. The prediction had
no room to come true, because 32 MHz was carrying every length at every bus
clock before the removal; and at 480 MHz afterwards the exchange rate moved
0.4% and the return path collapsed to the same size and shape. So the removal
is kept for the idle time it returns, and the edge interrupt is not the
explanation this section offered it as.

**Two: `stall_reason` decides its timeout from a coin flip.** It reads
`gpio_pin_get_dt(&nss)` to tell an abandoned exchange from a controller
pausing mid-exchange, and chooses 8 polls or 200 polls on the answer. That is
an instantaneous level of a line toggling at hundreds of kilohertz, so the
choice between a 400-millisecond bound and a 10-second one is made at random.
It explains `stall_paused` reading 400 in one run and 0 in another with the
same load.

**Three: the refill-pause reasoning in `arm_exchange` has the wrong premise.**
It says a 256-byte exchange "is exactly one load and is clocked end to end
with no pause", and that every longer length "has a refill pause in the middle
of every exchange, which this read as a stop" - concluding that only the
paused case is reachable above the fallback. Chip select is negated per word
at 256 as well, 64 times an exchange. What differs between the lengths is how
many negations happen, not whether any do. The conclusion that 256 was the only
length that worked may still be right, but this is not the reason.

Also flagged for re-measurement: the note that "a healthy 512-byte exchange
was measured at 22.7 releases". 512 bytes is 128 words and would be about 128
releases now. That figure predates the move to 32-bit words and fits neither
the old width nor the new one.

#### Three claims were made and withdrawn in one day, all the same mistake

Recorded because the pattern matters more than any of them:

- **Six and a half armings per exchange** - two counters read through two
  separate verb round trips, so the gap between the reads was counted as
  armings. Withdrawn above.
- **Six armings before the first completion** - the four addresses in one
  snapshot are read about 1.4 ms apart, and at 164 microseconds an exchange
  that is eight exchanges. Falsified by reversing the address order, which
  flipped which counter appeared to lead: with `dwt_arm_n` read last it led,
  and with `eot_n` read last it led instead. No code change, and it settled
  the question in one run.
- **A chip-select storm before the collapse** - `nss_edges_n` climbing while
  `eot_n` sat still for seven snapshots, which is the signature the counters'
  own documentation names. It is also exactly what one normal 54-millisecond
  exchange looks like when the only column moving is the edge count. The
  healthy stretch fifty exchanges earlier reads identically.

All three are the same error: **ordering read as causation.** The guard that
works is the one applied in the second case - change the observation order and
see whether the finding moves with it.

### Why the next step needed a flash

The missing measurement is the coprocessor's own `check_errors` and
`exchanges` bracketed around the window, and **no verb can take it** - a verb
is link traffic inside the window being measured, which is the same trap the
driver-side bracket just had to be moved to avoid.

`tools/m7peek.py` is the instrument for it: it reads coprocessor memory over
the debug port with `reset_config none` and no `reset halt`, so it neither
resets nor halts the part and it works when the link does not. Sampling those
two counters through it costs the link nothing at all.

What it needs is addresses, and addresses come from `nm` on the ELF of the
image that is actually running - the counters are `static`, so an address from
one build read against another returns a plausible number from the wrong
variable. The running image is 0.1.11 and this tree no longer matches it. So
the flash that carries the announcement unit fix and the `fill_total` format
fix is also what makes this measurement possible, by leaving a matching ELF.

**And the collapse has a signature nothing else in this tree reports:
`armings` against `cp_exch`.** One arming an exchange is health - 15/15 at
65536, 1182/1179 and 5944/5942 at 512. The collapsing run is **15376 armings
for 2320 exchanges**, six and a half re-armings for every exchange that
completed, with the stall path's own counters flat and `arm_failures` at 0. So
something re-arms the peripheral repeatedly without an exchange completing,
and that is where to look next rather than in the quantities the arming is
given.

**This sweep was confounded, and the fix is in.** Every counter above is
bracketed around the whole capture call - the half-second drain, then the
window, then a tail read of up to five seconds - so at a short window it
describes the call and not the window. The worst of it: the 0.5-second run
reports 29119 driver exchanges, which the link cannot carry at any length in
half a second, because nearly all of them happened in the five-second tail
after the collapse, flat out at 256.

`tools/board/linkfill_board.py` now reads the driver's `crc_errors` and
`crc_checked` out of sysfs either side of the body read alone. Those two
bracket the window exactly, cost no link traffic, and are reported in their
own table. **The coprocessor's exchange count cannot join them** - it is
published by a verb, and a verb inside the window is traffic in the thing
being measured - so the call-spanning pair is kept for the comparison against
it rather than subtracting across two different intervals.

**And the six-and-a-half-to-one arming ratio is withdrawn too.** It was
defended here on the grounds that a ratio of two counters over the same
interval survives not knowing the interval. They are not over the same
interval. `wire` and `dwt` are separate verb round trips taken one after the
other, and during a collapse a verb read retries for seconds while the link
runs flat out at the fallback - so the `dwt` bracket closes strictly later
than the `wire` one, and the extra armings are the exchanges that happened
between two reads. The same skew explains the negative `missed`.

The arithmetic that should have caught it at once: 16199 armings against 2532
exchanges needs 13667 armings from somewhere, and there is nowhere for them to
come from. Every exchange completion arms exactly once, `short_exchanges` is
0, `arm_failures` is 0, `rx_parked` is 0, and `stalls` is 2 - so no caller of
`arm_exchange` can account for them. A figure with no mechanism available to
produce it is a measurement fault, and it was read as a finding instead.

`tools/linkfill.py` now takes a second `wire` read after the `dwt` one and
prints the arming count only when the exchanges between them are under 2% of
the delta being reported.

Closing the `length-gate-one-direction` gap in `tools/linkgaps.py` asks the
other half: what those 43 errors a length do under host-driven traffic alone,
with the counter that can see them.

## The coprocessor restarted itself, and the recovery path worked

The 65536 run at a two-second window ended with no reply to the disarm verb
and **7,662,127 frame resyncs** - the frame layer shifting one byte at a time
through continuous garbage. The next read showed `uptime_ms 102433` against a
cumulative exchange count that had gone from over 71000 to 7414.

It left a note. `whoami` reports:

```
restart    could not announce a waiting reply
```

That is `BOOTEPOCH_REASON_MUTE`, set by `mute_restart` in
`m7/src/x8h7_slave_thread.c` and stored in a register the reset does not clear.
The condition is `X8H7_MUTE_LIMIT` idle-timer wake-ups - about ten seconds -
with a reply built and the request line never clocked. The comment beside it
says why a restart rather than a retry: being mute cannot be inspected from
inside, because every counter that would name the stuck queue is published by
a verb and a verb needs the channel that is broken.

**So the last-resort recovery fired in anger for the first time, and it
worked.** The boot epoch reached 170, the reason survived the reset, and the
three 512-byte runs taken afterwards all completed. Before this bound existed
the only cure was a person resetting the part by hand.

Two things follow that the ladder did not show. **Driving the return path at
65536 can take the link past a revert into silence**, which is a worse
outcome than the reverts tabulated above and did not happen in any of the
three earlier ladder runs - so it is intermittent, which is itself the margin
signature. And **a restart is now a thing a measurement can cause**, so an
exchange count or an uptime that has gone backwards between two runs is to be
read as a restart rather than as a counter being misread.

**A smaller open blemish, recorded so it is not mistaken for a pass.** The
256-byte control has lost exactly 240 bytes - one exchange's worth of fill,
one break - in two runs of three, with `bad_rx`, `udr` and `missed` all at
zero and no counter moving at either end. Nothing on the wire failed, so the
capture boundary is the place to look first: the disarming frame can be
written while fill is still in flight. It is 240 bytes in 1.5 million and it
is not the ladder's finding, but a tool that reports a loss nothing caused
needs its boundary settled before the next figure is believed.

## 2026-12-06: the open question was two questions, and four accounts are gone

Everything below is at a **32 MHz core**, on firmware with the slave-select
interrupt removed, the arming path collapsed and the C library built for
speed. The link clock is 12.5 MHz unless a line says otherwise.

### Separating the generator from the length, which had never been done

Every run that collapsed changed the length AND armed the generator. The
`--idle` control removed the generator but also removed almost all the
exchanges, so it separated neither. The two remaining cells, measured:

| | generator off | generator on |
|---|---|---|
| fallback, no length change | clean | **clean** |
| length changed | **clean** | collapses |

**The fallback under full return-path load is completely clean.** Thirty
seconds, no `set_exchange` call of any kind:

```
exchanges       +17496      generator produced 4195360 bytes
short_exchanges     +0      bytes lost 0  (0.0000%)
check_errors        +0      no discontinuity in the pattern
spi_udr             +0
```

Every error counter frozen. So the generator is not the fault, and neither
is sustained return-path traffic. **It takes a length change.**

### The tail clear is not the mechanism

The one quantity that is large only in the failing cell is the tail of the
transmit slot, which `build_into` clears to the length in force rather than
to the payload - 8 bytes at the fallback, 264 at 512, 65288 at the ceiling.
The fill size changes that tail without changing anything else, so one
variable moves:

```
 length  fill  region  tail   bad_rx  udr  reverts  bld us/x
    512   240     504   264       15   12        1      32.4
    512   500     504     4       15   12        1      31.8
```

**Identical.** A 66-fold change in the tail moved nothing. That was the
leading candidate and it is gone.

### A revert needs eight CONSECUTIVE failures, so the failures are bursty

`x8h7x_note_invalid` advances `idle_run` and retreats at
`X8H7X_IDLE_LIMIT`, which is 8 - and `x8h7x_note_valid` clears the run, with
a selftest asserting "a valid exchange clears the run, so an occasional bad
one never accumulates into a revert across a long clean period".

So a run that reverts with 15 counted failures among 11258 exchanges did not
fail at 0.089%. **At least 8 of those 15 arrived consecutively.** The shape
is one burst, not a rate, which is a far tighter target than "collapses".

### SHORT EXCHANGES ADVANCE NO RECOVERY COUNTER, AND THEY ARE THE MAJORITY

The largest finding here, and it is an accounting fault rather than a link
fault.

`x8h7x_exchange_done` on a short exchange increments `short_exchanges`,
re-arms and returns. It touches neither `idle_run` nor `settle_left`. Then
the transport's completion handler returns on that path **before** it stores
the check result:

```c
	if (rc == X8H7X_SHORT) {
		short_armed_words = armed;
		short_moved_words = moved;
		...
		arm_or_park(&next);
		return;                            /* returns here */
	}
	...
	if (rc == X8H7X_TAKEN) {
		rx_len_of[finished_rx] = armed;
		rx_bad_of[finished_rx] = check_bad;    /* never reached */
	}
```

So the slot is never handed to the thread, `check_dropped` never
increments, and `xchg_note_invalid` is never called for it. Three counters
agree, read off one image:

```
check_errors     1873     the handler, on the hardware CRCERR flag
short_exchanges  1873     the library, comparing the transfer registers
check_dropped       1     the thread's bad-check branch
```

Every check error was also a short exchange. **Exactly one was not**, and
that one reached the thread correctly.

The comment on that branch says "A failed check is the signal the fallback
runs on". That signal is reaching the thread **once in 1873**. The detector
that decides a length is not working cannot see the failure that dominates,
and the reverts that do happen come from a different and much smaller
population - header parses that failed on exchanges which were taken.

**Dropping a short exchange's payload is right**; the bytes really are
partial. The defect is that it advances nothing, so a link short-exchanging
on every exchange would never retreat to the fallback at all.

### The settling window spends one of its two hundred and fifty-six

Measured per applied length change, generator off, at every length from 512
to the ceiling:

```
    settles            +9
    settle_forgiven    +9      -> 1.00 of the 256-exchange window per change
```

**1.00, not 256, and it does not vary with length.** The window opens with
256 credits, one failure is forgiven, and then a valid exchange closes it
early - which is what `X8H7X_SETTLE_LIMIT` says it is for. So 255 of 256 is
never spent on an establish.

That also settles what the `forgiven 256` in the armed tables is. It is not
the establish failing. It is the aftermath, spent on a controller still
clocking a length this end had already left, exactly as `ladder` in
`tools/linkfill.py` records.

### A fix withdrawn before it was made, which is why this was measured first

The obvious repair for the accounting fault is to call `x8h7x_note_stopped`
from the short path. **It would have retreated every working length change
at the ceiling.**

`note_stopped` deliberately has no idle run - "a stop is not weak evidence
that something is wrong with the length; it is the peripheral reporting that
the two counts differ" - so once the window is spent it goes straight to the
fallback. And the window is spent after one forgiven failure. A clean
establish at the ceiling produces about 105 short exchanges, all of them
after that first valid exchange closed the window.

`note_invalid`'s eight-consecutive filter is the better fit, and it is not
obviously safe either: an establish at the ceiling is roughly 105 shorts
against 16 valid exchanges, so a run of eight is likely. **Counting short
exchanges needs the window changed as well** - it must not close on the
FIRST valid exchange, because one valid exchange plainly does not mean the
establish is finished.

### So the open question is two questions

A clean establish, generator off, by length:

| length | short exchanges per change | transmit underruns |
|---:|---:|---:|
| 512 | 0 | 0 |
| 1024 | 0 | 0 |
| 2048 | 0 | 0 |
| 4096 | 0 | 0 |
| 65536 | **105.5** | **91** |

**512 through 4096 establish perfectly cleanly** - zero shorts, zero
underruns, one forgiven exchange. Whatever reverts them under generator load
is still unexplained, and it is not the establish.

**The ceiling short-exchanges and underruns on its own**, with no generator,
no reader and no traffic. That is a different fault from the one this
document was opened for, and `spi_udr` names where it is: the transmit side
is not being fed for the whole transfer. The ceiling is also the only length
whose transfer exactly equals `XCHG_STRIDE` and fills its arena slot, which
is worth suspecting before anything subtler.

## 2026-12-07: the reverts were the controller's idle headers, fixed in 0024

Of the two questions above, the first is answered. When the controller has
nothing to send it clocked a header of four zero bytes, which is not an
empty superframe (size 0, check `0x5555`), so the coprocessor counted every
such exchange as invalid. Driving the coprocessor-to-host direction makes
nearly every exchange one where the controller has nothing to send, so once
the settling window was spent, eight in a row reverted the length. Measured
at 1024: `bad_hdr` +6238 in about 6260 exchanges, every captured header
`0x00000000`.

Driver patch 0024 sends a proper empty header. On it, every length from
256 to 65536 holds under full return-path load with no revert, no bad check
and no underrun. It carries 1.39 MB/s of payload at 65536 bytes and a
12.5 MHz link, 97% of the controller's measured wire rate, which costs the
same 2.79 us a word in both directions. The second question - the ceiling
short-exchanging on its own - was not reproduced: 65536 read zero
underruns, though `short_exchanges` itself was not read. Numbers and what is still open are in `docs/MEASURED.md`,
2026-12-07, "driver 0024".

## Reproducing it

Both modes need `X8_PASSWORD` and leave the link at the fallback.

```
python tools/linkfill.py --selftest

python tools/linkfill.py --host portenta-x8.local \
    --ladder 256,512,1024,4096,16384,65536 --seconds 2 --fill 240

python tools/linkfill.py --host portenta-x8.local \
    --ladder 256,512,1024,4096,16384,65536 --seconds 2 --idle
```

`--seconds` is bounded at 30. The reason was that `fill_total` was printed
through an `unsigned` cast of a 64-bit counter and wrapped at 4 GiB, about
thirty seconds at the ceiling. **That was fixed and read back off the wire on
2026-12-05** - see `docs/MEASURED.md` - so the format no longer wraps and the
host's modulo-2^32 deltas are belt and braces rather than the thing holding
the measurement together. The bound is kept because thirty seconds is long
enough for every question asked here and a longer window spends erase-free
but not time-free minutes.
