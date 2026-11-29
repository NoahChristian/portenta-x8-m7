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

The hard ceiling is a **65535-byte frame, 65527 of payload**, set identically
by the protocol's 16-bit `size` field and the coprocessor's 16-bit `TSIZE`.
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

**The binding constraint is per-transfer overhead, not bandwidth.** The plan
predicted exactly that - "bandwidth is probably not the binding constraint,
cadence is" - and it is now quantified: 216 us is charged per transfer
regardless of size, so it is amortized by a bigger frame and by nothing else.

```
frame     payload   at 16.67 MHz   at 25 MHz
  256         248       732 kB/s     832 kB/s
 1024        1016      1436 kB/s    1868 kB/s
 4096        4088      1873 kB/s    2677 kB/s
```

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

Open and now dependent on Stage 2: **bytes per second at a filled frame.** It
cannot be measured while every transfer is 256 bytes, because there is no
size to sweep.

Also open and independent: the converter's own pin assignment on the 112-pin
package, and the second converter board.

### Stage 2 (new) — the transport. A minimal, additive firmware change.

The stage that did not exist, and the one everything else waits on.

1. **Frame size, both sides together.** 256 to 1024 first, which doubles
   streaming and keeps peripheral-read latency near today's. 4096 later, with
   negotiation, because on its own it would quadruple the latency of every
   analog, clock and input read for a further 30%.
2. **A check field.** Hardware on the coprocessor - its bus peripheral
   computes a 16-bit check for free, and a bit-serial register with polynomial
   0x1021 and an all-ones start is provably the same function as
   `linkf_crc16`, which has a published test vector. Software on the
   application processor, where the cycles are cheap. Always clocked so the
   length arithmetic stays one number plus a constant; checked by policy, so
   it can be a command or ignored.
3. **A retry on a bad check field**, not a stall. Corruption is detected and
   the exchange is repeated; the error count is the quality measurement.
4. **The clock, 20 to 25 MHz.** One number in a device tree overlay, and 25
   lands exactly on 50/2 where 20 is served with 16.67. Worth doing after the
   check field exists, because that is what can tell a faster link from a
   corrupt one.
5. **Negotiation.** The coprocessor already has the one thing that makes it
   possible - it can ask for an exchange. It requests a size, the host
   confirms, both switch, and either side that then sees nothing valid reverts
   to 256 on a timeout. 256 is the fallback both sides always know, so
   recovery is a timeout rather than a coprocessor reset.

**Order matters and each step is verified alone**, because a dead link gives
the same symptom whatever caused it.

**The licensing decision this forces.** The original plan chose Zephyr for the
Cortex-M7 specifically so the tree could stay MIT, treating a fork of
Arduino's GPL-3.0 firmware as the fallback. But the transport work is three
constants and a check field in that firmware, against a clean-room SPI slave,
direct memory access plumbing and every peripheral handler in Zephyr. **The
cheap path is the GPL one.** That is a decision to take deliberately rather
than arrive at: patch the vendor firmware now and keep those patches in their
own GPL-3.0 directory, or pay for Zephyr first. Nothing is conveyed to anyone
today, so copyleft binds nothing yet either way.

### Stage 3 (was Stage 2) — protocol, identity and the host client.

Unchanged in content: vendor `whoami_core`, register an `appid`, the framing
and verb table on a coprocessor core, the host client, and the acquisition
seam driven from a synthetic source.

What changed is that it now sits on a transport that carries its 1024-byte
frames in one exchange rather than five, and that the `0x0A` byte pipe's
forwarding to the second core has still never been exercised - the second
core's flash reads erased, so there is no application there yet.

### Stage 4 (was Stage 3) — the converter, streaming, all three cores.

Unchanged, and still the stopping point. The fork is additive, every stock
peripheral keeps working, the converter moves onto the Cortex-M7, and Linux
becomes the flashing authority for both cores with the confirm-or-revert
pattern the bank switch already proves.

## What has not changed

The scope line: measure, never act. The identity and framing layers
to be vendored rather than rewritten. The update pattern: locally triggered,
signature verified before staging, distinct per-core magics, confirmed by a
health gate, pending state on disk. And the single biggest architectural
advantage of this board - Linux owns the flash of both coprocessor cores over
the debug port, so a bad image is recovered locally and automatically, which
has now been exercised four times in one afternoon on kernels that would not
boot.
