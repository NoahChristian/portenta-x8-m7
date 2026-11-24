# The application protocol

**Status: designed, not yet implemented.** Nothing here has run. When a piece
of it runs, its measurement goes in `MEASURED.md` and this page keeps only the
design.

## Where it rides, and why there

The application protocol travels inside the generic byte pipe the vendor's
Linux kernel modules already provide at `/dev/x8h7_ui`, which is peripheral
identifier `0x0A` on the inter-chip link.

That choice is the reason this project needs **no kernel module, no
device-tree change and no operating-system image rebuild**. The alternative —
a dedicated peripheral identifier with its own character device — is cleaner
and is described under "The 0x0B migration" below. It is deferred, not
rejected.

## The frame

The byte pipe gives no message boundaries of its own, so frames self-delimit:

```
A5 5A | type | len | payload (len bytes) | CRC16
         len = 0xFF escapes to a 16-bit extended length:
         A5 5A | type | FF | lo | hi | payload | CRC16
```

`len` counts the bytes **between** the header and the cyclic redundancy check
(CRC), not including either.

Four properties, and they only work together:

| Property | What it buys |
|---|---|
| `len` counts the payload | an unknown frame type is **skippable**, so a new type can be added without a flag day |
| resync shifts **one byte** | a corrupt header costs one byte of stream, not a buffer |
| inter-frame idle timeout | a partial frame cannot wedge the parser forever |
| unknown types are **counted** | "we are ignoring something" is visible instead of silent |

The first of those is what lets the reduction boundary move after measurement:
sample-block frames can be added later and an older host simply skips them.

Guards: a short-form length is capped well below the extended-form maximum, and
both are capped below the link's own 1024-byte per-subframe ceiling. The
short-form guard is a real check, not a comment — a previous implementation of
this idea on this bench had one that was unreachable code.

## Frame types

Reserved now so that the numbers do not get reused as the design settles.
Nothing below is implemented.

| Type | Direction | Purpose |
|---|---|---|
| `0x01` | device to host | result frame — one per completed window, never repeated |
| `0x02` | device to host | greeting: protocol version, firmware version, reset reason |
| `0x03` | device to host | state of health, sent continuously |
| `0x04` | device to host | reply to a host probe |
| `0x05` | device to host | sample block — **reserved**, added only if measurement says the reduction boundary belongs on the host |
| `0x81` | host to device | heartbeat, carrying a cumulative acknowledgment |
| `0x82` | host to device | probe |
| `0x83` | host to device | verb request |

**Liveness is `0x03`, not `0x02`.** A greeting that stops once acknowledged
goes stale, and a stale greeting is believed. The state-of-health frame is
continuous for exactly that reason.

**"The far end is gone" is decided by age, never by sequence arithmetic.** An
8-bit sequence number wraps in under a minute at these rates; wall-clock age
does not wrap.

## Verb dispatch

A **table**, not a chain of comparisons, with the authorization requirement
declared beside the verb rather than at each call site. A verb registered
without its requirement stated is the one that gets forgotten individually.

`whoami` is the first verb and the only one guaranteed to exist at every
version.

## Identity and version negotiation

Identity uses the bench's existing specification rather than a new format. The
vendored core is standard C behind a single emit callback and is not modified
here; `tools/whoami_vendor_check.py` guards the copy against drift by hash.

The two-line preamble goes out **first and unconditionally, including on the
refusal path**. A reader that cannot parse the body can still learn which
version it is looking at and what else the device could have spoken.

On a major-version mismatch the device emits the preamble and stops. The host
then knows what it is talking to instead of hitting a parse failure or a
timeout.

**What the host does about a mismatch is where this board differs from most
host-plus-microcontroller designs.** Linux owns the flash of both
microcontroller unit (MCU) cores over serial wire debug, so a mismatch triggers
reflash-then-recheck rather than a refusal. The version cannot drift in the
field, because one update moves everything.

## Clamp before cast. Always.

Every value is clamped to its representable range **before** it is cast to the
wire type, and a value that is not a number becomes zero rather than whatever
the cast produces.

This is written as a rule because the reverse order has already shipped on this
bench: a small negative reading cast first became a very large positive one and
traveled downstream as a command.

## The acquisition seam

This is the template's extension point, and the thing a later project replaces.

A block carries:

- the samples,
- the time the block started,
- the **measured** interval it covers, not the nominal one,
- a per-sample validity flag.

Two rules about it:

**A missing conversion is represented, not skipped.** Every grid position gets
a sample and a provenance flag, so that consecutive samples are consecutive in
time. A consumer that has to ask "was there a gap here" cannot be written
against a stream that silently closed one.

**An implausible interval is rejected, not scaled.** Rejected time is
accumulated and reported, so a gap is visible rather than absorbed. A clock
step must not be able to inject data that was never acquired.

Behind the seam sits a synthetic generator until the converter board is built
up. The protocol and the host client do not know which one is running, which is
the property that keeps the converter off the critical path.

## Producer and consumer never block each other

A depth-one overwriting queue sits between acquisition and whatever consumes
it. The acquisition path never waits on a consumer; a slow consumer loses
intermediate values rather than stalling the converter.

The one thing that must **not** be computed downstream of such a queue is any
filter with memory. A filter fed from a latest-wins queue silently changes its
own time constant whenever a value is dropped. Anything with state is computed
where the data is produced, in order, and the result is what crosses the queue.

## The 0x0B migration

If the shared `0x0A` channel becomes crowded, the application moves to its own
peripheral identifier. The cost is a small Linux kernel module modeled on the
existing byte-pipe one, a line in its makefile, a device-tree node, and an
image rebuild.

The host client is written so that this is invisible to it: the device path is
configuration, not a constant compiled into the framing. Nothing above the
transport layer learns which identifier carried the bytes.
