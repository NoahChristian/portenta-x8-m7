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

### Pinned specifics — implemented, and proved against both implementations

| | |
|---|---|
| Synchronization | `A5 5A` |
| Check field | CRC-16/CCITT-FALSE: polynomial `0x1021`, initial `0xFFFF`, no reflection, no final exclusive-or |
| Check value | `0x29B1` over `123456789` — asserted by both selftests |
| Check coverage | the type byte, the length field **exactly as transmitted** (one byte or three), and the payload. **Not** the synchronization bytes, which are fixed and carry nothing to protect |
| Byte order | little-endian, for both the extended length and the check field |
| Largest frame | 1024 bytes — **this frame layer's own cap, no longer the transport's.** The transport's exchange length is negotiated at runtime between 256 and 65532, so an inner frame is capped here rather than by what one exchange can carry |
| Largest payload | 1016 bytes = 1024 − 8 bytes of extended-form overhead |
| Short form | payload 0 to 254 bytes; `0xFF` is the escape, so 254 is the most |

**One length has exactly one encoding.** An extended length that would fit the
short form is rejected as malformed, not accepted as equivalent. Two encodings
for one length means the check field protects a field that two senders
disagree about.

**A length that cannot be legal is refused, never clamped.** A clamped frame
goes out with a length field matching its shortened payload and a correct
check field, so the receiver accepts a well-formed frame carrying truncated
data while the sender's own call returned success. Neither end has anything
to notice.

Guards: both caps are checked on encode *and* on decode. The short-form guard
is a real check, not a comment — a previous implementation of this idea on
this bench had one that was unreachable code.

### Where it lives, and why there is only one of it

`shared/linkframe.{h,c}` is platform-free standard C: no real-time operating
system, no vendor header, no allocation, no input or output, and **no clock**.
That last one is why the idle timeout is reported by the caller through
`linkf_rx_idle()` rather than read from a timer.

The payoff is that the same file compiles unchanged for **all three** places
the wire format exists — the Cortex-M7, the Cortex-M4, and the application
processor's Linux side as an ordinary object file. A format implemented once
cannot disagree with itself.

`tools/linkframe.py` mirrors it for host tooling, where linking C is friction.
It is explicitly **not** the reference: `tools/test_linkframe.py` checks it
byte for byte against vectors the C implementation emitted, so a divergence is
a test failure on a developer's machine rather than a corrupt frame reported
from whichever end of the link is not being debugged.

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
