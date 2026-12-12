# The application protocol

**Status: part of this has run on hardware and part has not, and each section
says which.** Implemented and measured: the frame layer, the verb table,
identity negotiation, the fallback state, and the transport's own `0x0B`
channel. Not implemented: every entry under "Frame types" except the verb
request and reply pair. Running against a synthetic source and never driven
over the link: the acquisition seam. When a piece of it runs, its measurement
goes in `MEASURED.md` and this page keeps only the design.

## Where it rides, and why there

The application protocol travels inside the generic byte pipe the vendor's
Linux kernel modules already provide at `/dev/x8h7_ui`, which is peripheral
identifier `0x0A` on the inter-chip link.

That choice is the reason this project needs **no kernel module, no
device-tree change and no operating-system image rebuild**. The alternative —
a dedicated peripheral identifier with its own character device — is cleaner
and is described under "The 0x0B migration" below. It is deferred, not
rejected.

### What a peripheral identifier is, and which ones this firmware answers

Every exchange carries one superframe: a four-byte header, then a series of
subframes shaped `{peripheral, opcode, size, data}`. That first byte is a
logical device address. It is what routes a subframe to a kernel driver on the
application processor and to a handler on the coprocessor, and it is the only
thing that distinguishes one logical channel from another — there is no port
number, no socket and no session.

The assignments come from the vendor's Linux driver family, and are listed in
`shared/x8h7.h`:

| identifier | name | what it addresses |
|---|---|---|
| `0x01` | ADC | analog-to-digital converter |
| `0x02` | PWM | pulse-width modulation outputs |
| `0x03`, `0x04` | FDCAN1, FDCAN2 | the two controller-area-network controllers |
| `0x05` | UART | the serial port |
| `0x06` | RTC | the real-time clock |
| `0x07` | GPIO | the general-purpose input/output expander |
| `0x09` | H7 | **the coprocessor describing itself** — firmware version and the part's unique identifier |
| `0x0A` | `X8H7_PERIPH_UI` | **a generic byte pipe**, carrying bytes with no message boundaries of its own. The vendor's own source does not expand the short name, so it is given here as the identifier rather than as words it may not stand for |
| `0x0B` | PROTOCOL | ours — the transport describing itself; see its own section below |

**This firmware answers `0x09`, `0x0A` and `0x0B`, and nothing else.** A read
of a bridged analog input, clock or input/output channel therefore returns an
error, and that error is the expected result rather than a regression.

### `0x09` and `0x0A` both return a version string, and they are not the same test

This is the distinction to keep, because the two look identical in a log line
and exercise almost nothing in common.

| | `0x09`, the identity peripheral | `0x0A`, the byte pipe |
|---|---|---|
| where it appears on the application processor | `/sys/kernel/x8h7_firmware/version` | the character device `/dev/x8h7_ui` |
| what carries the request | one subframe, read by the vendor's own driver | a byte stream, reassembled by the frame layer in this document |
| what answers it | a single pending-reply slot in the coprocessor | the verb table, through `linkf_rx_feed` and the frame layer |
| how large the answer is | a short string | the full identity report, 267 bytes, split across exchanges when it does not fit |
| how long the caller waits | the driver's own reply timeout, about a tenth of a second, and a late reply is matched against a request that no longer exists and discarded | whatever the client chooses; the pipe imposes no timeout |
| why it exists | **measured 2026-12-03:** exactly one installed file reads it, `/usr/arduino/extra/program-h7.sh`, and no service unit names it at all, so answering it is a compatibility courtesy rather than a requirement. This project's loader works over the debug port and never reads it. See `docs/PLAN.md` step 8 | it is this project's whole protocol surface |

**The consequence, and it was paid for.** The verb named `whoami` rides `0x0A`;
the vendor's firmware-version read rides `0x09`. Both come back carrying a
version, so a bench note recording "the coprocessor answered" does not say
which machinery was proved, and two runs recorded the same way may have tested
different halves of the transport. On 2026-12-02 both were used
interchangeably as the liveness check across a core-clock and bus-clock sweep:
the survival counts were taken on `0x09` while a reply-latency figure was
taken on `0x0A`, so those two sets of numbers do not describe the same path
and cannot be read against each other.

So: name the identifier in anything that records a result, and when a reply
fails to arrive, establish which of the two was asked before concluding
anything about the link. A failure on `0x09` alone would point at the pending
reply slot; a failure on `0x0A` alone would point at the frame layer or the
verb table; a failure on both points upstream of the peripheral dispatch
entirely, which is where the superframe is accepted or rejected.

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
| Largest frame | 1024 bytes — **this frame layer's own cap, no longer the transport's.** The transport's exchange length is negotiated at runtime between 256 and 65536, so an inner frame is capped here rather than by what one exchange can carry |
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
**Two of these are implemented and the rest are not:** `0x83` is
`LINKV_T_REQUEST` and `0x04` is `LINKV_T_REPLY` in `shared/linkverb.h`, and
the verb pair has run on hardware since 2026-11-29. Nothing else below has.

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

### Who may send a verb

**Anyone who can open `/dev/x8h7_ui`, and that is root only**, with one
reader at a time: a second open for reading fails with `-EBUSY`, because two
readers of the one receive queue take each other's replies. Every verb on
both cores is `LINKV_OPEN`, including those that change state: `clk` sets the
core clock, `flowhold` holds the flow line, `wdhang` stops a thread so the
watchdog restarts the coprocessor. The coprocessor cannot tell one caller
from another. Every frame reaches it through the host driver, and it holds no
secret to check a credential against. Root on the host can also reflash or
reset it through the on-board OpenOCD, so a check on the coprocessor would
guard nothing root cannot already do.

So the access control is the device's permission: `crw-------`, root. **Do
not loosen it**, by a udev rule, a group or a `chmod`. Any user who can write
to the device can stop the coprocessor.

The verbs that exist only to make something misbehave are left out of the
default build: with `CONFIG_X8_BENCH_VERBS` off (`m7/Kconfig`), `crcpol`,
`flowhold`, `txfill` and `wdhang` answer "no such verb", and `clk` reports
the rate but refuses to change it with `LINKV_S_DENIED`. A bench image is
built with `-DCONFIG_X8_BENCH_VERBS=y`, because the length gate and the
clock sweeps drive them. Their numbers stay taken either way. Releases up to
v0.2.5 were built with them on, when that was the default.

`LINKV_AUTH` stays in `shared/linkverb.h` for a transport whose callers can be
told apart. A verb marked with it runs only when the table's `authorized()`
hook says yes, and with no hook it is refused. `shared/linkverb_selftest.c`
proves both. No verb on this board uses it.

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

## The fallback is one state, and it is also the boot state

**The rule.** The link has exactly one state both ends can reach without
talking to each other, and it is a triple:

| | | |
|---|---:|---|
| length | 256 bytes | `X8H7_FALLBACK_BYTES`, `X8H7_EXCHANGE_FALLBACK` |
| format | 32-bit words, 4-byte check field in the last word of the transfer | `X8H7_FALLBACK_DATAWIDTH`, `X8H7_FALLBACK_CHECK` |
| clock | 12.5 MHz | `X8H7_FALLBACK_HZ` |

Every path that can lose synchronization lands on exactly that triple, on
both processors: power-on, a coprocessor reset, a module reload, the
idle-limit revert, and a refused command. There is no second meeting point.

**One exception, at the same length: format S.** Since 2026-12-09 the
coprocessor boots in the stock driver's format - 8-bit words, no check field
- and hunts between that and the format above after
`X8H7X_IDLE_LIMIT` invalid exchanges, always at 256 bytes. This does not
reopen the failure below, which was two lengths: at one length every
exchange completes in either format, so each format is judged on live
traffic and the hunt converges. Lengths are still negotiated only in the
format above, and the host's boot state is unchanged. See
`docs/STOCK_STARTUP.md`.

**Why a length alone was not enough, and this was learned the expensive way.**
The length both ends retreated to was 256 while the length in force at boot
was 1024. Each of those agreed with its counterpart in the other tree, so the
cross-tree checker reported agreement while the link had two meeting points.
On 2026-12-03 a coprocessor reset brought the far end up at 1024 while this
end held the 256 it had reverted to, and the result clocked nothing, failed
no check, resynced never and answered no verb. It reads as a coprocessor that
did not come back. Nothing recovers from it, because reverting sends each end
to where it already is.

The other two thirds fail the same way and were also measured:

- **Format.** Two ends at the same length and the same rate, one clocking
  8-bit words and the other 32-bit, read different frames out of the same
  wire. The same applies to the check field, which occupies the last word of
  the transfer and so sits past the payload region: a width disagreement moves
  where that region ends, so every check fails on correct data.
- **Clock.** The controller owns the clock, because the coprocessor is the
  peripheral and does not choose it. A revert that restored the length and
  left the rate alone could leave the link at a rate the coprocessor cannot
  service at its core clock — and that is a wedge rather than a slow link. At
  25 MHz on the 32 MHz rung the framer resyncs continuously and no verb
  completes, which is how the fallback meant to recover the link became what
  kept it broken. So the rate comes back with the length.

**It is checked before every flash, and the check cannot be skipped.** The two
halves live in different trees under different licenses with no shared
header, so nothing compiles them together and nothing would notice them
drifting apart. `tools/linkpair.py` asserts all of it — the cross-tree pairs
and, separately, that each end's boot state *is* the fallback state — and
`tools/m7load.py flash` refuses while any of it disagrees. There is
deliberately no override: this class of failure looks like faulty hardware
from the bench, so whoever is holding a dead link is exactly the person who
would reach for one.

`python tools/linkpair.py --selftest` plants each disagreement in turn and
requires every one to be refused, including the boot-length regression above,
which the cross-tree pairs alone could not see. A clean report from a
text-based checker is evidence only about what it was given.

**What it does not prove.** It compares sources, so a clean result says the
two trees agree. It cannot say the module already loaded on the board was
built from the half it just read — `m7load.py gate` reads the running
versions over the link afterwards, and that is the other half of the claim.

## The transport's own channel — `0x0B`, keys and values

Everything above this line is the application protocol, inside the byte pipe.
This section is not: it is the **transport** describing itself, on a
peripheral identifier of its own, below the frame layer and visible to the
Linux driver without a frame parser.

### The problem it solves

Neither end announced a restart and neither end looked for one. Every reflash
of the coprocessor and every reload of the driver left the other end
reasoning about an image that no longer exists, and the concrete cost is one
sentence: **one end holds an exchange length it negotiated with a far end
that has since been replaced**, which produces a link that clocks and carries
nothing.

### The package

Lines of `key value`, in ASCII, newline terminated. Keys are `[a-z][a-z0-9_]*`
up to 23 bytes; a value runs to the end of its line, up to 47 bytes, and may
contain spaces but not a newline. One package is at most 256 bytes and travels
as one subframe.

    epoch 7
    epoch_valid 1
    rate_bps 1100000
    rate_gen 12
    crc_policy mandatory
    exchange_max 65536
    exchange_now 16384

**The two length keys are in bytes at both ends, and saying so cost a flash.**
The coprocessor counts its lengths in words and was sending `exchange_max`
raw, so one link with one ceiling announced `peer_exchange_max 65536` from the
driver beside `pkg exchange_max 16384` from the coprocessor - a quarter of
what it can carry, which a consumer sizing its requests from the announcement
would have believed. Fixed 2026-12-05 by putting the unit in the constant's
name, `X8H7X_EXCHANGE_MAX_WORDS`, so the compiler walks every use.

Three rules make this extensible without a flag day, and each is tested in
`shared/linkstatus_selftest.c` by a case that exists to show the refusal:

- **A reader skips a key it does not know**, and counts it. The Linux driver
  reads exactly two keys and publishes the rest verbatim, so a key added to
  the coprocessor needs no driver release to be useful.
- **An absent key means this end does not report that**, which is different
  from a zero. A rate of zero is a far end that can service nothing; an
  absent rate is one that has not measured yet, which is the honest state on
  the first exchange after boot.

  **This rule earned its keep on 2026-12-02, the first day the channel ran.**
  The coprocessor's announcement is built before the bus starts so that it can
  ride the first exchange, and at that moment the exchange length is not in
  force - so `exchange_now` went out as `0`, the driver compared it against
  its own 1024, and it logged that the link was carrying nothing while the
  link was carrying 1026-byte transfers with no check errors. The cure was to
  leave the key out until there is a length, and no driver change was needed
  because a reader only compares a key that is present. Measured in
  `MEASURED.md`.
- **A line that is not a key and a value is counted, not ignored.** Including
  a package that stops mid-line, which is counted rather than parsed: a value
  cut short would otherwise read as a smaller number.

The alternative considered was a versioned binary layout with a table of
sentinel values meaning things, kept in step across two repositories under
two licenses. The cost of the text is about a hundred bytes once per restart,
which is affordable precisely because the package is in no loop. Anything
needed per exchange does not belong here.

### `epoch` is identity; `rate_bps` is capability

They are separate fields because they answer different questions, and a
reader given one field carrying both cannot tell *throw everything away* from
*the rate moved* — on a core that throttles, the second happens often.

`epoch` changes when that end restarts and at no other time.

- The **coprocessor** reports a boot counter kept in two of the 32 backup
  registers in its real-time clock block, which a system reset, a watchdog
  and the reset the application processor asserts to reflash it all leave
  alone. `epoch_valid 0` says the store was not found intact and the count
  restarted from one, which is what explains an epoch that went backwards.
  It does not survive the board losing power, and that is reported rather
  than hidden — a power cycle takes the other end's cached state too. The
  reasoning for that store over main memory, flash and the backup static
  memory is in `m7/src/bootepoch.h`.
- The **driver** reports a random value drawn once per module load. Nothing
  in a driver survives a reload, and a driver has no business writing a file
  to find out, so its epoch says only *different* rather than *how many*.
  The format is what makes the asymmetry legal: both answer whether this is
  the same run as last time.

`rate_bps` is **measured, not derived**. The core clock was the first
candidate and is the wrong thing to report: it makes the reader compute a
rate from ingredients it has no business knowing — cycles a byte, what the
check policy costs, cache state, the exchange length. One measured number
accounts for all of them without modeling any of them. The coprocessor
divides the payload bytes it has ingested by the frame layer's own cost for
them, with the nested verb work taken back out, because what a verb costs
depends on what was asked for rather than on how many bytes carried the
request. `rate_gen` increments whenever the figure is republished, so a
reader can hold a rate across packages that do not carry one.

### Announcement, not discovery

The coprocessor emits one package on its **first exchange after boot**. The
reader sees an epoch it does not hold and invalidates. That costs one
subframe per restart and no polling.

Both ends announce, and an end that learns the other restarted announces
again unasked — the end that restarted has no way of knowing it should ask.
A missed announcement is recovered by asking: opcode `0x21` requests one, and
the answer is the same package rather than a second code path that only runs
when the first failed.

**And after that, a package goes out whenever its bytes change.** The
coprocessor rebuilds the package once a second and sends it when what it would
say differs from what it last prepared — one rule rather than a trigger per
field, so a field added later is announced without anything being taught about
it. The first version instead marked a package due only when the measured rate
moved, which left a correction sitting prepared and unsent: measured on the
board on 2026-12-02, where the announcement's wrong `exchange_now` stood on the
driver's side for the rest of the run because the rate had never been measured
and so nothing ever marked a package due.

| | |
|---|---|
| peripheral | `0x0B` |
| `0x20` | a package, unsolicited or in answer |
| `0x21` | ask for one |

**Not another opcode on `0x09`.** That peripheral is the vendor's firmware
identity, read by the vendor's own flashing script through
`/sys/kernel/x8h7_firmware/version`, and its reply format has to stay exactly
what that script expects. A second meaning on the same number is one every
reader has to be told about separately. `0x08` was free as well and was not
taken, because it is a gap inside the vendor's own sequence and the next
peripheral they add is likelier to land in a gap than past the end.

**Not in the superframe header.** That is four bytes — a size and a check
field — with no spare room, and widening it is a flag day on both sides for
something a subframe carries.

### The frame stamp

| | |
|---|---|
| peripheral | `0x0B` |
| opcode | `0x22` |
| direction | coprocessor to host only |
| size | 2 |
| byte 0 | the low byte of the coprocessor's boot epoch |
| byte 1 | the frame number, advancing by one per superframe built, wrapping at 256 |

**What it is for.** When the coprocessor counts an exchange short, it arms
the same outgoing slot again, on the reading that its frame did not all
leave. That reading can be wrong. With the coprocessor's core halted, a frame
the host had already taken whole was counted 62 of 63 words and sent a second
time, and the host delivered its bytes twice. Traced in `docs/MEASURED.md`,
"The repeated frame, traced". A re-sent slot is not rebuilt, so it carries the
same stamp. The host drops a frame whose stamp equals the last one it
accepted, and counts it in `rx_repeats`.

**The rules.**

- The stamp is the **first** subframe, or absent. The host looks for it at
  the start of the payload only. `x8h7_add_seq` refuses to add it anywhere
  else.
- A superframe that would carry the stamp and nothing else goes out **empty**,
  header only, and does not use up a number. Repeating an empty frame
  delivers nothing, so it needs no stamp.
- A frame without a stamp is never a repeat. That covers firmware from before
  the stamp, so a newer host works with an older coprocessor.
- The number advances only when a stamped frame is built, never when a slot
  is re-armed.
- The epoch byte changes at every coprocessor restart, so a new run's first
  frame cannot match the old run's last. The host compares numbers only
  within one epoch byte.
- A number that skips ahead adds the skip to `rx_seq_gaps`: frames from the
  coprocessor that never arrived. Exact up to 255 in a row, because it wraps.

**An older host ignores it.** The `0x0B` receiver returns without acting on an
opcode it does not know, so a coprocessor that stamps works with a host
from before the stamp, which then still delivers repeats.

**Not covered: the other direction.** The host never re-sends, so host frames
cannot repeat. But the coprocessor discards the host frame of an exchange it
counts short, and a short count can be wrong. Whether that has lost host
data is unmeasured.

**Cost.** Six bytes per non-empty superframe: 2.4% of the 248-byte payload
region at the 256-byte fallback, and under 0.01% at 65536.

### The reply tag

| | |
|---|---|
| peripheral | `0x0B` |
| opcode | `0x23` |
| direction | both |
| size | 1 |
| byte 0 | the tag, 0 to 255 |

**What it is for.** The host matches a reply to its request by opcode alone.
A call that times out stops waiting, but its reply can still come, and if it
arrives after the next call with the same opcode has started waiting, it is
taken as that call's answer. Found by a code review on 2026-12-11; the
reasoning is in `docs/notes/kernel/x8h7_host.md`, "A late reply". The tag
names the request, so a late reply carries an older tag and is refused.

**The rules.**

- A tag names **the subframe directly after it**, in the same superframe,
  and nothing else. A tag of the wrong size names nothing.
- The host tags a request only when the coprocessor's package carries
  `reply_tag 1`. It reads that key in every package, so a coprocessor
  replaced by a build without tags stops being sent them at once.
- The coprocessor copies a request's tag onto the answer it queues while
  serving that request, and onto an answer that leaves later on that
  request's behalf (a PWM capture). An interrupt's unsolicited answer is
  never tagged.
- A tag and its subframe are added together or not at all, at both ends: a
  tag left alone at the end of a superframe would name whatever came first in
  the next. `x8h7_add_tagged` and the host's `x8h7_send_tagged` enforce it,
  and `shared/x8h7_selftest.c` tests the refusal.
- A tagged call takes only a reply carrying its tag. A refused reply is
  counted in `rx_stale_replies`.

**Compatibility.** The vendor's driver never sends a tag, so the coprocessor
never tags anything for it. An older coprocessor never announces
`reply_tag`, so a newer host never tags. An older host ignores the tag
subframes, because its `0x0B` receiver returns on an opcode it does not know.

**Cost.** Five bytes on each tagged request and on its reply.

**Limit.** Tags wrap at 256, so a reply exactly 256 calls late would carry a
matching tag and be accepted.

### Clock status

The clock's writes (`0x01` set date, `0x11` set alarm, `0x13` alarm
interrupt on or off, on peripheral `0x03`) had no answer, so a write the
coprocessor refused looked like success to Linux. Found by a code review on
2026-12-11.

A coprocessor that announces `rtc_ack 1` answers each **tagged** write with
one byte under the write's own opcode:

| Byte | Meaning | Linux error |
|---:|---|---|
| 0 | done | none |
| 1 | the clock's crystal has not started yet | `-EAGAIN` |
| 2 | a calendar register did not become ready in time | `-EIO` |
| 3 | the request was the wrong size: module and firmware disagree | `-EPROTO` |
| 4 | a field out of range | `-EINVAL` |

**Only a tagged write is answered.** Only this project's host tags, so the
vendor's driver, which expects no answer, never gets one. The host waits for
the answer only when the package says both `reply_tag 1` and `rtc_ack 1`;
against older firmware it sends the write and reports success, as before.

Value 4 should not arrive from Linux: the clock module declares the range
2000 to 2099, and Linux refuses a date outside it, or one that does not
validate, before the module runs.

**A read that cannot be answered gets the same byte.** A tagged `0x02` (get
date) or `0x12` (get alarm) is answered with 1 in place of the 7-byte date
while the crystal has not started, and with 2 if the calendar would not
synchronize. Before, such a read had no answer, so Linux waited out the
module's 1.5 s reply wait and reported a timeout while a write in the same
state failed at once with `-EAGAIN`. The host tells the two replies apart by
length. Older firmware never sends the 1-byte form, so the host needs no
announcement for it. Found by a code review on 2026-12-11.

### Requesting a rate is deliberately not implemented

The shape would be: one side asks for N bytes a second, the other replies
with what it **will** do, and the asker adapts. Never request-causes-action —
raising a clock costs power, heat and a voltage scale the asker cannot see,
and a reboot is never something a far end should do to itself because it was
asked.

The driver follows the same rule where it already could act. On learning that
the coprocessor's `exchange_now` disagrees with its own setting, it **warns
and changes nothing**: correcting the length from there would be one end
commanding a link it has just been told the other end does not understand.

And the coprocessor cannot change its core clock at run time today. Zephyr
exposes no system-clock rate change, and every microsecond figure and every
timeout in that image is compiled against the configured clock — change it
underneath and the instrument and the stall bounds are wrong by the ratio.
The levers it can actually offer are the check policy, the exchange length,
and a declared rate so the other end stops asking for more.

### What each end exposes

| where | what |
|---|---|
| coprocessor | the `proto` verb: this end's fields, the peer's held fields, and the prepared package echoed line by line under a `pkg` key |
| driver | `/sys/module/x8h7_drv/parameters/proto_*` — `proto_status` is the last package verbatim, `proto_restarts` is the count that matters, and writing anything to `proto_request` asks for a fresh one |

## The dedicated byte-pipe migration

If the shared `0x0A` channel becomes crowded, the application moves to its own
peripheral identifier. **`0x0C`**, since `0x0B` is now the transport's own
channel above; an earlier draft of this section reserved `0x0B` for this, and
a deferred migration should not hold the first free number against work that
has landed. The cost is a small Linux kernel module modeled on the
existing byte-pipe one, a line in its makefile, a device-tree node, and an
image rebuild.

The host client is written so that this is invisible to it: the device path is
configuration, not a constant compiled into the framing. Nothing above the
transport layer learns which identifier carried the bytes.
