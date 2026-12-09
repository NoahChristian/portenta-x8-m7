# Notes on `shared/linkframe.h` and `shared/linkframe.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Why the format looks like this

**Why this exists.** The channel to the application processor is a character
device: bytes in, bytes out, no record boundaries. Everything above it needs
messages. So the messages carry their own boundaries.

**Platform-free, and that is a rule rather than a description.** Standard C only.
No real-time operating system, no vendor library, no allocation, no input or
output of its own, and no clock. It cannot read a timer, which is why the
inter-frame timeout is something the **caller** reports by calling
`linkf_rx_idle()` - see the note on that function.

**One implementation, three places, and that is the point.** This same file
compiles unchanged for all of:

```
the Cortex-M7   acquisition and signal processing
the Cortex-M4   hard real time
the application processor's Linux side, as an ordinary object file
```

A wire format implemented once cannot disagree with itself. Implemented three
times it eventually does, in a way that appears as a corrupt frame from
whichever end is not being debugged. So the Linux side links this object
rather than reimplementing the format - and the reason the rule above is
absolute is that the moment this file needs a vendor header, the side that
cannot supply it has to fork.

There is a Python mirror in the host tooling, for test scripts and bench work
where linking C is a nuisance. It is deliberately **not** the reference: its test
suite cross-checks it against vectors produced by **this** code, so a divergence
is a test failure rather than a field mystery.

**The wire format**

```
short form      A5 5A | type | len        | payload | crc16
extended form   A5 5A | type | FF | lo hi | payload | crc16
```

`len` is the payload length in bytes, and counts **only** the payload - not the
header and not the check field. A short length of 0xFF is not a length; it
escapes to a 16-bit little-endian length in the two bytes that follow.

The check field is CRC-16/CCITT-FALSE, little-endian on the wire. It covers
the type byte, the length field exactly as transmitted (one byte or three),
and the payload. It does **not** cover the two synchronization bytes, which are
fixed and therefore carry no information to protect.

**Four properties, and they only work together**

1. The length is explicit, so a receiver can **skip** a frame type it does not
   know instead of being derailed by it. This is what lets a new message type
   be added without a flag day.
2. Resynchronization advances exactly **one** byte. Never flush the buffer: a
   real frame can begin inside the bytes you just rejected, and throwing them
   away turns one corrupt frame into two lost ones.
3. An inter-frame idle period bounds a partial frame, so a truncated
   transmission cannot wedge the parser until the next reboot.
4. Unknown types are **counted.** "We are ignoring something" has to be visible,
   or a version mismatch looks like silence.

**On lengths.** The transport caps a single exchange at 1024 bytes, so the largest
frame is 1024 and the largest payload is that minus the extended form's eight
bytes of overhead. Both caps are checked on encode **and** on decode; a length
that cannot fit is a protocol error, not something to clamp into range.

## The check-field policy

**What each end does about the check field**, chosen per processor.

The field is **always** present on the wire and **always** computed when sending,
whatever this says. Only the receiving end's policy is settable, and that is
deliberate: the cost worth saving is on receive, and a sender that skipped the
field would make every strict receiver reject everything while saving almost
nothing. With the sender fixed, all nine combinations of the two ends'
policies interoperate, and there is no pairing to get wrong.

**Mandatory is zero** so a zeroed structure is the strict behavior. A field
someone forgets to initialize then checks rather than trusts.

**What this costs at** `IGNORED`, **and it is not only integrity.** The check field is
also what rejects a false preamble: `A5 5A` followed by a legal length can
occur inside payload data, and under **mandatory** the mismatching check is what
makes the framer shift one byte instead of consuming a frame that was never
sent. With no check, the framer trusts any preamble with a legal length,
delivers a frame assembled from the middle of real data, and consumes those
bytes - so the stream loses synchronization rather than merely losing its
integrity guarantee.

That makes **ignored** reasonable on a transport that delivers whole frames and
unsafe on a byte stream. On this board the byte pipe carries one subframe per
write and hands it over as a unit, so a reader starts aligned; on a serial
port it would not.

## What the frames counter counts

Frames **delivered** to the callback.

The comment here read "complete frames with a good check field" until the
policy above existed, and under **mandatory** - the default, and the only policy
anything used before 2026-12-01 - the two readings are the same number. They
part company at **optional**, where a frame with a disagreeing field is delivered
and counted here as well as in `crc_accepted_bad`. Said rather than left to be
noticed, because a counter that quietly changes meaning is how a capture stops
being comparable with the ones before it.

## Why compactions are counted

Times the held bytes were squeezed down to make room at the back. Before
2026-12-01 the remainder was moved on every consume - once per frame delivered
and once per resynchronization shift - and a read offset replaced that with
this, which happens once per bufferful. Counted so the difference is visible
in a capture rather than only in the commit that made it.

## What parse_calls settles

How many times the parser was actually entered.

Expected is about two per frame: one attempt that defers because the frame is
incomplete, and one that completes it. Anything far above that means the
deferral is not holding and the loop is re-examining bytes it has already
seen.

It exists to settle one fork: at a (length, clock) cell where the frame layer
costs five times what it costs a clock step away, for the same bytes and the
same frames, either the loop is executing more iterations or the same
iterations are taking longer. Those need different fixes and nothing measured
so far tells them apart.

## Why the parser records need

How many held bytes the parser is waiting for before another attempt could do
anything. Held bytes, not an index, so it is unaffected by the squeeze that
moves them down.

It exists because the feed loop used to attempt a parse after every byte: 990
bytes to deliver 33 frames was 990 attempts, 957 of which re-read a preamble
and a length to reach the same "not yet". Zero is as safe as two - the parser
resets this on every entry - so a structure zeroed by a caller that predates
the field behaves correctly rather than skipping its first parse.

## Why the checksum is a table

**The definition, bit by bit, kept and not used on the hot path.**

This is what the checksum **is:** polynomial 0x1021, taken a bit at a time. The
table is an optimization of exactly this function and nothing else, and
`linkf_selftest` rebuilds the table from here and compares every entry - so
the table cannot drift from the polynomial without a selftest failure. That is
why this stays rather than being replaced.

**Measured** 2026-12-01, which is why the table exists. Taken a bit at a time this
runs eight iterations and a branch per byte, and on the coprocessor the
received-frame path was costing 934 microseconds against a 934-microsecond
exchange - so it was dropping four received superframes in five. The
application processor's driver had already made the same move for the exchange
check field, and the two sides had opposite implementations of the same
arithmetic.

## Hot path in tightly-coupled memory

**Placing the hot path in the tightly-coupled memories**

Measured 2026-12-01: moving the framer's **data** to the data tightly-coupled
memory changed nothing at any ordinary clock, which was taken as evidence that
the cost is execution rather than waiting. That test left two of the three
paths in flash, reached through the caches:

```
the bytes being framed   data memory, zero wait state, no cache at all
this table               read-only data in FLASH, through the data cache
the code below           flash, through the instruction cache
```

A cache serves a small working set well and these are small - sixteen lines
for the table, a few hundred bytes of loop - so the expectation is that both
are resident after the first pass and neither costs anything. That is an
expectation about a hit rate nothing here measures, though, and a miss costs a
flash access. Putting both in memory that cannot miss removes the question
rather than reasoning about it.

**Kept portable**, because this file is also compiled by the host compiler for the
frame tests, where these sections do not exist. An attribute naming a section
the host linker has never heard of does not warn, it fails the link - and the
host tests are what prove the framer.

## A read offset, not a ring buffer

**A read offset rather than a move.** Why this is not a ring buffer.

This used to `memmove` the remainder down on every consume - once per
resynchronization shift and once per frame delivered. With a payload holding
33 frames that is 33 moves averaging half the buffer, measured as roughly a
sixth of the whole receive path.

A ring buffer is the usual answer and was **not** taken, for one reason: a frame
that wraps is not contiguous, and `parse_front` hands the callback a plain
pointer into the payload. Every caller relies on that, so wrapping would mean
either copying each payload out or changing the callback to take two segments.
One reintroduces the copy; the other breaks every user.

A read offset removes the same moves and keeps frames contiguous. `head` is
where the unparsed bytes begin and `len` is where they end, so consuming is
arithmetic. The buffer is squeezed down only when it fills, which is once per
bufferful rather than once per frame, and `compactions` counts those so the
saving is visible rather than asserted.

## Deferring until the frame is complete

**The one that matters.** This is the return taken for every byte of a frame's
body, and before `need` existed the feed loop asked again after each of them:
990 calls to deliver 33 frames, measured 2026-12-01, and about 40 cycles of
preamble and length re-reading each time. The length is known here, so the
next attempt can be deferred until the frame could actually be complete.

## Copying in blocks

**Copied in blocks, not a byte at a time**, and `need` is what makes that safe
rather than a guess.

This was a byte loop because the parser had to be asked after each byte. It
no longer does: `need` holds how many held bytes the last refusal was waiting
for, and below that figure the parser is guaranteed to reach the same refusal.
So the bytes up to it can be moved in one go and the parser asked once, which
is the same decisions in the same order with the questions it cannot answer
left unasked.

**Why it is worth doing**, measured on 2026-12-02: the one buffer that cannot
leave the bus-side memory is the exchange buffer, because the engine addresses
it, and this loop read it one byte at a time while that engine was streaming
the next exchange into the same memory. The frame layer's cost per byte varied
three to eight fold with the combination of exchange length and link clock,
while the parser was entered exactly 4.00 times per frame in every cell - the
same instructions taking different times, which is contention and not control
flow. A block copy makes a thirty-byte frame about seven wide accesses instead
of thirty narrow ones.

`memcpy` rather than a word loop by hand: the source is the exchange buffer
offset by a four-byte header and the destination is wherever the previous
frame left off, so the two are not reliably aligned to each other. An
open-coded word loop would have to split every unaligned block into a head, a
body and a tail, and getting that wrong reads or writes one byte outside the
block - which the tests here would not catch, because both buffers have room
after them.

## Forgetting need after a squeeze

**And forget what we were waiting for.** The front just moved, so the length
`need` was read from is no longer at the front and the figure describes a
header that is no longer there.

**This cannot currently change the outcome**, and the honest version of this
comment says so. `linkf_rx_init` refuses a buffer below `LINKF_MAX_FRAME`, and
a declared length above `LINKF_MAX_PAYLOAD` is rejected before `need` is ever
set from it - so `need` is always at most the capacity, and this path runs
only when the buffer is full, where the guard below would admit the attempt
anyway. An earlier version of this comment claimed the line prevented a wedged
stream; the test written to show that could not even be built, because the
small buffer it needed is one the library will not accept.

It is kept because it makes the invariant local. The reasoning above holds
only by reading two checks in other functions, and a later change to either
would reach this line as a silent deferral rather than as a refused init.
