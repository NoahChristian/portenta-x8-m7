# Notes on `m7/src/adcdual.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## The arrangement

**The arrangement.** The two converters share a clock and a trigger, and in dual
regular simultaneous mode one software start on ADC1 starts a conversion on
both at once, continuously. With the common data format set for 32 down to 10
bits, every completed pair appears as one 32-bit word in the common data
register: ADC1's result in the low half, ADC2's in the high half. One DMA
channel copies that word into a circular ring, so the processor touches no
sample until it sends it.

```
  ADC1  input 2, pin PF11, the board's A0
  ADC2  input 3, pin PA6,  the board's A1
```

**The producer is counted, not estimated.** The DMA engine raises an interrupt at
each half of the ring and at its end, and each one advances a count of
half-rings; the engine's own remaining-length register gives the position
inside the current half. Together they give the absolute number of pairs the
converters have produced since the start, which is what sizes every loss
below.

**The consumer is the exchange builder.** Each exchange takes the oldest pairs not
yet sent, in chunks that each fill one subframe, and every chunk carries the
index of its first pair. A host reader that sees an index jump knows how many
pairs were never sent, and the count of those here must agree with it.

**When the converters outrun the link**, which at the short sampling times they do
by several times, the ring fills. Rather than send pairs the DMA engine is
about to overwrite, the builder skips forward to keep a margin of a quarter of
the ring between what it reads and what the engine writes, and counts every
pair it skipped as dropped. A chunk the engine still overtook during the copy
is marked torn in its header and counted.

**Why the two converters are taken away from zephyr's driver while this runs.**
The driver services ADC1 and ADC2 from one shared interrupt, and its handler
runs for **both** converters whenever either raises it, deciding from the
conversion flags rather than from the interrupt enables. A free-running ADC1
sets those flags continuously, so the first conversion on ADC2 would make the
handler store ADC1 readings through the buffer pointer of whatever read last
finished - memory this module does not own. So the stream masks that
interrupt, and every conversion of the eight analog inputs on ADC1 or ADC2 is
refused until it stops: an industrial input/output read of A0 to A4 gets no
reply, and an acquisition set is represented as filled. ADC3, with its own
interrupt, is not touched.

## The placeholder DMA length

**A placeholder length, corrected below.** Zephyr's driver compares `block_size`,
which is in bytes, against 0xFFFF, the hardware's limit in **items** - so it
refuses this 128 KiB ring with -**Einval** although the stream's counter holds its
32768 pairs. Measured 2026-12-08: the first start came back -22 and ran
nothing. The **dmamux** layer reports every failure underneath it as -**Einval**, so
the code alone does not name the check; reading the configure path against
this configuration left only this one. Configured here with a length that
passes the check, then the real item count is written to the stream directly
while it is still disabled; everything the driver does afterwards reads that
register back from the hardware.

One pair under half the ring, so 65532 bytes: half exactly is 65536 and fails
the same check, which is how the second start was refused.
