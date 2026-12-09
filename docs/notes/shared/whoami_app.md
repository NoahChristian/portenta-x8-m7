# Notes on `shared/whoami_app.h`, `shared/whoami_app.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Glue, ready values and the token

**What this is not.** It is not an implementation of the report format. That is
`shared/whoami_core.{c,h}`, which is vendored byte-identical from its
specification and must never be edited here - `tools/whoami_vendor_check.py`
enforces that, and the commit gate runs it. This file is only the glue: it
assembles the facts **this** project knows and hands them to the core.

**Ready values, assembled once.** `struct whoami_info` is filled at init and not
recomputed per request, and that is a correctness rule rather than an
optimization. The format was hand-written three times on three boards before
the shared core existed, and all three independently put input or output on
the request path - one of them a 31 kilobyte flash checksum, on an endpoint
anybody could call. The core's own header says so. Anything expensive belongs
in init.

Formatting the uptime per request is fine: it is integer arithmetic on a
counter the platform already keeps, not a read of anything.

**Platform-free, like everything else in this directory.** The platform passes in
a function that returns milliseconds since boot. This file does not call a
clock, so it compiles for the Cortex-M7, the Cortex-M4 and the application
processor's Linux side alike.

**The token is registered, not invented.** The registry's job is uniqueness, and
nothing at runtime can do it: no device can see the others, so a collision
only becomes visible in a file where every token is written down. Two images
answering to one token means a host matching on it takes whichever replied
first and attributes that board's identity to the other.

So a build for a target with no token refuses to compile. Inventing one here
would skip the only step that checks for a clash.

## Restart reason placement

**Why the restart reason is in the identity report and not a statistics verb**,
which is where a counter would normally go.

The fault it exists to explain is this side being unable to send. The
application processor owns the clock here, so this side gets a word out only
by raising a request line and then being clocked; if it ends up with a reply
waiting and no way to announce it, it is mute. From the other side the link
reads as healthy - the exchanges that side starts still complete and still
pass their check - and every question times out. Nothing this side knows can
be read, because every counter that would explain it is published by a verb
and answering a verb needs the channel that is broken.

So the explanation has to arrive out of the far side of a restart, and it has
to arrive in the **first** thing the other side asks for, before anybody has
reason to go looking. That is the identity report.

## The live clock field

**The rate the part is running right now** (`cpu_hz_now`), **and why it is a second
field.**

**Null** on every target that cannot re-clock itself, and then nothing changes:
`core clock` carries `cpu_hz` and no `boot clock` line is emitted, which is
byte-for-byte what this layer produced before this hook existed. A target with
one rate has one rate to report.

**Supplied where the rate moves at run time**, and then `core clock` carries this
and `boot clock` carries `cpu_hz`. **The announcement had to be the thing that
changed, because the announcement is what labels a capture.** Measured
2026-12-06: the coprocessor served a runtime change to 240 MHz and went on
announcing 480, because the text was formatted once at init behind a comment
asserting the rate could not move. Every microsecond in that report was
converted at 240 and every reader of it would have divided by 480.

**Both, rather than one corrected field**, because neither derives from the other
and a reader needs both: the live rate is what produced the microseconds, and
the booted rate is the ceiling a change is refused above. This is the same
shape as the specification's own `built` against `core` and `reset` against
`previous` - two fields because they answer two questions.

## The unterminated buffer

**The sink's buffer is always terminated, and one byte is reserved for it.** The
first version of this returned a length and left the buffer unterminated,
which is defensible on paper and wrong in practice: anything handed a char
buffer gets printed with %s eventually. It was found by doing exactly that - a
short refusal printed the previous, longer report's leftover bytes, and looked
like the device leaking a body it had refused to send. The selftest did not
catch it because the selftest cleared the buffer first, which real callers do
not.

## What the built field means

The `built` field is when **this** translation unit was compiled. Deliberately not
a timestamp of the core or the toolchain: reporting the second as the first is
how a November image claims September.

**And not the image's build time either**, which is the reading it invites. An
incremental build that recompiles only the files that changed leaves this file
alone, so the field keeps the stamp of the last build that happened to touch
it: observed 2026-11-29, where a freshly flashed image reported a time an hour
and ten minutes earlier and briefly looked like the previous image still
running.

What identifies an image is its content hash, which the flashing tool records
before the write and verifies by reading flash back afterwards. Nothing in
this report can substitute for that, and this field should not be read as
trying to.

## Core clock in the report

**The core clock**, in the identity report rather than only in the statistics
verb. Every microsecond this image reports was converted with this rate, so
two captures taken at different core clocks are measurements of different
machines; a reader holding one capture had no way to tell which, and the
number was reachable only by asking a second verb that a reader of a saved
report cannot ask.

`core clock` **is always the rate in force**, which is what a reader of a saved
capture needs, and `boot clock` appears beside it only on a platform that can
re-clock itself. On one that cannot, the hook is **null** and this emits exactly
the one line it always did - a part with one rate has one rate to report, and
a second line saying the same number twice would be noise in every report it
appeared in.

**Both labels are ten characters**, which is the limit, and the value column is
fixed at 12 regardless. The grammar is columns, not whitespace - which is what
permits a label with a space in it - so `core clock` is one label and does not
collide with the specification's own `core`. A reader that splits on
whitespace instead would read this as `core`; that reader is the
non-conformant party, settled by schema 1.0001 over a two-word label a
shipping board emitted.
