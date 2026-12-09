# Frame-level retransmission, costed and not recommended

Why this file exists: this is the costing of an option that was
considered and rejected, which is reference material rather than work
remaining. It was written into `NEXT.md` on 2026-12-05 and moved out
the same day, because a next-steps document that carries the
reasoning behind decisions already taken is how that file grew to 958
lines with its own closures buried sixty lines above the claims they
retire.

Asked 2026-12-05: is there a mechanism that resends what a length
change drops, and would a 65536-to-256 transition turn one loss into
255 small retransmissions? There is no such mechanism, and the 255 is
the right order of magnitude for what adding one would cost.


**Asked 2026-12-05: is there a mechanism that resends what a length change
drops, and would a 65536-to-256 transition turn one loss into 255 small
retransmissions?** There is no such mechanism, and the 255 is the right order
of magnitude for what adding one would cost. Both halves are worth writing
down, because the second is the argument against building it.

#### What exists today, so the gap is stated before it is costed

Three facts, each from one place in the tree:

- **A failed check discards the superframe and asks for nothing.**
  `m7/src/x8h7_slave_thread.c`, the `bad` branch of the consumer: the
  payload is dropped before its header is parsed, because a four-byte header
  guarded by one exclusive-or of its own length will usually still check out
  over corrupted bytes.
- **The outgoing slot is freed on clock-out.** `shared/x8h7_xchg.c`,
  `x8h7x_exchange_done`: "THE OUTGOING SLOT HAS BEEN CLOCKED, so it is free."
  The slot is released before and regardless of what the far end made of it,
  so no copy is retained to resend.
- **No acknowledgment travels back.** The check verdict appears only in the
  receiver's own counter. Neither end can learn that a particular exchange was
  lost, so there is no event to retransmit on.

The one exception is not retransmission: a SHORT exchange re-arms the same
buffer at the same length, on the reading that its data did not all leave.
It never breaks a superframe into smaller sends.

**That reading was wrong at least once, found 2026-12-09.** With the
coprocessor's core halted, an exchange the host had taken whole was counted
62 of 63 words, re-sent, and delivered twice. A short count does not prove
the far end missed the frame. Since then every non-empty superframe from the
coprocessor carries a frame stamp, and the host drops a repeat: see
`docs/PROTOCOL.md`, "The frame stamp". The re-arm stays. When the count is
right, it is what delivers the frame at all.

Retry in this system lives at the verb layer and nowhere else: the caller
re-issues a request whose reply timed out, matched by request identifier. That
costs one round trip. Below that, loss is deliberate - the acquisition seam is
a depth-one overwriting queue, so a slow consumer loses samples rather than
stalling acquisition.

#### The ratio, which is what makes this expensive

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

#### What the rest of it would cost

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

#### Why it is the wrong instrument for the loss it would be aimed at

**The measured losses are concentrated in the length-change window, not spread
over running traffic.** On 0.1.10 at 480 MHz, one nine-length ladder produced
256 check errors with `check_dropped` 256 and `settle_forgiven` 264 - every
one of them inside the nine change windows, and none outside. A mechanism that
recovers in-window losses at the 265:1 ratio counted above is paying the worst
price for the one case whose cause is addressable directly.

**And the frame is the wrong granularity even for random corruption.** A bad
exchange check discards all 63 frames in that exchange, so per-frame
acknowledgments would be acknowledging 63 frames that were lost as one event.
The granularity that matches the loss is the exchange, and an exchange-level
"resend superframe N" needs exactly the retained superframe that
`x8h7x_exchange_done` frees on clock-out.

#### What to do instead, cheapest first

1. **Make the loss visible to the application.** There is no sequence number
   anywhere in the frame layer, so a consumer cannot tell that a gap happened
   at all - it sees a shorter stream. One counter per direction in a new frame
   type is skippable by an old peer, costs no retained buffers, and lets a
   tenant decide for itself whether to re-request. This is the item worth
   doing and it is not retransmission.

   **Half of it is already built, which this item failed to say.** The
   generator behind `V_TXFILL` writes an incrementing byte into every byte of
   fill it produces and never restarts the counter, so a duplicate or a gap on
   the coprocessor-to-host direction is visible at the far end - and
   `tools/linkfill.py` reads it. What that pattern cannot do is size a loss: it
   is eight bits wide, so a 256-byte gap is invisible and a 65528-byte one
   reads as a jump of 248, which is why the tool reads the generator's own
   `fill_total` alongside it. A counter in a frame type is what a tenant's own
   data would carry; the pattern belongs to the transport, and it exists on
   the transmit side only.
2. **Attack the change window rather than its consequences.** **The premise
   of this item was wrong, and the correction is the useful part.** An earlier
   draft said the state machine already holds a length RISE until both rings
   are idle, and asked whether a FALL could be arranged the same way. Nothing
   holds the length at all. It applies at one arming, two exchanges after the
   command, and `arm_active` in `shared/x8h7_xchg.c` records the three
   attempts at gating it and what each one cost: an arena divided for a length
   that had not arrived; a deadlock from parking while waiting for a ring that
   needs completed exchanges to drain; and, measured at 120 MHz, a coprocessor
   that reached its invalid-exchange limit during the wait and replaced the
   staged rise with the fallback, so no length above 256 could be established
   at that rung at all. Two rungs of a sweep went into finding that out.

   So there is no mechanism here to extend to a fall. The conclusion recorded
   beside that code is that the division of the arena may not depend on the
   length in force, because the length is negotiated with another processor on
   a deadline neither end controls.
3. **Only then consider retention**, and at the exchange rather than the
   frame, with the ratio above as the thing to be beaten.

**Not blocked on anything.** This is a decision not taken, costed so that
taking it does not start with the arithmetic.
