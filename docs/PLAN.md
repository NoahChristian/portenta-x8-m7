# The plan, re-summarized after Stage 1's measurements

The original plan was written before the link had been measured. It was right
about the shape of the problem and wrong about one number, and the number is
load-bearing: the stages were ordered on the assumption that the transport was
adequate and firmware changes could wait until last. The transport is the
limiting factor, and the transport is firmware.

This file is the current staging. The original is kept for its reasoning on
licensing, prior art and the update pattern, none of which has changed.

## The correction that reorders everything

The plan recorded the per-subframe payload cap as **1024 bytes**. It is **248**:

```c
#define X8H7_BUF_SIZE   (256)
#define X8H7_PKT_SIZE   (X8H7_BUF_SIZE - 8)      /* 248 */
```

and the firmware agrees independently, capping the sum of all subframes at
`SPI_DMA_BUFFER_SIZE - 4`. The error ran in the optimistic direction, so every
capacity figure taken from 1024-byte payloads described a frame this transport
cannot send.

The hard ceiling is a **65536-byte exchange, 65528 of payload**. It read 65535
and 65527 until lengths moved to words on 2026-12-04: `TSIZE` counts data
frames and a frame is a 32-bit word now, so its 16 bits hold 262140 bytes, and
the protocol's 16-bit `size` bounds the payload region rather than the
transfer. `X8H7_SUPERFRAME_CEILING` in `shared/x8h7.h` carries the reasoning.
Between 248 and that is a free choice, and it is the main lever on streaming
speed.

## What is now measured, and what it means

| | |
|---|---|
| one 256-byte transfer | **339 us**, of which 123 is wire and **216 is the controller driver** |
| per-read cost | 982 us: two transfers, ~285 us of coprocessor turnaround, ~20 us of Linux |
| bus clock | **16.67 MHz** — the tree asks 20, the module clock is 50 and only 50/n is producible |
| direct memory access | already in use, 2 completion interrupts and 2 cross-processor calls per transfer |
| streaming today | **732 kB/s** at 248-byte payloads |
| the two requirements | 64 kB/s at the modest rate, **512 kB/s** at the converter's top rate |

**So the link already carries the top rate with about 43% to spare**, and the
reduction boundary is not forced by bandwidth at either rate. That is the
question Stage 1 existed to answer, and the answer is the permissive one.

**~~The binding constraint is per-transfer overhead, not bandwidth.~~
WITHDRAWN 2026-12-01 — the premise was wrong and the table below it was
fiction.** It read: "216 us is charged per transfer regardless of size, so it
is amortized by a bigger frame and by nothing else", and projected

```
frame     payload   at 16.67 MHz   at 25 MHz     <- WITHDRAWN, see below
  256         248       732 kB/s     832 kB/s
 1024        1016      1436 kB/s    1868 kB/s
 4096        4088      1873 kB/s    2677 kB/s
```

The 216 us was measured once, at a 256-byte exchange, and read as a fixed
cost. Fitting later points says the cost is about **0.93 us per *byte* at
25 MHz with an intercept near zero**, and that the fixed part was never 216 —
it is around 62. Measured at 25 MHz: 1024 gives 1105.9 kB/s and 4096 gives
**1081.6**, a loss where the table promised 2677. So the 256-to-1024 move was
right, because it amortized the ~62 us that is really there, and it was also
the end of that road.

**And both figures were taken at a length baked into two images, one flash per
point.** That is why the exchange length was made negotiable on 2026-12-01:
not to chase a large frame, but so the packet-size and clock-rate axes can be
swept properly before any conclusion is drawn about either. Treat the numbers
above this line as provisional until that sweep runs on a link whose own
defects have been fixed — the audits of 2026-12-01 found several, including a
counter cited in a commit message that cannot increment.

## Why the stages had to move

Stage 1 said "no firmware change". Stage 2 said "stock M7 firmware
throughout, so Linux integration is never at risk". Stage 3 was where the
firmware got forked. That ordering was a risk ordering and it was the right
instinct - but it cannot survive the measurement, because:

- **The frame size is the lever on streaming speed**, and it cannot be changed
  on one side. So the remaining Stage 1 deliverable is behind a firmware
  change.
- **The application frame layer assumes more than the transport gives.**
  `LINKF_MAX_FRAME` is 1024 against a 248-byte payload, so every maximal
  application frame spans five exchanges. Correct, because the byte pipe is a
  stream, and five times the overhead.
- **The firmware change that fixes this is small and additive**: three
  constants and a check field, with every peripheral handler untouched. It is
  nothing like the fork Stage 3 described.

## The stages as they now stand

### Stage 1 — bring-up and measurement. Complete except one number.

Done: identity, the i.MX Cortex-M4 question answered (kernel ready, device
tree not), both probe transports, the recovery path proved by using it, the
link's cadence and its cost broken into four measured intervals, the
coprocessor's clock set, and the driver's silent-failure defects fixed.

~~Open and now dependent on Stage 2: **bytes per second at a filled frame.**~~
**Measured 2026-12-02**, once each write filled its exchange: flat at about
1.04 megabytes per second from 1024 bytes upward, 99.6% of the wire at 65532.
The figure that replaces it is not a single number but an envelope - see step
9 of Stage 2.

Also open and independent: the converter's own pin assignment on the 112-pin
package, and the second converter board.

### Stage 2 (new) — our coprocessor firmware, on hardware for the first time.

The stage that did not exist, and the one everything else waits on.

**Steps 1 and 2 are DONE as of 2026-11-29. The transport carries every
exchange the application processor offers, at 100%.** Eight images; what each
one cost and taught is in `docs/MEASURED.md`.

1. **Simplify the slave to single-phase.** DONE. `shared/x8h7_xchg.{c,h}`,
   selftested at both 256 and 1024. `shared/x8h7_phase.{c,h}` kept
   unreferenced with the measurement that retired it.
2. **Build and flash at 256 bytes.** DONE, and it took four defects:

   - the arming order, which enabled the peripheral before the engines and
     needed a hand-primed byte to paper over the gap
   - `CSTART`, set on a peripheral where it is controller-only
   - hardware slave-select where this topology needs software
   - **and the one that actually broke it: re-arming on the slave-select
     edge.** Two times in three the next exchange had already begun before
     the handler ran, so aborting there destroyed a transfer in flight.
     Completion drives the cycle now.

   Verified, and the criterion it was given was wrong - this firmware serves
   only `0x09` and `0x0A`, so **the analog channel erroring is expected**, not
   a regression:

   | | |
   |---|---|
   | exchanges complete | **100%**, measured against the controller's own byte counter by `tools/board/x8m7rate_board.sh` |
   | short exchanges | 0 |
   | arming failures | 0 |
   | frames received | valid headers in both buffer sets |

   **COMPLETE as of 2026-11-29, both peripherals.** `0x09` answers our own
   version string ten times in ten, and a frame round-trips through `0x0A`:
   `m7load.py gate` passes, with `whoami` reporting
   `appid 'portenta-x8-m7 fw 0.1.0'`. Two more defects stood between the
   transport and that, both in the queueing rather than the wire:

   | | |
   |---|---|
   | the request line | released while a built reply was still waiting to be clocked, so a reply left only when other traffic happened to run an exchange: 1 in 3, then 2 in 3, then 10 of 10 once the line was held until the completion interrupt confirmed the set had gone |
   | the outbound queue | sized to one exchange, 256 bytes, while the identity answer is 258 framed - so it was dropped whole, silently, with a reply already counted. The queue now holds a frame, a drop is counted, and an answer longer than one exchange is split across exchanges |
   **REORDERED 2026-12-01, by the owner, and the reason is worth keeping.**
   The check field and the clock now come BEFORE the frame sizes. The frame
   raise was ready first and the earlier order reflected that; but the clock
   changes every throughput figure, so measuring frame sizes before settling
   it means taking every table twice. Settling the rate first makes each table
   permanent. The frame raise loses nothing by waiting - it is built on both
   sides and is not blocked, only sequenced.

   **The gate and the table are different things.** After each coupled change,
   patch 0007's four intervals are re-read: that is a cheap diagnostic that
   says the change took. The comparable throughput tables are the expensive
   artifact and are built once, at the settled rate.

3. **The check field.** Hardware on the coprocessor - its bus peripheral
   computes a 16-bit check for free - and software on the application
   processor, which has no such register. **Driver patch 0009, written and
   compiled 2026-12-01.**

   Each half is pinned to the variant's **published** check value, 0x29B1 over
   "123456789", rather than to the other half: two implementations that agree
   with each other and disagree with the standard pass every end-to-end test.
   The coprocessor's software asserts it in `linkframe_selftest.c`, the driver
   asserts it at probe and refuses to attach if it disagrees, and the
   coprocessor's hardware computes that variant by its peripheral's own
   definition.

   **0009 is safe to carry applied, unlike 0008.** The field is off by default
   and the argument is read-only at 0444, so the module loads with the wire
   format unchanged and must be given `crc_enable=1` to append the two bytes.
   The pairing with the firmware's `X8H7_CHECK_FIELD` is therefore made at
   load time. It is read-only because the field selects a wire format: a write
   under a running link would change the length this end clocks without
   changing the length the coprocessor arms for.

   A bad field **discards the exchange and counts it.** Retry belongs to
   whoever asked for the data - patch 0002's request-reply matching is what
   lets a caller see its reply never arrived - and a retry here would hide the
   error rate the field exists to measure.

   **SUPERSEDED by driver patch 0022, 2026-12-04.** Everything above describes
   a 16-bit field riding two bytes past the transferred length. It is one
   32-bit word now, and it is the LAST word INSIDE the transfer:
   `X8H7_CHECK_POLY` 0x04C11DB7 with an all-ones start, `X8H7_CHECK_BYTES`
   equal to `X8H7_WORD_BYTES`. Nothing is appended, so the wire length is the
   exchange length. `shared/x8h7.h` records why - two bytes that neither
   memory-access engine was programmed to move had no owner, and that is where
   the unexplained fault appeared. The frame layer one level up still carries
   the CRC-16 with the published 0x29B1 vector; the two are different fields at
   different layers, which `docs/MEASURED.md` separates on 2026-12-01.
4. **The clock, and settle it.** 16.67 MHz now, where the vendor's own tree
   runs this link at **10**; the next rate the divider can produce is 25,
   because achievable rates are 50/n and 50/2 is 25 where 50/3 is 16.67.

   **So the step is binary and lands above a reported threshold** - published
   guidance describes corruption above about 22.8 MHz on this family in slave
   mode, in the slave-transmit direction, which is the one this processor
   reads. There is no intermediate rate to back off to. `crc_errors` from step
   3 is the only instrument that separates a faster link from a corrupt one,
   which is why it comes first. If 25 does not hold, that is learned here and
   16.67 becomes permanent, with no table to redo.

   **CLOSED 2026-12-01, and the answer moved the step rather than ending it.**
   25 MHz held: it carries every length at a 480 MHz core with no check error,
   which `docs/timing.md` argues from both datasheets and `docs/MEASURED.md`
   records. So the rate stopped being a setting and became an axis - driver
   patch 0013 makes it writable at runtime and every sweep drives six rates
   from 6.25 to 25 MHz. The rate the link boots and recovers at is **12.5
   MHz**, `X8H7_FALLBACK_HZ`, which is the fastest rate measured clean at the
   slowest core clock swept, and the fallback carries the rate back with the
   length because the coprocessor does not choose the clock.
5. **Raise the frame, and take the tables.** The firmware's exchange constant
   is already `X8H7_SUPERFRAME_ONE_FRAME`, and the driver's `X8H7_BUF_SIZE`
   moves with it as driver patch 0008, **which is in the recipe's source list
   as of 2026-11-29** and has been built.

   **Patch 0008 also widens the driver's cap on a declared payload** from
   `X8H7_BUF_SIZE - 8` to `- 4`. The old bound is four bytes tighter than the
   payload region, so it rejects a legitimate maximal frame; it discarded 177
   of ours before the arithmetic was corrected.

   **1024 is the largest size the vendor's parse path can take as it stands.**
   `pkt_parse` holds `x8h7_pkt_t p;` on the kernel stack and that type carries
   `data[X8H7_PKT_SIZE]`, so the frame grows with the exchange against
   `CONFIG_FRAME_WARN=2048` and a 16 KB stack. 2048 is the first size the
   build warns about and 16384 is the whole stack - and `CONFIG_VMAP_STACK=y`
   makes that a guard-page panic rather than quiet corruption. Sizes and
   consequences are tabulated in `MEASURED.md`.
6. **Move the parse buffer off the stack**, as patch 0010, which is what any
   exchange above about 2 KB needs first. A per-device buffer allocated once
   beside the two that already exist.

   **~~The arithmetic ceiling is a 65535-byte exchange~~ - both the protocol's
   `size` and the coprocessor's transfer size are 16-bit - leaving 65531 of
   payload region and 65519 of application payload once the superframe,
   subframe and extended-length framing are taken off. CORRECTED 2026-12-04,
   when lengths moved to words:** the ceiling is **65536 bytes**, 16384 words,
   leaving **65528** of payload region once the four-byte header and the
   four-byte check word are taken off. Two of the three 16-bit limits behind
   the old figure retired with it, because `TSIZE` counts data frames and a
   frame is a word; `X8H7_SUPERFRAME_CEILING` in `shared/x8h7.h` carries the
   reasoning and `tools/linkcheck.py` asserts the arithmetic. **The gain is
   gone long before it.** Above about 16 KB there is roughly 3% of the wire
   left to collect, while latency grows linearly to 21 ms for one exchange,
   which every bridged peripheral read would also pay. So 16384 is the largest
   size worth measuring, and the ceiling is an argument for step 7 rather than
   a target.
7. **Negotiation — built 2026-12-01, and running on hardware since
   2026-12-04**, and it was built differently from the description this item
   used to carry. That description is kept below, because four of its details
   turned out to be wrong in ways worth recording.

   **What was built:** the host commands a length over the byte pipe with the
   `exch` verb and then writes its own `exchange_bytes` module parameter; the
   coprocessor stages the new length and applies it one arming later, so the
   reply still goes out at the length the host is clocking. Recovery is two
   mechanisms rather than one, because the two mismatch directions look
   nothing alike: a run of 8 invalid exchanges catches the direction where
   exchanges still complete, and a 50 ms timeout sampling the peripheral's
   outstanding-frame count catches the direction where they stop. Both end at
   256. `tools/linkpair.py` asserts the two ends' constants agree, which
   nothing previously did.

   **Where the old description was wrong:**
   - *"The coprocessor requests a size, the host confirms."* The host
     commands; there is no confirmation step, because none is possible. The
     peripheral must be armed at exactly the length the controller will clock
     and cannot know its acknowledgment arrived, so no message makes the
     switch atomic. Convergence comes from both ends choosing the same
     constant, not from agreement.
   - *"reverts to 256 on a timeout"* — correct, and incomplete. A timeout
     alone cannot see a mismatch where exchanges keep completing with garbage,
     which is what happens when this side is armed shorter than the host
     clocks. That needed the second mechanism.
   - *"recovery is a timeout rather than a coprocessor reset"* — true now, and
     it was not true when written: the recovery it names did not exist, and
     `x8h7_slave.c` recorded the gap as "Not built".
   - *"This is what makes the latency above tolerable: streaming takes the
     large exchange while peripheral reads keep a small one."* Superseded. The
     frame-size measurement found no large exchange worth having, so the
     reason to have negotiation is now measurement and mismatch recovery
     rather than streaming throughput. See `docs/MEASURED.md`, 2026-12-01.

   **Still to do, narrowed 2026-12-05.** A size change commanded and used is
   proved: `tools/linkfill.py --ladder` moves both ends to each of six lengths
   with 0 check errors across every change, and `tools/linklen.py` requires
   establishment of nine lengths before any sweep is believed. Both ends have
   also been seen to reach 256 on their own with no reset - that is what the
   reverts recorded in `docs/returnpath.md` are. What has NOT been run is the
   deliberate half: a command dropped on purpose, rather than the retreat
   arriving as a consequence of traffic the far end could not carry.
8. **Decide which bridged peripherals to answer**, and write up what was given
   up.

   **~~`0x09` is not optional - the vendor's update script reads it.~~
   Corrected 2026-12-03, by measuring it.** The claim had been repeated here
   and in the reasoning built on it, and was never tested. On the running
   image exactly one installed file names the identity file,
   `/usr/arduino/extra/program-h7.sh`, and **no service unit names it at
   all** - the units mentioning the coprocessor are the Cortex-M4 ELF watcher
   and its forwarder, plus this project's own two. Nothing polls it, and the
   file's last access matches a read made by hand from this bench rather than
   any automated reader.

   So the accurate statement is that **`0x09` is optional unless that one
   script is run, and this project never runs it**: `tools/m7load.py` stages,
   flashes, gates and confirms over the debug port and never reads the
   identity file. Answering `0x09` is a compatibility courtesy that costs a
   few lines and keeps the vendor's manual path working. It is not a
   constraint on the identifier space, and it is not a reason to treat the
   vendor's assignment of meaning as binding on a channel this project
   defines.

   Note that
   four of the first seven driver patches fix silent-failure defects in the
   analog, clock and input paths; if the firmware stops answering those
   peripherals, those patches stay correct and stop mattering, which argues
   for reimplementing the handlers actually used rather than none.

9. **Descend the core clock, and map an envelope rather than chase a peak.**
   Nine rungs from one divider table in `m7/boards/coreclock.overlay` - 480,
   240, 120, 64, 32, 24, 16, 8 and 4 MHz - each built from the overlay and
   swept over the fine length list at every bus clock the divider can make.

   **The deliverable is the set of workable triples**, core clock by bus clock
   by exchange length, **and it is not a full rectangle.** A slow rung may
   carry 4 kilobytes at a 6 MHz bus and nothing above it; that is a limit of
   the part at that clock. The fields the coprocessor sends ahead of the
   traffic - the length in force, the epoch, the rate it can service - exist
   to declare exactly that, so a rung that answers and refuses a size has
   declared its limit and the mechanism has worked. **A refused combination is
   an entry in the table, not a defect to debug.**

   **A rung that stops answering is the other kind of failure**, and the
   distinction is the one to hold on to: it has declared nothing. Check that a
   refusal was clean - announcement intact, counters moving, flow control
   behaving - before treating anything as broken, and do not read this step as
   permission to leave a silent rung alone.

   **What has to hold at every rung is the real success criterion: the link
   does not race.** The handshake says only that nothing more can be received
   at this moment, and it carries no promise about when. Release may come a
   second, a minute or an hour later. So no timeout, no run of invalid
   exchanges and no idle limit may fire while the flow line is asserted, and a
   park held for longer than every deadline in the transport has to end in the
   link resuming. That is a test to run deliberately, because a park that has
   only ever lasted microseconds because the processor was fast enough is
   untested. Mismatch recovery is the one timeout that is wanted here, and it
   fires on a wire that cannot be decoded - never on a far end that said "not
   now".

   **THE LENGTH AXIS IS A REQUIRED GATE ON EVERY ONE OF THESE RUNGS, added
   2026-12-04.** `tools/linklen.py` walks the ladder from the fallback to the
   ceiling and requires of each length that it establishes, that traffic
   flows at it, and that its check field is clean over a nonzero checked
   count. `tools/linktable.py` refuses with exit 4 and writes no row when the
   running firmware has no recorded pass, and there is no flag to skip it.
   The gate runs at 64 MHz or above and refuses below that itself: the length
   axis belongs to the code, while these rungs measure what the silicon
   carries, so a failure at 16 MHz would name the wrong thing. Its record is
   keyed on the firmware version rather than the image digest, because every
   rung here is a separate build differing only in a clock divider.

   It exists because the only thing in a sweep's output that says how many
   lengths it covered is its row count. On 2026-12-04 seven rungs were
   recorded while eight of nine lengths refused to establish; the sweep
   printed `SKIPPED` eight times a rung and the tables still read as rung
   measurements.

   **Where this stands, 2026-12-04.** Seven rungs - 480, 240, 120, 64, 32, 24
   and 16 MHz - have six points each in `sweep_log.csv`, **all at the 256-byte
   fallback and none of them an envelope**, because no length above it would
   establish on fw 0.1.7. What they do establish is the fallback's own floor:
   480 through 32 MHz carry it clean at all six bus clocks, 24 MHz carries it
   with 4% of checks bad at a 6.25 MHz bus rising to 55% at 25 MHz while the
   coprocessor reaches 99.9% busy, and 16 MHz fails 92% to 98% of its checks
   at every bus clock and answers no load verb. 8 and 4 MHz are unflashed.

   **32 MHz is sorted.** It was the second kind of failure - a healthy wire
   declaring nothing - and now carries the fallback with **0 of 2869 checks
   bad at a 25 MHz bus**, where the archived table has 625 of 2090. What
   changed is the four unit faults folded into `main` on 2026-12-04, not
   anything about that rung.

   **The open item is the negotiation, not the next rung.** Each end retreats
   to the fallback before the other can follow.
   `docs/measured/sweeps/coreclock-60mhz.md` is the same board carrying 256 to
   65532 bytes with zero check errors on 2026-12-01, so this is a regression
   and the capability is not hypothetical.

   **SUPERSEDED, later on 2026-12-04.** The three paragraphs above
   describe the fallback-only state on fw 0.1.7, and the envelope was swept
   that evening on fw 0.1.8 and then re-swept with the coprocessor sampler
   fixed. What the log holds now, per `docs/MEASURED.md`'s twelfth and
   fourteenth passes:

   | core clock | points of 54 | checks bad | what it carries |
   |---:|---:|---|---|
   | 480, 240, 120, 64 MHz | 54 each | 0 | the whole ladder, 256 to 65536 |
   | **32 MHz** | 54 | 9 of 32281 | the whole ladder |
   | 24 MHz | 29 to 40 | 36% | most lengths, and which ones varies |
   | 16 MHz | 6 | 87% | the fallback alone |
   | 8 MHz | 6 | 91% | the fallback alone |
   | 4 MHz | 0 | - | nothing; no transfers, no verb answers |

   So **32 MHz is the slowest core clock that carries every length at every
   bus clock**, 24 MHz is the degradation edge, 8 MHz is flashed rather than
   unflashed, and 4 MHz is the only rung still unmeasurable. The negotiation
   regression named above is closed **in the host-to-coprocessor direction**,
   which is the direction these sweeps drive; the other direction is
   `docs/returnpath.md`, where no length above the fallback yet survives
   sustained traffic.

   **The version number stops moving per build at this point.** It went 0.1.0
   to 0.1.5 in one afternoon and four of those steps were wrong diagnoses of a
   single failure, each flashed and disproved. The trial-and-confirm path
   already identifies every image by its own hash - that is what refused a
   stale image by name that same afternoon - so a diagnostic build needs no
   number. The next bump belongs to the image that carries the slow rungs.

**Order matters and each step is verified alone**, because a dead link gives
the same symptom whatever caused it.

**The licensing decision, taken 2026-11-29 in the expensive direction.**
Zephyr for the coprocessor, so the firmware stays MIT. Patching the vendor's
GPL-3.0 firmware would have been three constants and a check field; the
independent-implementation path is more work and was chosen anyway. It is **not
clean-room** - `docs/PROVENANCE.md` records which copyleft works were read and
what was taken from each. The reasoning, in the
owner's terms: the firmware is the part another project might load onto this
platform and it is worth more to them permissively licensed, the driver half is
doing a different job and packages neatly as GPL on its own, and intermingling
the two is what gets confusing on an acquisition platform. "May I use this?"
should have one answer per directory.

```
kernel/x8h7/     GPL-2.0-or-later   patches to the vendor's kernel modules
everything else  MIT                firmware, host tools, shared layers, board
```

So `m7-fw/` - the GPL-3.0 quarantine the original scaffolding reserved - is not
going to exist.

**And most of the Zephyr work is already done**, which the original plan does
not record because it was written when the directory was empty:

| | |
|---|---|
| `boards/arduino/portenta_x8/` | the board definition, both cores: device trees, defconfigs, `Kconfig`, `board.cmake` |
| `shared/x8h7.{c,h}` | the vendor wire format, implemented from its published document, with a selftest. **Not clean-room** — the peripheral identifiers and the two length constants came from the vendor's kernel modules, per `docs/PROVENANCE.md` |
| `m7/src/x8h7_slave.c` | drives the peripheral at register level, because Zephyr's peripheral-mode API has no slave-select callback and refuses direct memory access outright. 572 lines when this table was written on 2026-11-29; 4320 on 2026-12-05 |
| `m7/src/main.c` | wires identity, the verb table, the frame layer and the acquisition seam together. 443 lines then; 2695 on 2026-12-05 |

**~~None of it has run on hardware.~~ Out of date since 2026-11-29**, when
the health gate passed on our own firmware; it has since run at 256, 1024 and
4096.

**Two further decisions**, both taken on the measurements:

- **Single-phase exchange**, not *fixed-size* — the length is negotiated at
  runtime as of 2026-12-01. One transfer per exchange rather than the
  document's header-then-payload pair. **The reason originally given here is
  withdrawn**: it said the 216 us is charged per transfer so two phases would
  charge it four times per read, and that premise did not survive measurement
  (the cost is per byte, with a fixed part near 62 us). The decision stands on
  the other half of its own rationale — it retires the most delicate code in
  the tree, the slave-select-edge re-arming inside the window the document
  calls "before the 2nd CS falling edge" — and two phases do still cost one
  more ~62 us setup per exchange. `shared/x8h7_phase.{c,h}` is kept unused
  rather than deleted.
- **A 1024-byte exchange as the boot default**, 1020 of payload. One
  application frame fits one exchange, which it cannot at 248. The claim that
  "4096 waits for negotiation, because alone it would quadruple every
  peripheral read's latency for a further 43%" is **withdrawn**: 4096 was
  measured 2.2% *worse* than 1024, so there was no further 43% to buy. 4096 is
  now reachable without a flash, which makes it a measurement rather than a
  commitment.

### Stage 3 (was Stage 2) — the application layers, on hardware.

**Mostly written already**, which the original plan could not know:
`m7/src/main.c` wires the identity core, the verb table, the frame layer, the
acquisition seam and bus statistics together, and each shared layer has its own
selftest. **`whoami` now answers over hardware**, as of 2026-11-29: the host
client reads the whole report off the board and `gate` passes on it. What is
left of this stage is the negotiation and refusal paths, which the selftests
cover and hardware has not seen - an unsupported major returning the preamble
and stopping, the host client refusing on mismatch - and the acquisition seam
driven from the synthetic source end to end.

**Its original premise is gone.** Stage 2 put this on the Cortex-M4
specifically to keep the Cortex-M7 stock; the M7 is ours now, so it runs there,
and the M4 becomes a later choice for hard real time rather than a
prerequisite. The `0x0A` byte pipe's forwarding to the second core has still
never been exercised and that core's flash reads erased.

Register the `appid` before writing `#define WHOAMI_APP`.

### Stage 4 (was Stage 3) — the converter, streaming, all three cores.

Still the stopping point, and **minus the fork, which has become
unnecessary**: the firmware is ours from Stage 2 onward, so there is nothing to
fork and no "keep every stock peripheral working" constraint - that is replaced
by a deliberate list of which peripherals are answered.

The converter moves onto the Cortex-M7, and Linux becomes the flashing
authority for both cores with the confirm-or-revert pattern the bank switch
already proves.

## What has not changed

The scope line: measure, never act. The identity and framing layers
to be vendored rather than rewritten. The update pattern: locally triggered,
signature verified before staging, distinct per-core magics, confirmed by a
health gate, pending state on disk. And the single biggest architectural
advantage of this board - Linux owns the flash of both coprocessor cores over
the debug port, so a bad image is recovered locally and automatically, which
has now been exercised four times in one afternoon on kernels that would not
boot.
