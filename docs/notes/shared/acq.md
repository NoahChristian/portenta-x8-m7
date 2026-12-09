# Notes on `shared/acq.h`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## The seam and its four invariants

**This is the slot a later project fills.** Everything above it - the framing, the
verbs, the identity report - is finished and does not know what a sample is.
Everything below it is one converter's driver. The whole value of the boundary
is that a block says enough about itself that a consumer never has to ask the
producer a question.

**Four invariants.** Each one exists because the obvious alternative has already
cost somebody real time, on this bench or a neighboring one.

1. **The interval is measured, not nominal.** A block carries the span it actually
   covered, taken from a counter, not the span it was supposed to cover. A
   consumer integrating energy, or deriving a rate, is wrong by exactly the
   clock error if it trusts the nominal figure - and a drifting boundary once
   over-reported an integral by a fifth without anything looking broken.

2. **A missing conversion is represented, not skipped.** Every position in a block
   has a sample and a provenance flag. A consumer can then treat consecutive
   samples as consecutive in time, which is the whole point. A stream that
   silently closes gaps cannot be asked "was there a gap here", because the
   question has already been answered wrongly.

3. **An implausible interval is rejected, not scaled.** A span outside the
   configured bounds is refused and the time is added to a visible gap total.
   Scaling it would invent data; dropping it silently would make the gap
   invisible. A clock step must not be able to manufacture samples that were
   never acquired.

4. **The producer never waits for the consumer.** Blocks cross a depth-one slot
   that overwrites, and counts what it overwrote. A slow consumer loses
   intermediate blocks and says so; it cannot stall the converter.

**And one rule about what must not cross.** Anything with memory - a filter, an
integrator, a running statistic - is computed where the samples are produced,
in order, and only its result crosses the slot. A filter fed from an
overwriting slot silently changes its own time constant whenever a block is
dropped, which is a wrong answer that looks like a right one.

**No allocation, no clock, no input or output.** Same rule as everything else in
this directory, so this compiles for the Cortex-M7, the Cortex-M4 and the
application processor's Linux side alike. Time arrives as an argument.

## Block sizing

**Sized to fit one frame**, which is a measured constraint rather than a round
number. The transport caps a payload at LINKF_MAX_PAYLOAD (1016 bytes). A
sample costs 4 bytes and a set costs 1 byte of provenance on top of its
samples, and the block header is 16:

```
16 + 192 x 4 + 48 x 1 = 832 bytes, inside 1016 with room to spare.
```

**The bound is on samples, not on channels times sets.** Until 2026-12-08 it was 4
channels by 48 sets, which is the same 192 samples. The converter that arrived
that day is eight analog inputs, and 8 x 48 is 1552 bytes, which no frame
carries. Raising the channel limit alone would have let a block be built that
cannot be encoded; bounding the product keeps every block that can be built
inside one frame, whatever its shape. Eight channels get 24 sets, four still
get 48.

48 sets is also far above the floor the link measurement set: at four channels
and 4 kSPS, one exchange per sample set would need 4000 exchanges per second
and the link sustains about 2380. Batching is not an optimization here, it is
the only thing that works.
