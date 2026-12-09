# Measured here

Observed on this bench, with the command that produced it. Newest first.

**Captured output is pasted verbatim and never retyped into a table.** A table
is something a person composed; the value of captured output is that nobody
did. Where a number has to be summarized, the capture it came from stays
directly above or below the summary.

**Wrong conclusions stay in this file** as their own dated entries, next to
what they retract. A retraction deleted is a lesson deleted, and the reasoning
that produced a wrong answer is usually still live somewhere else.

Each entry is stamped with the firmware or image version it was taken against,
because a measurement without a version is a measurement of nothing in
particular.

---

## The frame layout

A standing reference rather than an observation, and it is at the top because
the same four bytes have been miscounted three times — in `shared/x8h7.h`, in
`kernel/fix_x8h7_header_check.py`, and in a design answer that was one commit
away from becoming a constant.

Read from `tdir/x8h7-c0b3550/`, the bridge driver source this image is built
from, revision `c0b3550691d234c043b5cd69b36275154cb19a8f`. That tree is kept
unpacked and is untracked; `.gitignore` says why.

```c
#define X8H7_BUF_SIZE     (256)
#define FIXED_PACKET_LEN  X8H7_BUF_SIZE
#define X8H7_PKT_SIZE     (X8H7_BUF_SIZE - 8)    /* 248 */

typedef struct __attribute__((packed, aligned(4))) {
  uint16_t  size;        /* subframe headers are counted in this */
  uint16_t  checksum;    /* size ^ 0x5555 */
} x8h7_pkthdr_t;         /* 4 bytes */

typedef struct __attribute__((packed, aligned(4))) {
  uint8_t   peripheral;
  uint8_t   opcode;
  uint16_t  size;        /* this subframe's payload alone */
} x8h7_subpkt_t;         /* 4 bytes */
```

So the `- 8` is two headers, and a single maximal subframe fills the constant
transfer exactly:

```
 offset   0       4       8                                      256
          +-------+-------+--------------------------------------+
          | pkt   | sub   | payload                              |
          | hdr 4 | hdr 4 | 248                                  |
          +-------+-------+--------------------------------------+
                  |<------ hdr->size = 4 + 248 = 252 ----------->|
          |<------- transfer = 4 + 252 = 256 ------------------->|
```

| name | value | what it bounds |
|---|---|---|
| `X8H7_PKT_SIZE` | 248 | a single subframe's payload; enforced on receive |
| largest `hdr->size` | 252 | the packet header's own field, headers included |
| `FIXED_PACKET_LEN` | 256 | the whole transfer, constant in this revision |

**248 and 252 are different limits and neither stands in for the other.**
Using 248 as the superframe cap gives away four bytes on every exchange and
shows no symptom, because nothing refuses a frame for being too small. Using
252 as the subframe cap writes past the receive buffer.

**Ours, therefore:** `X8H7_MAX_SUPERFRAME` is 252, and the per-subframe
payload cap is 248.

> **Superseded, 2026-12-01, and this paragraph is a standing reference rather
> than a dated observation, so the correction belongs here rather than only in
> a later entry.** Those two numbers were right against the vendor driver at
> `c0b3550` and have been wrong since driver patch 0008 raised the exchange to
> 1024. They are now wrong in kind as well as degree: `X8H7_MAX_SUPERFRAME` is
> no longer the length anything uses. It is the build's **absolute ceiling**,
> 65532, after the one constant doing two jobs was split — the length in force
> at boot is `X8H7_DEFAULT_SUPERFRAME`, 1024, and the length actually running
> is negotiated and readable from the `wire` verb's `exchange_bytes`. The
> per-subframe cap is a separate quantity again, `X8H7_SUBPKT_MAX`, 1020,
> which patch 0011 made independent of the exchange. The vendor figures quoted
> above this line stay, because they are the provenance for revision
> `c0b3550`.

`X8H7_UI_DATA_MAX` in that driver is 1024. It describes the character
device's interface and not what the link can carry, and it is where this
project's 1020-byte declaration came from.

Full derivation, provenance, and the two defects reading it exposed: the
2026-11-25 entry immediately below.

---

## 2026-11-29 — the 1024-byte exchange is built and flashed, and the board went off the network because the modules were installed in the wrong order

**STATE: the board needs its power cycled by hand.** It stopped answering the
network part way through the module install and did not come back after two
and a half minutes of polling by name and by address. Nothing remote reaches
it: the debug port on this board is driven by its own Linux, so that is gone
with the network.

```
  ping portenta-x8.local   ->  could not find host
  ping <last known address> ->  destination host unreachable
  port 22                   ->  closed
  150 s of polling, name and address  ->  no response
```

### The ordering mistake, which is mine and worth stating plainly

Both sides of the exchange size have to move together, so there is a window
with a mismatched pair whichever order they go in. I chose firmware first, on
this reasoning:

> flashing runs over the debug port and does not need the link at all, while
> the module install is the quick step and the one that brings the link back

The first clause is true and the conclusion does not follow. **The module
install contains an unload, and the unload needs the link.** The bridged
peripheral modules talk to the coprocessor on their way out - a network
interface brought down, a serial port drained, a timer released - and each of
those sends a request and waits for a reply. With the firmware already armed
for 1024 bytes against a 256-byte driver there are no replies, so a stop path
waited in the kernel, where it cannot be killed.

**So the order is modules first, while the link still works, then the
firmware.** The mismatched window is the same length either way; only one of
the two orders puts an uninterruptible wait inside it.

`kernel/deploy_x8h7_modules.py` now reads the version attribute before it
unloads anything and refuses if it does not answer, naming this consequence.
`--force` is there for a board somebody can reach. A check that only runs when
remembered is not a check, which is why it is in the script rather than in
this entry.

### What is on the board right now

Read from the output before contact was lost, so it is what the tools
reported rather than what the board can currently be asked:

| | |
|---|---|
| coprocessor flash | **the 1024-byte firmware**, written and read back equal - OpenOCD reported `** Verified OK **` and reset the part |
| that image's trial state | on trial. It was never gated, so an unconfirmed boot reverts it |
| `/lib/modules/<release>/extra/` | still the **256-byte** modules: the install writes after the unload, and the unload is where it stopped |
| the five stale backup directories | relocated to `/var/lib/x8h7-modbak/`, which is outside the module search path |
| `modules.dep` | still names `extra.bak-20261129-045026/`, a path that no longer exists |

So after a power cycle Linux boots, the vendor service tries to load the
bridge modules, and `modprobe` fails because the index points at a directory
that was moved. That is recoverable and not fatal - the modules are
blacklisted and loaded by a service, so a failure there does not hold up the
boot, and `depmod -a` reindexes `extra/` where nine modules are sitting.

**The link will still be dead after that**, because those nine are the
256-byte set and the flash holds the 1024-byte firmware. Two ways out, and
the first is cleaner:

- install the 1024-byte modules, which are built and waiting, with the
  firmware already matching them; the deploy script's own link check has to
  be passed with `--force` for this one, because the link cannot answer until
  both sides agree
- or revert the firmware to the confirmed 256-byte image and come back to it

### The index was pointing at a backup, which is the find underneath all this

Before any of the above, the read-only check turned up something no amount of
care at the keyboard would have caught:

```
  modules.dep  ->  extra.bak-20261129-045026/x8h7_drv.ko
```

**The driver being loaded came out of a BACKUP directory.** Three earlier
module sets had each been installed by hand, and each had moved the previous
one aside as `extra.bak-<stamp>` and left it inside
`/lib/modules/<release>/`, which is the module search path. `depmod` indexes
every directory under there, so the same nine module names existed in six
places and which one `modprobe` resolved was settled by directory iteration
order.

A copy into `extra/` followed by `depmod` and a reload therefore reports
success at every step and can load the OLD driver, with nothing in `lsmod`,
`dmesg` or the copy itself saying which came up. That is why the deploy is a
script now, and why it takes the backups out of the search path and then
checks that the index points where it just wrote.

**And it verifies by behavior, not by path.** `modinfo -F srcversion` is empty
for these modules, so there is no build identifier to compare. What tells the
two drivers apart is the length of the transfer they perform, and the
controller counts bytes and transfers separately:

```
  bytes / transfers == the exchange size
```

`--expect-bytes 1024` makes that a refusal rather than a line to read past.
Before any of this it read 256, four thousand transfers in.

### Three things that cost time before the board was touched at all

**The recipe would not parse, and the switched-off form is what broke it.**
Patch 0008's line had been kept in `SRC_URI` as a commented-out entry with the
reason beside it, which reads as the obvious way to keep a switch and its
rationale together. Bitbake does not allow a comment between the
continuations of a multi-line value:

```
  There is a comment on line 48 ... which is in the middle of a multiline
  expression. This syntax is invalid, please correct it.
```

It parsed while the surrounding lines were comments too and stopped the moment
one of them became real. The commentary is above the assignment now.

**The build environment opened a dialog and waited nineteen minutes.**
`setup-environment` with no machine set puts up a terminal menu of every
machine in every layer. The log stayed empty and it looked like a long
compile; it was a prompt with nobody to answer it. `MACHINE=portenta-x8` and
`DISTRO=lmp-base` preset, and stdin closed so anything else that tries to ask
fails at once.

**The built modules are not where a build leaves them.** `do_rm_work` runs as
part of the build, so searching `tmp/work` for the new `.ko` files finds
nothing after a successful build - the first version of the flatten step
reported zero modules and exited. The packages are the durable output, so the
nine `.ipk` files get opened instead. The deploy root is also not at its
default: it is set in the build's own site configuration and is read from
there rather than assumed.

### What was built, and does pass its tests

```
  exchange            1024 bytes
  declared cap        1020  (patch 0008, the payload region exactly)
  firmware RAM        25988 bytes, up 3072 for the larger buffers
  shared selftests    7 of 7 pass, at BOTH cap selections
```

The declared cap is now a named choice beside the exchange size, with both
values written down, because it belongs to whichever driver is running:
`X8H7_BUF_SIZE - 8` for the stock one and `- 4` once 0008 is applied. A cap
set for the driver that is not running fails in either direction - too tight
and our frames are discarded, too loose and we build frames it throws away.

**And a selftest case that only applies under one of them is compiled out
under the other rather than deleted**, so selecting the stock cap again brings
its guard back with it. Proved by selecting each in turn and running the whole
set.

### The check field is written and selected off

`X8H7_CHECK_FIELD` is `NONE` and the scaffolding under it compiles both ways,
proved by building each. It uses the coprocessor's own register - polynomial
0x1021, all-ones start, the same function as `linkf_crc16` - and the two bytes
are always clocked, so the wire length is one number plus a constant and the
two ends cannot disagree about framing while disagreeing about policy.

Confirmed from the silicon vendor's own driver that the transfer size counts
data frames only and is never adjusted for the check field, so the engines
stay programmed for the payload and never see those two bytes.

It stays off until the driver patch that computes the same field is built,
because the length on the wire moves with it - the same coupling as the
exchange size, and the same lesson about which order to apply it in.

### And the clock step has a constraint worth knowing before it is tried

The achievable rates are the module clock divided: 50, 25, 16.67, 12.5, 10.
Asking for 25,000,000 lands exactly, where the present 20,000,000 is served
with 16.67.

The slave side is the question. Published guidance puts slave-mode input at
half the peripheral clock, and this coprocessor's kernel clock is 64 MHz, so
25 MHz is inside that. But a report from the silicon vendor's own forum
describes corruption above about 22.8 MHz on this family in slave mode with
memory access, attributed to the lag from clock edge to data out - which is
the slave-transmit direction, the one the application processor would see.

**That paragraph runs three kinds of statement together, and they carry very
different weight.** Separated, because the 22.8 figure was later used to argue
about a clock step and deserves to be read for what it is:

| | source | can it be checked from here |
|---|---|---|
| peripheral-mode input at half the kernel clock | the part's own documentation | yes, in the datasheet |
| corruption above about 22.8 MHz | **a forum thread, read in an earlier session, whose address was not recorded** | **no** |
| 25 MHz clean, 50 MHz wholly corrupt | this board, 2026-12-01, counted by the check field | yes, below in this file |
| **the master's read cycle time is 43 ns, so 23.26 MHz** | **the i.MX datasheet, `IMX8MMIEC` Rev. 2, Table 30** | **yes, and it has now been read** |

**And that last row largely vindicates the 22.8.** The datasheets were read
on 2026-12-01 - see `docs/HARDWARE_FROM_MANUAL.md` - and the master's
documented read limit is **23.26 MHz**, within half a megahertz of the forum
figure this file spent three paragraphs discounting. The discounting was
correct about the figure's PROVENANCE and wrong to leave the impression that
the number was therefore doubtful: it was approximately right, for a reason
printed in a datasheet nobody had opened. Reading the sheet cost one command.

**The 22.8 figure is second-hand and uncited.** It is a user report rather
than vendor documentation, the thread was not linked when it was written down,
and no attempt is made here to reconstruct a reference for it. A
plausible-looking citation would be followed, found not to say this, and would
leave a reader unable to tell which of the other references in this file were
real. Anyone relying on the figure should find the thread first.

**And this board neither confirms nor refutes it.** 25 MHz is above 22.8 and
ran clean over 2850 exchanges with zero check errors; 50 MHz failed every
exchange. Nothing was measured between 25 and 50, so the threshold could sit
anywhere in that gap, and the mechanism the report describes - clock edge to
data out - is not something these counters can see. What the measurement
settles is the only question that mattered: whether 25 MHz is usable on this
board. It is.

That is exactly why the check field comes before the clock rather than after:
raising the rate without it would produce a throughput number with no way to
tell a faster link from a corrupt one.

---

## 2026-11-29 — THE GATE PASSES: whoami answers over the byte pipe, and an answer longer than one exchange is split

```
  gate: PASS
    whoami answered: appid 'portenta-x8-m7 fw 0.1.0'

  appid      portenta-x8-m7 fw 0.1.0
  project    Portenta X8 bring-up
  board      arduino_portenta_x8/stm32h747xx/m7
  built      Nov 29 2026 14:46:22
  uptime     0d 00:00:31
  attest     none
  link       x8h7 byte pipe, framed
```

**This is the Stage B step-2 criterion met in full**: the identity peripheral
answers our version, a frame round-trips through `0x0A`, exchanges climb and
nothing is short. `confirm` is now the only thing between this image and being
marked good.

### Four layers, four counters, and the one that told the truth

The request was dispatched and answered on the coprocessor and nothing came
back, so the question was which of four handoffs lost it. Each layer keeps its
own counter, so `tools/x8m7frame_board.sh` reads all four either side of one
write and the answer is positional rather than inferred:

```
  bus layer      superframes  98 -> 99     the superframe arrived and parsed
  frame layer    frames        4 -> 5      a complete inner frame came out
  verb layer     requests      2 -> 3      dispatch ran
                 replies       2 -> 3      and an answer was produced
  output queue   g_out_len     0 -> 0      and the queue was empty afterwards
  transport      completions 148 -> 149    ONE exchange in the whole window
                 controller bytes +256     which agrees: one 256-byte transfer
```

Every layer reported success and the answer never left. **`g_out_len` back at
zero was read as "the reply was collected" and meant "the reply was never
there"** - the same quantity for both, which is what made it the wrong thing
to look at.

The single transfer is what settled it. One exchange means the request came in
and nothing went out, so the reply was built into a buffer that was never
clocked, or never built at all.

### What was wrong: a 258-byte answer and a 256-byte queue

Measured on the build host rather than guessed, by calling the identity verb
directly:

```
  report bytes      249
  framed reply      258
  one subframe adds 4
  driver cap        248 bytes of declared payload
  exchanges needed  2
```

`g_out` was `X8H7_MAX_SUPERFRAME`, 256 bytes. The answer is 258. So
`queue_out` took its `g_out_len + n <= sizeof(g_out)` branch, discarded the
whole frame, and left `g_out_len` at zero - and `linkv_handle` had already
counted a reply, because producing one and placing it are different acts.

**The drop was silent, and that is the defect behind the defect.** A counter
on that branch would have put the cause in the first reading. `g_out_dropped`
exists now and is in the `stats` verb.

### And a second limit under it, which enlarging the queue alone would not fix

Even with room to hold the answer, 258 bytes cannot cross in one exchange:

- the superframe payload region is the exchange less its 4-byte header, 252
- the driver accepts a declared length of at most `X8H7_BUF_SIZE - 8`, **248**
- one subframe spends 4 more on its own header, so **244 bytes of stream**

So the stream has to be split, and the sender is the only side that can split
it: the byte pipe carries no message boundaries, so the far end takes every
length from the inner frames themselves and holds a partial one until the
rest arrives. `x8h7_build_outgoing` now sends as much as fits and keeps the
rest for the next exchange, and `x8h7_bus_pending` already held the request
line while bytes remain, so the drain needs nothing else.

`x8h7_room` was added to the wire module for this, returning the data bytes
one more subframe can carry. A caller that asks and then adds that many is
never refused, which is the property that makes splitting correct rather than
approximately correct.

### The 248 cap is now enforced where a frame is built, and the selftest said the wrong number

`x8h7_add` checked its length against `X8H7_MAX_SUPERFRAME`, so it accepted a
declared payload of 252 - four bytes past what the driver takes. The driver
discards such a superframe **whole**, so every subframe inside it goes
undelivered.

The selftest asserted that behavior and called it correct:

```c
  CHECK(total == X8H7_MAX_SUPERFRAME,
        "filling it exactly reaches the cap the far end enforces");
```

That case passed throughout the day every frame this side sent was being
discarded. A ceiling test naming the wrong ceiling certifies a sender for
sending what the receiver throws away. `X8H7_MAX_DECLARED` is now a constant,
`x8h7_add` checks against it, and two cases were added: the region-filling
declaration must be REFUSED, and an empty builder must offer exactly the cap
less one subframe header.

**Proved by planting the old value.** With `X8H7_MAX_DECLARED` set back to
`X8H7_MAX_SUPERFRAME - 4` the selftest reports two failures by name, including
`MUST REJECT a payload filling the region, which the driver discards whole`.
Restored, all seven shared selftests pass.

### The relay could not have read an answer either, however good the firmware

`tools/x8relay_board.py` did select-then-read, and both halves were wrong
against this driver:

- `x8h7_ui_read` calls `wait_event_interruptible` **unconditionally**, so
  `O_NONBLOCK` buys nothing and a read with nothing queued does not return.
- the driver registers no `.poll`, so the kernel reports the file permanently
  ready and `select` returns at once saying nothing about whether bytes exist.

So the relay returned instantly from the select and then blocked forever in
the read; its own timeout never ran and the secure-shell channel carrying it
expired first, which reads as a network fault. The 2026-11-28 note in
`tools/x8link.py` blamed the open or the write, and the read was the one that
blocks.

The wait IS interruptible, so an interval timer whose handler raises turns it
into a bounded read. Collection continues until the device goes quiet, which
is what lets the two pieces of a split answer be reassembled rather than the
first piece returned as a corrupt frame.

### What a whoami round trip costs

```
  completions        8 -> 12      4 exchanges
  controller bytes   +1024        which agrees: 4 x 256
  g_out_dropped      0
  unknown_type       0
  crc_errors         0
  resyncs            0
  frames rejected by the header check: 0
```

**Four exchanges for a 258-byte answer**, and the arithmetic accounts for all
four: one carries the request in; the next carries whatever was already armed,
because a buffer built now is armed for the exchange after the one in flight;
then 244 bytes; then the remaining 14. At the measured 216 us of controller
overhead per transfer that is about 0.9 ms of overhead per identity exchange,
which is the cost the 1024-byte frame of step 3 exists to remove.

### A field that cannot be trusted for what it looks like it says

The report above says `built Nov 29 2026 14:46:22` and the image was linked at
15:56. `__DATE__ " " __TIME__` lives in `shared/whoami_app.c`, which an
incremental build does not recompile, so the field carries the stamp of the
last build that happened to touch that file. For a moment the freshly flashed
image looked like the previous one still running.

Not fixed, and deliberately: regenerating it every build would relink every
build and make identical sources produce different images. What identifies an
image is its content hash, which the flashing tool records before the write
and verifies by reading flash back afterwards - `5e0c0aee` here. The comment
beside the field now says so, because the field invites the other reading.

---

## 2026-11-29 — the identity peripheral answers, 10 of 10, and Linux reads our firmware's own version

```
  --- version, ten attempts ---
   1 portenta-x8-m7 0.1.0
   ...
  10 portenta-x8-m7 0.1.0
  version: 10 ok, 0 failed

  --- unique identifier, three attempts ---
  1 <chip UID>
  2 <chip UID>
  3 <chip UID>

  --- any frame rejected by the header check ---
  discard lines: 0
```

**This is the marker test passing.** `/sys/kernel/x8h7_firmware/version` is the
attribute the vendor's own flashing script reads to decide whether to reflash,
and it now returns a string that only our firmware can produce. A version that
changed proves the image is EXECUTING; a successful write proves only that it
was stored.

The unique identifier is read out of the part at `UID_BASE` rather than stored
in the image, so two boards cannot claim the same identity. It reads the same
every time.

### What was missing: nothing queued a reply

`on_subframe` accepted peripheral `0x09` and returned without answering, and
`x8h7_build_outgoing` could only ever emit a `0x0A` subframe. The frames were
crossing and being accepted; this side simply had nothing to put in them.

The contract comes from the driver, which is explicit about it:

```c
#define X8H7_H7_OC_FW_GET   0x10     /* data treated as a string */
#define X8H7_GET_UID_REQ    0x78
x8h7_pkt_send_sync(X8H7_H7_PERIPH, X8H7_H7_OC_FW_GET, 0, NULL);
...
if (rx_pkt.opcode == X8H7_H7_OC_FW_GET && rx_pkt.size >= 1)
```

**The reply must carry the same opcode as the request**, because the driver
matches on it and discards anything else - an answer with the wrong opcode is
the same as no answer. And the length excludes the terminator, because the
driver null-terminates at `data[size]` itself.

### Two defects in the request line, found by measuring instead of assuming

The reply is held in a one-deep slot and goes out in the next exchange the
controller runs. The controller initiates every exchange, so this side has to
ask for one - and asking was wrong twice.

**First: it asked about the wrong thing.** The condition was
`x8h7_bus_pending()`, which reads the protocol layer's queues - but BUILDING
EMPTIES THEM. By the time the line was tested the reply had already moved into
the buffer, so the answer was always "nothing pending" and the line stayed
released. The reply then waited for traffic the controller happened to start
for some other peripheral. **One attempt in three succeeded.**

**Second: it released too early.** Asking about what was just built got two in
three. A reply built now is armed for the exchange after the one already
armed, so it leaves one exchange later than the request that asked for it -
and the line was released in between.

Fixed by tracking the declared payload of each buffer set and holding the line
while either is non-zero, clearing a set when the completion interrupt
confirms it was clocked. **Ten of ten.**

The general shape, which is the third time this file has recorded it: a
condition read from the wrong side of a hand-off answers truthfully about a
state that has already moved on.

### What is left

`whoami` over the byte pipe `0x0A` still does not answer, so `m7load.py gate`
still fails. That is the inner frame layer and the verb table - a different
layer from this one, with its own selftests, riding a transport and a reply
path that now both work.

---

## 2026-11-29 — THE TRANSPORT IS DONE: every exchange completes, and our own driver patch caught the frame bug

Completion now drives the cycle. The peripheral's end-of-transfer interrupt
hands the buffer up and arms the next exchange; the slave-select edge only
counts.

### The rate, measured against the controller's own counter

`tools/x8m7rate_board.sh` provokes a known number of transfers and reads the
firmware's completion counter either side of them, so neither number is an
inference:

```
  controller transfers:    24
  coprocessor completions: 24
  completed: 100%
```

Supporting counters after the change:

```
  exchanges        15 -> 57     short_exchanges   0
  arm_failures      0           spi_spurious_n    0
  IER = 0x00000068              end-of-transfer, underrun and overrun enabled
  rx_buf set 0     04 00 51 55 06 02 00 00
  rx_buf set 1     04 00 51 55 06 02 00 00     both sets receiving
```

Valid headers in both buffer sets, so the swap works. **Zero short exchanges
and zero arming failures across every exchange since.**

### A counter used as a denominator, and the correction

An intermediate reading looked like a 4% completion rate: 15 completions
against `nss_edges_n` of 359. **`nss_edges_n` is not a transfer count.** The
external interrupt line it comes from is shared across six pins, so it
over-counts, and dividing by it produced a failure rate where there was none.
The controller's own byte total is the denominator, and against that the rate
is 100%.

The lesson is the same one this file keeps recording: a count is evidence
about the thing it counts. `eot_n` counts completions, and only the
controller's own counter can say how many were offered.

### Then the frames were discarded, by the check this project added

With the transport working, nothing above it answered - and the reason was in
the kernel log, named, counted, and put there by driver patch 0001:

```
  x8h7: header claims 252 bytes, buffer holds 248, discarded (177 so far)
```

Every frame this side built declared the full payload region - the exchange
less its four-byte header, 252 - while the driver bounds a declared size at
`X8H7_PKT_SIZE`, the exchange less **eight**, 248. So every frame was legal by
this side's arithmetic and illegal by the other side's, and 177 went in the
bin before anything else noticed.

**This repository's own note had the arithmetic wrong.** `shared/x8h7.h` said
248 "is 256 less the four-byte frame header and a four-byte subframe header -
so 256 here agrees with the driver exactly and needs no driver change". The
first half is how the number is composed; the conclusion does not follow,
because the driver applies that bound to the WHOLE declared payload rather
than to one subframe's data.

Fixed by declaring the length actually built instead of the maximum. The old
reasoning for declaring the maximum - that a constant length keeps the arming
independent of the bytes received - does not hold: the arming uses the
peripheral's transfer size, which is constant either way, and the declared
size only tells the other end how much to parse.

**The discard message is gone and frames are now accepted.**

### A defect left in patch 0001, recorded rather than fixed

That bound is too strict by four. The driver's receive buffer is 256 bytes and
the payload starts at offset 4, so a declared 252 fits exactly and is legal.
Patch 0001 compares against `X8H7_PKT_SIZE` (248), which is the largest data
field of one subframe, not the largest payload.

The vendor's firmware never hit it because it declares small sizes; ours hit
it on every single frame because it declared the maximum. The correct bound is
`X8H7_BUF_SIZE - 4`.

Not changed yet: it needs the kernel module rebuilt, and nothing needs a
252-byte payload today. **It will reject a legitimate maximal frame from any
firmware**, so it has to be fixed before frame sizes are raised.

### What is left, and it is not the transport

Peripheral `0x09` still does not answer: the frames cross and are accepted,
but this side is not putting a reply in them. That is the protocol layer -
receive, dispatch, queue a response - above a transport that now works.

---

## 2026-11-29 — THE LINK WORKS. A full exchange completes when our interrupt handler is told not to touch it

`X8H7_ARM_ONCE 1`: arm one exchange at startup, and the slave-select handler
only counts edges - no counter reads, no abort, no re-arm, nothing written to
the peripheral. One flash, two possible outcomes, both conclusive.

### A valid superframe arrived

```
  --- rx_buf set 0, first 16 bytes ---
  0x24000000: 04 00 51 55 06 02 00 00 00 00 00 00 00 00 00 00
```

| field | bytes | value |
|---|---|---|
| size | `04 00` | 4 |
| checksum | `51 55` | `0x5551`, and 4 XOR `0x5555` is `0x5551` |
| subframe | `06 02 00 00` | peripheral `0x06`, opcode `0x02`, size 0 |

The declared size is 4 and the payload is exactly those 4 bytes. **The
application processor asked the clock peripheral something and this side
received the question intact.**

### And the exchange completed, both directions

```
  TX engine  NDTR 0, enable cleared   -> all 256 bytes moved, finished
  RX engine  NDTR 0, enable cleared   -> all 256 bytes moved, finished
  SR = 0x0001907f                     -> EOT set, TXC set, RXWNE set
```

`UDR` and `OVR` are also set, which is correct for this experiment: after that
exchange nothing re-armed, so later clocks found no data ready and no space.

### What it proves, and what it costs to admit

**Everything configured is correct.** The peripheral, pin control, kernel
clock, software slave-select, arming order, transfer size and both engines all
work - a complete 256-byte exchange crosses and parses.

**The fault is the re-arm path, and it always was.** The handler fires on
chip-select release and its first act is to abort; that is what destroyed
every exchange across four images. The arming order, the hand-primed byte, the
slave-select mode and the abort sequence were all real differences from the
silicon vendor's driver and worth fixing on their own merits - but **none of
them was the bug**, and four flashes went into the configuration while the
defect sat in the event model.

**The reading that should have pointed here sooner** was present from the
first probe: `IER = 0x00000000`. No peripheral interrupt was ever enabled, so
completion could never drive anything, and the only event available was a pin
edge that means "the controller stopped talking" rather than "the transfer
finished". That was written down after flash 1 and treated as context instead
of as the lead.

### The owner's correction is what unblocked it

The assumption under investigation was that the slave was at fault and the
controller's behavior was unknown. Being told plainly that the controller is
clocking moved the question to the other side of the link, where the
controller's own counters settled it in one read with no flash at all:

```
  spi2: messages=3363 transfers=3363 bytes=860928 errors=0 timedout=0
```

860928 is 3363 times 256 exactly.

### WHICH edge the handler fires on is still open, and this result does not settle it

Two explanations remain, and the arm-once result is consistent with BOTH,
because in this image the handler does nothing whichever edge it runs on:

- **The handler fires at the END of a transfer** (chip-select released) and
  aborting there is still too early - the peripheral needs until end-of-
  transfer, which arrives after the last clock. The cure is to re-arm from the
  end-of-transfer interrupt, as the silicon vendor's driver and the stock
  firmware both do.
- **The handler fires at the START of a transfer** (chip-select asserted),
  because `GPIO_ACTIVE_LOW` on this pin inverts what `GPIO_INT_EDGE_RISING`
  asks for. Then it has been switching the peripheral off at the first clock
  of every exchange, and the cure is one flag.

The second is far cheaper if true, so it is measured first.

Reading the headers says the first: `GPIO_INT_EDGE_RISING` lacks
`GPIO_INT_LEVELS_LOGICAL` (BIT 23), and the inversion in
`z_impl_gpio_pin_interrupt_configure` is gated on that bit, so the trigger
should be the physical edge. **That is a reading, and the question is worth a
counter rather than a reading** - the stock firmware does not trust the
trigger either, it reads the pin level in its own handler before deciding.

### Settled: the trigger is the PHYSICAL rising edge, and the handler still runs mid-transfer

Two measurements, and the second is the one that counts.

**The pin level inside the handler was ambiguous**, which is a property of the
probe rather than of the hardware:

```
  nss_low_n  = 217      pin low when the handler ran
  nss_high_n = 119      pin high when the handler ran
  sum        = 336      exactly the handler's invocation count
```

A level read after interrupt latency cannot distinguish "triggered on the
falling edge" from "triggered on the rising edge, and the controller asserted
chip select again before the handler got to the read".

**The interrupt controller's own registers settle it with no latency:**

```
  EXTI_RTSR1 = 0x00008000    bit 15 set   -> rising trigger armed
  EXTI_FTSR1 = 0x00000000    bit 15 clear -> falling trigger NOT armed
```

So `GPIO_INT_EDGE_RISING` on a pin declared `GPIO_ACTIVE_LOW` produced a
**physical** rising-edge trigger. The active-low inversion was not applied,
which is what the header says: the macro lacks `GPIO_INT_LEVELS_LOGICAL`
(BIT 23) and the inversion is gated on that bit. The edge is correct.

### What the ambiguous measurement revealed instead, which is the mechanism

**217 of 336 invocations found chip select ALREADY ASSERTED AGAIN.** The
controller's next transfer had begun before this handler reached its first
register read. So:

1. an exchange completes cleanly - proven by the arm-once image: all 256
   bytes both directions, a valid header, end-of-transfer set
2. chip select rises and this handler is entered
3. two times in three, the NEXT exchange is already under way
4. the handler's first act aborts the peripheral, destroying it
5. repeat

**That is why no configuration change could have fixed this.** The arming
order, the hand-primed byte, the slave-select mode and the abort sequence were
all genuine differences from the silicon vendor's driver, and fixing them was
right - but the defect was always that this handler tears down a transfer that
is already running.

It also explains the one reading that never fitted: a transfer count that
moves a little and then stops, with a queue that fills once. That is an
exchange being killed partway, over and over.

### What changes next

Re-arm from the end-of-transfer interrupt, which the peripheral raises when it
has moved the frames it was armed for. That is what the silicon vendor's
driver and the stock firmware both do, and it cannot fire during a transfer
because it IS the end of one.

The pin edge stays, demoted to detecting a SHORT exchange - the one thing a
completion-driven model cannot see, and the counter that distinguished every
state through this diagnosis.

`X8H7_ARM_ONCE` stays in the tree at 0. It is the only way to ask whether the
peripheral or the transport is at fault, and that question returns every time
this file changes.

---

## 2026-11-29 — flash 4: aborting properly moves the transfer state for the first time, and stops being predictable

Added the rest of what the silicon vendor's `SPI_AbortTransfer` does and our
arming path never did: gate BOTH engine request lines closed, clear every
status flag through the flag-clear register, then start each engine and open
its own request line after it. The request lines used to be opened once at
initialization and left open for the life of the firmware.

### The first change in the transfer state across four images

```
flash 1, 2, 3:   SR = 0x00010000   CTSIZE = 1
flash 4:         SR = 0x00ea0000   CTSIZE = 234
```

`CR2.TSIZE` is 256 throughout. So the count moved by 22 where it had been
stuck at 1 regardless of ordering, slave-select mode or priming. **The abort
reaches state that clearing the enable bit does not**, which is what it was
predicted to do.

### And it still does not carry data

```
  transmit engine   240 of 256 remaining   -> 16 moved, one queue's worth
  receive engine    256 of 256 remaining   -> nothing moved
  rx_buf                                   -> all zeros
  SR low 16 bits    0x0000                 -> no error flag, RXP clear
```

### What cannot be reconciled, stated rather than explained away

`CTSIZE` decremented by 22 while only 16 bytes ever entered the transmit
queue, the receive engine moved nothing, and `RXP` is clear. On a full-duplex
bus 22 frames cannot be sent without 22 being received. So at least one of
those readings does not mean what its name says in this state, and **that is
the same trap as the retracted "255 of 256"** - a count that looked like
motion when nothing moved.

**No further conclusion is drawn from it.** The honest position is that the
peripheral's state is now being changed by our arming and the data path still
never runs, and the reference manual has not been read on what `CTSIZE` does
before a transfer begins.

### Four flashes is where predicting stopped

Flashes 2 and 3 were predicted and the predictions held: the queue filled by
exactly one queue's worth when the ordering was fixed, and the slave-select
mode bit appeared in CFG2. Flash 4's outcome was NOT predicted - a third
result, neither success nor unchanged.

**That is the point to stop.** A flash whose outcome is not predicted is a
guess, and the next one would be the fifth today.

### What is left, and it is structural rather than a bit

Every change so far has patched the arming path while keeping our event
model: re-arm on the slave-select edge, with no peripheral interrupt enabled
at all - `IER` has read `0x00000000` in all four images. The vendor's model is
the other way round:

- the peripheral interrupt is enabled and serviced
- completion drives the cycle, through the transfer-complete callback
- the slave-select edge is NOT the re-arm trigger

Ours aborts and re-arms on a pin edge, which may be aborting transfers that
were about to complete. Moving the re-arm onto completion changes the event
source of `shared/x8h7_xchg.c`, so it is a design change to be decided rather
than the next thing to try.

**One property of ours is worth keeping through that change.** The edge count
detects a SHORT exchange explicitly; the vendor's completion callback fires
only on completion and sends everything else to an undifferentiated error
path. `short_exchanges` is what distinguished "edges arrive, nothing shifts"
from "nothing happens at all" through this whole diagnosis.

---

## 2026-11-29 — the prime is confirmed unnecessary, and the remaining fault is the re-arm model rather than any single bit

Three images flashed, each carrying one decided change, each probed over the
debug port rather than guessed at. The prime question is **answered and
closed**. The link still does not run, for a reason that is now located.

### Flash 2: the vendor's arming order, and the prime confirmed unnecessary

Engines started before the peripheral is enabled; no byte written by hand; no
`CSTART`.

| | flash 1, primed | flash 2, engines first |
|---|---|---|
| CR1 | `0x201` - enabled, `CSTART` set | `0x001` - enabled, `CSTART` clear |
| transmit engine source | `tx_buf + 1` | `tx_buf` |
| transmit engine remaining | **255 of 255** | **240 of 256** |

**16 bytes moved, which is exactly one queue's worth**, the moment the
peripheral was enabled and before any clock could arrive. That is precisely
the mechanism the reordering was predicted to produce.

**So the prime was a patch for a window the old ordering created.** Arming
first removes the window. There is no hand-written byte to account for, no
`len - 1` engine length, and no question about whether a register write counts
against the transfer size. **Closed.**

### Flash 3: software slave-select, which is what the vendor uses

`MX_SPI3_Init` in the vendor's own firmware sets `SPI_NSS_SOFT`; ours had
`LL_SPI_NSS_HARD_INPUT`. With hardware management the peripheral gates
shifting on its own slave-select input; with software management it shifts on
the clock and the exchange is bounded by the transfer size.

Applied and confirmed in the register: `CFG2` went from `0x00000000` to
`0x04000000`, bit 26.

**It changed nothing measurable.** Transmit engine still 240 of 256, receive
engine still 256 of 256, receive buffer still all zeros.

The vendor also leaves PA15 a plain input rather than handing it to the
peripheral - `GPIO_MODE_INPUT`, pull-up, where ours muxes it to function 6.
With software management the peripheral ignores the pin, so this is
consistency rather than a requirement, and it was left alone to keep one
variable per flash.

### What actually differs, found by reading how the vendor STARTS an exchange

The init was matched bit for bit and the fault survived, because the
difference is not in the configuration. It is in what drives the cycle.

**The vendor re-arms on TRANSFER COMPLETION. We re-arm on the slave-select
edge.**

```c
void HAL_SPI_TxRxCpltCallback(SPI_HandleTypeDef *hspi)
{
  ...copy out, reset the outgoing header...
  dma_load(false);          /* <- the re-arm lives here */
}

void dma_load(bool const swap_tx_buf)
{
  HAL_SPI_Abort(&hspi3);    /* <- a full abort first, every time */
  ...
  HAL_SPI_TransmitReceive_DMA(&hspi3, tx_buf, rx_buf, SPI_DMA_BUFFER_SIZE);
}
```

Three consequences, none of which our transport has:

- **`HAL_SPI_Abort` before every arm.** A full abort, not the `SPE` clear ours
  does. It aborts both engines, empties the queues and resets the transfer
  state. Our arming only toggles `SPE` and rewrites the transfer size.
- **The serial-peripheral interrupt is enabled** - `HAL_NVIC_EnableIRQ(SPI3_IRQn)`
  with `HAL_SPI_IRQHandler` wired up - because completion is what drives the
  cycle. Our `IER` reads `0x00000000`: we enable no peripheral interrupt at
  all, and take only the slave-select edge from the external interrupt
  controller.
- **The slave-select edge is not the re-arm trigger there.** Their
  `EXTI15_10_IRQHandler` watches PA15 going high, but the re-arm happens in the
  completion callback.

The engine channels are identical - controller 1 stream 0 for transmit,
stream 1 for receive, requests 62 and 61 - so that was never the difference.

### The reading that points at stale state

`SR.CTSIZE` has read **1** in all three images, with `CR2.TSIZE` reading 256
and no transfer having run. Freshly enabled, it should hold 256. A transfer
state that a `SPE` clear does not reset is consistent with every observation:
the queue fills once from the engine, no frame ever shifts, and the count
never moves. It is also exactly what an abort exists to clear.

**Not yet proven.** It names the next change: a real abort-and-flush in the
arming path, and if that is not enough, moving the re-arm onto completion as
the vendor does - which is a change of event source, not a bit, and so is a
considered change rather than a fourth flash today.

### What three flashes bought, stated plainly

Two real defects fixed and confirmed in the registers - the arming order with
its hand-primed byte, and the slave-select mode - and the remaining fault
narrowed from "the link is silent" to "the peripheral's transfer state is
never reset and nothing drives completion". The vendor firmware was flashed
back between each one and answered immediately every time, so the controller,
the pins, the driver and the wiring are all repeatedly proved sound.

---

## 2026-11-29 — RETRACTION: nothing crosses the wire at all, and the prime is a patch for a problem the ordering creates

**Retracts the "255 of 256 bytes move" entry below.** That number came from one
register and was wrong. The engines settle it.

### What the engines say, which is the measurement that matters

```
  --- TX engine, DMA1 stream 0: CR NDTR PAR M0AR ---
  0x40020010: 00000455 000000ff 40003c20 24000201
  --- RX engine, DMA1 stream 1: CR NDTR PAR M0AR ---
  0x40020028: 00000415 00000100 40003c30 24000000
  --- rx_buf set 0, first 16 bytes ---
  0x24000000: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
```

`NDTR` counts items **still to move**. Transmit shows **255 of 255** and
receive **256 of 256**, both with their enable bit set. **Neither engine has
moved a single byte**, and the receive buffer is entirely zero. Their
addresses are right: transmit points at `0x40003c20`, which is this
peripheral's transmit data register, and reads from `tx_buf + 1` because the
first byte is primed by hand; receive points at `0x40003c30` and writes to
`rx_buf`.

Our outgoing header is correct, so the build side is not in question:

```
  --- tx_buf set 0, first 16 bytes ---
  0x24000200: fc 00 a9 55 ...
```

Size 252 with checksum `0x55A9`, and 252 XOR 0x5555 is 0x55A9.

### Why the earlier reading was wrong

The handler computes `moved = GetTransferSize() - GetRemainingDataFrames()`.
Checked against the vendor's own definitions rather than assumed:

| accessor | field | value here |
|---|---|---|
| `LL_SPI_GetTransferSize` | `CR2.TSIZE`, bits 15:0 | 256 |
| `LL_SPI_GetRemainingDataFrames` | `SR.CTSIZE`, bits 31:16 | 1 |

So the handler computes 255 and reports a short exchange, and the previous
entry repeated that as "255 bytes moved". **Zero bytes moved.** `CTSIZE` holds
1 in a configuration where it never became a meaningful count, and taking a
difference of two registers produced a number that looked like a measurement.

Two readings in the same capture had already contradicted it and were noted
without being followed: `UDR` clear, so no transmit underrun, and `TXP` clear,
so the transmit queue was full. A path that had moved 255 bytes and starved on
the last one would show the opposite of both.

**The lesson is the arithmetic, not the register.** `armed - remaining` is a
derived quantity, and it reported motion that no engine, buffer or error flag
agreed with. The engines count what they did; prefer the thing that counts.

### The pins are correct, so that is eliminated

| pin | role | mode | function |
|---|---|---|---|
| PA15 | slave-select | 2, alternate | 6 |
| PC10 | clock | 2, alternate | 6 |
| PC11 | host-in | 2, alternate | 6 |
| PC12 | host-out | 2, alternate | 6 |

Slave-select reads high and the clock reads low, which is the idle state for
this mode. Pin control is applied at `m7/src/x8h7_slave.c:427` and the
hardware agrees with it.

Slave-select edges **are** arriving: `short_exchanges` went from 8 to 24
between two readings. The external interrupt controller watches the pin
independently of which peripheral owns it, so counting edges while nothing
transfers is exactly the shape of a bus whose data path never runs.

### Three deviations from the vendor's own peripheral-mode sequence

Read out of `stm32h7xx_hal_spi.c` in the tree the firmware is built against.
`HAL_SPI_TransmitReceive_DMA` does, in order:

1. start the receive engine, **then** set its request enable
2. start the transmit engine
3. set `TSIZE`
4. set the transmit request enable
5. **enable the peripheral last**
6. set `CSTART` **only** `if (hspi->Init.Mode == SPI_MODE_MASTER)`

Ours enables the peripheral first, writes one byte to the data register by
hand, starts the engines, then sets `CSTART` unconditionally.

- **`CSTART` is master-only.** All three places the vendor's driver sets it
  are guarded by that mode test, and the reference header documents it as
  "Start effective transfer on wire **for Master configuration**". Our
  `arm_exchange` calls `LL_SPI_StartMasterTransfer` on a peripheral-mode
  device, and the comment above it asserts the opposite - that in slave mode
  it is a gate the peripheral needs before it will look at the clock. That
  assertion has no support in the vendor's code, which never sets it for a
  slave, and slaves work.
- **The peripheral is enabled last there and first here.**
- **The vendor never writes the data register by hand.** There is no priming
  anywhere in that driver.

### What the prime is actually for, and why the ordering removes the need

The prime was added because of a real measurement recorded in
`m7/src/x8h7_slave.c`: starting the engines before enabling the peripheral
left the transmit queue empty at the first clock, and 35 exchanges arrived
with a complete header and a short payload.

**The vendor's driver avoids that by ordering rather than by priming.** With
the engine already started and its request enabled, enabling the peripheral
lets the engine fill the queue immediately - before any clock can arrive,
because the controller has not asserted slave-select yet. Enabling the
peripheral first, as ours does, is what creates the empty-queue window that
the prime then patches.

So the prime accounting question answers itself by disappearing: adopt the
vendor's order and there is no hand-written byte to account for, no
`len - 1` engine length, and no dependence on whether a register write counts
against `TSIZE`.

**This is a source and reference conclusion, and it has not been tested on
hardware.** It names the change the next flash should carry.

---

## 2026-11-29 — our firmware runs on the coprocessor, and the link is one byte short of working

**First hardware run of this firmware.** Flashed with `tools/m7load.py`, image
signed, OpenOCD verified the write, and the image is **on trial** -
`x8m7confirm.service` reverts it on the next Linux boot unless confirmed.

`gate` FAILED: `whoami` did not answer within 60 s, so the link is silent. It
is silent for a specific and narrow reason, and no flash cycle was spent
finding out which.

### What the firmware's own counters say, read over the debug port

```
  --- xchg: active ready pad, exchanges, short_exchanges, overruns ---
  0x24000f3c: 00000000 00000000 00000008 00000000
  --- arm_failures ---
  0x24000f20: 00000000
```

**8 short exchanges, 0 complete, 0 arming failures.** Slave-select edges
arrive, the arming succeeds every time, and every exchange ends early.

The program counter sits unchanged at `0x08005150` across a resume, a 300 ms
wait and a re-halt, in Thread mode with no exception active. That is
**correct** here rather than a hang: no exchange completes, so the semaphore is
never given, the bus thread stays blocked, and the core idles.

### The peripheral is configured correctly, and stops with one byte to go

```
  --- SPI3: CR1 CR2 CFG1 CFG2 IER SR IFCR, in that register order ---
  0x40003c00: 00000201 00000100 0007c007 00000000 00000000 00010000 00000000
```

| register | value | reading |
|---|---|---|
| CR1 | `0x201` | SPE set, CSTART set - enabled and released |
| CR2 | `0x100` | **TSIZE = 256**, armed for the agreed length |
| CFG1 | `0x7c007` | 8-bit frames, transmit and receive engine requests both on |
| CFG2 | `0` | peripheral mode, mode 0, most-significant bit first |
| SR | `0x10000` | **CTSIZE = 1 - one frame still outstanding** |

**255 of 256 bytes move, every time.** The controller's side is not in doubt:
`x8h7_pkt_send` sets `len = FIXED_PACKET_LEN`, and that is 256.

### The hypothesis this points at, which is NOT confirmed

The transmit path is primed by hand - one byte written straight to the data
register before `CSTART` - and the engine is then given `len - 1` bytes
starting at the second. That totals 256 only if the primed byte counts against
TSIZE. **If it does not, the engine supplies 255 frames for a 256-frame
transfer and the peripheral stalls on the last one waiting for data that never
arrives**, which is exactly `CTSIZE = 1`.

That fits every number above and is still a hypothesis. The prime exists
because of a failure measured in the other direction, recorded in
`m7/src/x8h7_slave.c`: starting the engines before enabling the peripheral
left the queue empty at the first clock, and 35 exchanges caught a complete
header and a short payload.

Which way the accounting actually goes is a reference-manual question and a
source question. **Neither is a reason to flash.** The next flash should carry
a change that was decided before it.

### What this does not yet explain

`active` and `ready` are both 0 and `bus_stats` is entirely zero. Both follow
from nothing ever completing, so neither is independent evidence - written down
so a later reader does not count them as further symptoms.

### A probe reading the wrong peripheral reported zeros as though they meant something

The first run of `tools/x8m7probe_board.sh` read `0x40003800` and reported CR1,
CR2, CFG1, CFG2, IER and SR all zero - which looks exactly like a peripheral
that was never configured, and would have sent the next hour into the clock and
pin-control code.

**`0x40003800` is SPI2 on this part.** SPI3 is at `0x40003C00`, which the
build's own device tree states: `/soc/spi@40003c00`, nodelabel `spi3`. The
zeros were an unused peripheral. Read at the right address, the same registers
show a correctly configured bus.

The script now takes the base as a parameter and prints the register map beside
the values, for the same reason the counter addresses are passed in: a
hardcoded address reads a confidently wrong word after anything moves.

---

## 2026-11-29 — our coprocessor firmware compiles and links, and the environment that does it had to be rebuilt from nothing

**Host-side only. Nothing was flashed and no hardware was involved.** Built
against the exchange size held at 256 so that the step which replaces the
vendor firmware changes one thing.

```
Memory region         Used Size  Region Size  %age Used
           FLASH:       28328 B         1 MB      2.70%
             RAM:       22084 B       512 KB      4.21%
            ITCM:          0 GB        64 KB      0.00%
            DTCM:          0 GB       128 KB      0.00%
          EXTMEM:          0 GB       256 MB      0.00%
           SRAM0:          0 GB       512 KB      0.00%
   text    data     bss     dec     hex filename
  28176     152   21888   50216    c428 zephyr.elf
```

Links `x8h7_xchg.c`, the single-phase exchange, confirmed out of the build's
own command list rather than assumed from the source list.

### The build environment recorded in this file did not exist on this machine

The 2026-11-23 entry below reports both targets configuring, compiling and
linking against **Zephyr 4.5.99 with software development kit 1.0.1**. That
workspace is not on this machine: no west, no Zephyr tree, no kit, in either
of the two Linux environments here. So the entry is a record of a build that
cannot currently be reproduced where it was written down, which is worth
knowing about every "it builds" claim in this file.

What had to be true before a single line compiled, none of it about the code:

| | |
|---|---|
| Zephyr **4.5.0**, not 3.7.0 | the board definition's `board.yml` carries `full_name`, which the older schema does not define, so the board was refused **by name** before anything was configured |
| **cmake 4.4.5** from pip | the distribution ships 3.22 and Zephyr 4.5 requires 3.28 |
| **Python 3.13** standalone, in a virtual environment | the distribution ships 3.10 and Zephyr 4.5 requires 3.12, stated by its own cmake as `Required is at least version "3.12"` |

Two wrong turns worth keeping, because both looked like progress:

- **3.7.0 was pinned for being old and stable**, which is not the same as
  being the version the code targets. "Pinned, not floating" is only a virtue
  when the pin matches; a 4.5 gigabyte fetch bought a tree that refused the
  board.
- **The first virtual environment failed** because the system Python has no
  `ensurepip` - that is a separate distribution package needing root. The
  standalone interpreter carries its own, which is why the second attempt
  worked without root.

### The toolchain warning, checked rather than assumed

Every unit including the kernel headers emits:

```
include/zephyr/arch/arm/bit_rev.h:38:9: warning: implicit declaration of function '__rbit'
```

The compiler is the distribution's `arm-none-eabi-gcc 10.3.1`, not Zephyr's
own `arm-zephyr-eabi`, and an implicit declaration is a prototype the compiler
invented for something it could not see. Whether that matters depends on
whether the call survives:

```
  1500 symbols read
  rbit:     absent from the symbol table
  undefined symbols in the linked image: none - fully resolved
  no object file references __rbit (1095 objects checked)
```

So it is an inline function nothing calls in this configuration: no code was
emitted and no reference survived. **The image is sound on this evidence, and
the evidence is a symbol table rather than a successful link.**

The first version of that check reported all three lines clean while its path
variable was empty, so `nm` ran on no file and each `||` fallback printed a
reassuring sentence about a command that had not executed. Written to a file
and re-run, it reads a symbol count first so an unrun check cannot look like
a clean one.

### A 13.5 gigabyte accident, recorded because the command looked right

`west sdk install -t arm-zephyr-eabi --install-dir <home>` **ignored
both arguments**. It installed every architecture, not the one named, and
placed them in the Windows home rather than the directory given - then failed
looking for `setup.sh`, because what it had fetched was the **Windows** kit:
`.exe` compilers and `setup.cmd`, useless to a build running in Linux.

```
total:       13.48 GB in 184,391 files
gnu:         10.33 GB
llvm:         2.41 GB
hosttools:    0.74 GB
```

The toolchain inside is `arm-zephyr-eabi-gcc 14.3.0`, so the download is a
real kit and not corrupt - just the wrong operating system, in the wrong
place, at nine times the intended size.

**A flag that is accepted and then ignored spends the operator's disk without
telling them.** The command printed progress and `installed` lines throughout,
so there was nothing to read as a refusal and no reason to check where the
files were going until it failed on a missing file at the end. Check what an
install actually wrote, against the arguments it was given, rather than
reading its exit status.

---

## 2026-11-29 — the 216 us is per TRANSFER, not per byte, so streaming is bounded by the frame size

The goal is faster streaming; the converter is one load, not the target. So
the question is what the 216 us of per-transfer overhead is made of and
whether it scales.

### Direct memory access is already in use

```
                                    idle    busy   per transfer
232 GICv3 Level dma-controller         0    1557       1.99
IPI1 Function call interrupts         32    1556       1.95
```

Two memory-access completion interrupts per transfer, one per channel. So the
216 us is **not** the processor moving bytes through a queue by hand, which
was the leading guess and would have been the easiest thing to fix. It is
setup, mapping and completion around a transfer that is already offloaded.

### And two cross-processor calls per transfer, which IS a co-kernel cost

1.95 function-call interprocessor interrupts per transfer, against 32 in an
idle window of the same length - measured both ways, because an interrupt
rate taken only while busy says nothing about what idle looked like.

This is a real co-kernel cost in a specific place, and it does not contradict
the entry below: the bridge's own interrupt reaches its threaded handler in
18.5 us, which is what that entry measured - that is the bridge's own
interrupt line. The memory-access completion path
is a different path, and handing out-of-band work to the in-band stage costs a
remote call per channel. The `oob arch_timer` and `proxy tick` lines in
`/proc/interrupts` are the co-kernel's own, so the machinery is visible.

**How much of the 216 us this is has NOT been measured** - two interrupts and
two remote calls, at some tens of microseconds. Recorded as a quantity with a
count and no timing.

### The consequence for streaming, which is the whole point

The overhead is charged **per transfer**. The protocol fixes every transfer at
256 bytes, of which 248 carry payload, so the overhead is paid 3900 times a
second to move 248 bytes at a time. Projected from the measured 216 us:

```
16.67 MHz (what we run)                     wire ceiling 2083 kB/s
  transfer    wire us  total us  usable B      kB/s
  256           122.9     339.0       248       732
  1024          491.5     707.6      1016      1436
  4096         1966.1    2182.2      4088      1873

25 MHz (asked 25, lands exactly on 50/2)    wire ceiling 3125 kB/s
  256            81.9     298.0       248       832
  1024          327.7     543.8      1016      1868
  4096         1310.7    1526.8      4088      2677
```

**Two levers, and they multiply:**

- **A bigger frame.** 256 to 1024 bytes is twice the rate; 4096 is 2.6 times.
  This is where the overhead goes away, because it stops being charged every
  248 bytes.
- **25 MHz instead of 20.** One number in a device tree overlay. The module
  clock is 50 MHz and the controller can only divide it, so 20 is served with
  16.67 and 25 is served exactly. Worth 41 us a transfer now and more as
  frames grow, because the wire starts to dominate.

Together: **732 kB/s today, about 2677 kB/s at 4096 bytes and 25 MHz** - 86%
of the wire, and 5.2 times the converter's top rate.

### What the frame size costs to change, and why it is not just a constant

The 256 is not a driver choice. The coprocessor arms its transfer for exactly
256 bytes - read off its own register as `TSIZE = 256` - and this project has
already learned what happens when the two sides disagree: a four-byte header
against a 256-byte transfer left the slave stalled mid-transfer with nothing
crossing in either direction. So the firmware's buffer and the driver's
`X8H7_BUF_SIZE` have to change **together**, and the pairing is the thing that
makes the link work at all.

Both are now reachable: the firmware builds here, matches the running
revision, and flashes with no Linux downtime.

### The assumption in that table, and how to test it

**The projection assumes the 216 us does not grow with the frame**, which is
true of descriptor setup and completion and NOT true of the cache maintenance
inside the mapping - that scales with the bytes touched, 64 cache lines for
4096 bytes against 4 for 256. So the large-frame figures are an upper bound
rather than a measurement.

It cannot be tested from this side: every transfer on this link is 256 bytes
by construction, so there is no size to sweep until the firmware changes. The
honest order is to change both sides, then measure the same four intervals
again, rather than to trust the table.

---

## 2026-11-29 — the hole is found: the bus controller driver costs 216 us on top of the wire, on every transfer

Measured from inside the driver, with no kernel tracing and nothing printed.
Modules rebuilt with patch 0007, `x8h7_drv.ko` `754e2e3f601e4034`; the other
eight unchanged.

### The question, and why the earlier instruments could not answer it

A bridged analog read costs about 982 us. Subtracting the wire time for two
256-byte transfers, the coprocessor's handler and three thread wakeups left
roughly 570 us unaccounted for, and every instrument that could attribute it
had been unavailable: the kernel's tracepoints need `CONFIG_FTRACE`, which
this kernel lacks; dynamic debug is compiled in but the bus core has no debug
call on the transfer path; and the driver's own packet dump costs more than
the interval it would measure.

`CONFIG_MODULE_SIG` is not set on this kernel, so a module built here loads -
and this driver is ours. Four `ktime` intervals, summed into read-only module
parameters, read as a difference across 400 reads.

### The measurement

```
400 reads over 0.41 s   p50 982.3 us   cadence 987 /s
transfers in that time: 800  (2.00 per read)
interrupts from the coprocessor: 400  (1.00 per read)

one transfer (spi_sync)   n 800   mean  339.0 us   2.00 per read ->  678.0 us
coprocessor turnaround    n 400   mean  553.9 us   1.00 per read ->  553.9 us
interrupt to thread       n 400   mean   18.5 us   1.00 per read ->   18.5 us
thread to transfer        n 400   mean    1.0 us   1.00 per read ->    1.0 us
```

### The answer

```
one read                        982.3 us
  two transfers                 678.0 us   69% of the read
    of which wire               245.8 us
    of which the DRIVER         432.2 us
  interrupt to thread            18.5 us
  thread to transfer              1.0 us
  turnaround, by subtraction    284.8 us
```

**One 256-byte transfer costs 339.0 us where the wire needs 122.9 us at the
16.67 MHz the divider produces. The controller driver adds 216.1 us to every
transfer** - and there are two per read, so **432 us of the missing 570 us
was inside the transfers all along.** It was invisible because I kept
crediting them with wire time only, which is a figure from a datasheet rather
than a measurement.

The fastest transfer seen was 310.1 us, so this is not an occasional stall:
the floor is 2.5 times the wire time.

### What this exonerates, with numbers

**The co-kernel, finally and properly.** Interrupt to threaded handler is
**18.5 us** and threaded handler to transfer is **1.0 us** - about 20 us of
Linux in a 982 us read. Every form of "the real-time kernel is slow" that was
proposed today is wrong by more than an order of magnitude, and this is the
measurement that settles it rather than another argument.

**The coprocessor** is 285 us by subtraction, which is its handler plus
raising its line - consistent with the 32 us of handler measured separately
and a few hundred microseconds of firmware round trip.

### The number the acquisition design actually needs

The per-transfer cost is the streaming figure, because streaming is one
transfer per payload with no request and no wait:

```
1/339.0 us = 2950 transfers a second
2950 x 248 bytes of payload = 732 kB/s
the converter's top rate      512 kB/s
```

**So the link carries the converter's top rate with about 43% to spare**, and
that is now a measured per-transfer cost rather than a figure derived from a
round trip. The earlier 518 kB/s estimate came from dividing the round-trip
cadence, which charges streaming for a reply it never waits for.

### Where the headroom is, if more is ever wanted

The 216 us the driver adds per transfer, against 123 us of wire. The
controller has direct memory access channels declared in its device tree
(`dma-names = "rxtx"`), so an overhead more than one and a half times the
wire time is worth a look: halving it would take the link from 2950 to about
4400 transfers a second. Not needed for the converter, and the first place to
look if a second one is ever added.

### What the instrument got wrong, and it is in the counter not the conclusion

The turnaround accumulator reads 553.9 us where subtraction gives 284.8 us.
It measures from the end of the last completed transfer to the coprocessor's
interrupt, and the assumption that the last completed transfer is always the
request is not safe - when the interrupt arrives while the request transfer
is still in flight, the interval is measured from the previous read's reply
instead and spans a whole read. So that one figure is an over-count of about
two, and the budget is closed by subtraction rather than by it.

The three other intervals are measured between events that cannot reorder,
and the two counted quantities - 2.00 transfers and 1.00 interrupt per read -
agree with the bus core's own statistics and with `/proc/interrupts`.

**A first run also reported the turnaround as 16.5 ms**, because the counter
has no reset and its first sample was the 6.4-second idle gap since the
previous session. Fixed by warming the link before taking the opening
snapshot; the lifetime maximum is now labeled as such rather than printed
beside a run mean.

---

## 2026-11-29 — tracing built into the kernel, and the bank revert earns its keep on a kernel that will not boot

### The metric was wrong, and the correction matters more than the measurement

Put plainly by the hardware owner: **the bridged analog read is a latency
probe, not the acquisition workload.** It is a request and a reply - two
transfers of 256 bytes - carrying a two-byte sample. Streaming is a different
shape: the coprocessor pushes a full 248-byte payload, one transfer, no
request.

So the fixed 256-byte transfer is not a cost to attack. It is what makes
streaming efficient, and "512 bytes to carry two" was measuring a test
pattern. **The streaming figures are cost per transfer and transfers per
second back to back**, and `linkbench.py` measures neither. That is what the
tracepoints are for, and the earlier advice to "attack bytes per read" is
withdrawn.

### Tracing is in the kernel now

`CONFIG_FTRACE` was not set and cannot be turned on at runtime, so it had to
be built in. The mechanism is a config fragment named in `SRC_URI`, beside
the vendor's own:

```
SRC_URI:append:portenta-x8 = " \
  file://portenta-x8-xeno4.scc \
  file://portenta-x8.cfg \
  file://portenta-x8-tracing.cfg \
  ...
```

The fragment is tracked at `kernel/tracing/portenta-x8-tracing.cfg`, so what
this project turned on is one file and one line.

### The first kernel does not boot, and the boot trail says so exactly

It carried function and function-graph tracing as well as the tracepoints.
29196800 bytes, deployed, staged on the running bank as `/boot/Image-trace`
with only `k_path` changed. It came back on the OLD kernel.

The loader's console is on a pin this carrier does not bring out, so the
loader was made to write its own environment instead - the same channel this
project used once before, when a token appended to a stored value reached
`/proc/cmdline`. Three instruments, each narrowing:

```
kloaded = 15ce200        the load that preceded the successful boot read
                         22864384 bytes - the OLD kernel, so k_path had
                         already been put back before the kernel was loaded

dbg_bc  = 3:3:1          bc_count saw bootcount 3 against a limit of 3 on a
dbg_rev = yes            boot armed with 0, so bc_revert fired correctly

dbg_trail = ,0@1bd8200,1@1bd8200,2@1bd8200,3@15ce200
```

The trail is the answer. Each entry is the boot count on entry and the size
the load then reported:

| attempt | count | loaded | outcome |
|---|---|---|---|
| 1 | 0 | 0x1bd8200 = 29196800 | the trial kernel, `booti` did not take |
| 2 | 1 | 29196800 | again |
| 3 | 2 | 29196800 | again |
| 4 | 3 | 0x15ce200 = 22864384 | count exceeded the limit, reverted, booted |

**So the kernel loads in full, three times, and does not start.** Not a
missing file, not a size limit, not the bank logic.

### The bank revert worked, on a real bad kernel, for the first time

Worth its own heading because it is the property the whole staging plan rests
on and it had only ever been exercised with kernels that worked:

- **Four attempts inside ONE power-on.** The loader retries `bootcmd` by
  itself, so the count reached the limit and the fallback happened without
  anybody touching the board.
- **No bench visit, no cable, no switch.** The board was answering again 35
  seconds after the reboot command.
- **Only `k_path` had been changed**, because the board already boots a
  per-bank kernel and `k_path_good` already pointed at the working one. An
  earlier draft of the staging script set `k_path_good` to empty to fall back
  to the shared partition's kernel, which would have replaced a known-good
  fallback with a less-tested one for no reason.

### Why it does not boot, and the trade that caused it

Function tracing instruments every function, including the interrupt pipeline
that a co-kernel replaces - and this kernel carries one. That risk was named
in the fragment's own comment before the build and the options were included
anyway, to avoid needing a second kernel build. It caused one.

The fragment is now tracepoints only, which is all the measurement needs:

```
CONFIG_FTRACE=y
CONFIG_ENABLE_DEFAULT_TRACERS=y
# CONFIG_FUNCTION_TRACER is not set
# CONFIG_FUNCTION_GRAPH_TRACER is not set
# CONFIG_DYNAMIC_FTRACE is not set
```

### Deleting a line from a kernel config fragment does not turn the option off

Worth its own heading because it cost a second build and would have cost a
third. The three function-tracing options were simply **removed** from the
fragment, which looked like the obvious way to disable them. The rebuild's
merged configuration came back with:

```
CONFIG_TRACING=y
CONFIG_FTRACE=y
CONFIG_FUNCTION_TRACER=y
CONFIG_FUNCTION_GRAPH_TRACER=y
CONFIG_DYNAMIC_FTRACE=y
```

Unchanged. Fragments are merged onto a `.config` that persists between
builds, so removing a line stops *setting* the option and leaves whatever it
was last set to. **Turning one off means writing `# CONFIG_X is not set`.**

**And the build script's own check passed it.** It tested only that
`CONFIG_FTRACE=y` was present, so it reported success on a configuration
that still contained the option known to stop the kernel booting. A check
that looks only for what should be there will pass a configuration that also
contains what should not. It now asserts both directions and refuses.

That is three checks in one session that could not fail - the absent `build
dir`, this one, and the `--check-env` guard in the firmware script that read
its own assignment. The common shape: **a check written from the same
assumption as the thing it checks.**

The removed options are recorded in the fragment with this evidence beside
them, so the next person to want function-level detail knows it is a separate
experiment with its own trial boot rather than something to carry along.

### Two self-inflicted faults from this session, both worth not repeating

- **A shell script was edited while it was running.** Bash reads a script
  incrementally rather than loading it whole, so an in-place edit shifts the
  byte offsets under the running interpreter: it died complaining of an
  unexpected end of file while looking for a matching quote. The `bitbake`
  it had already started
  survived and finished, so the kernel was built and the failure was only in
  the reporting - which is luck, not design. Never edit a running script.
- **A check that could not fail, again.** The build script looked for the
  merged configuration at a guessed path, printed `build dir: NOT FOUND`, and
  carried straight on to an hour of compiling. The whole point of the step
  was to refuse before spending that time. It now finds the file by searching
  and exits if it cannot.

---

## 2026-11-29 — the "731 microsecond wait" is mostly not a wait, and today's clock figure was wrong

Asked directly why the gap is there. Three candidate causes were eliminated by
measurement and the remainder turns out to be the transfers themselves.

### First, a correction I introduced today: the bus runs at 16.67 MHz

Every figure below from today used 20 MHz, taken from `spi-max-frequency`.
**This hardware cannot produce 20 MHz**, and this file said so on 2026-11-24 —
in an entry prompted by the same objection, headed "the requested rate is not
achievable". Read again today:

```
ecspi3            50000000
ecspi3_root_clk   50000000

n   SCLK
1   50000000
2   25000000
3   16666667   <- largest at or below 20 MHz
4   12500000
5   10000000
```

The module clock is 50 MHz and the controller divides it, so the serial clock
is **16.67 MHz**, and `spi-max-frequency = 20000000` is a ceiling it rounds
down from. I read the property and treated it as a rate, which is the exact
mistake that entry exists to prevent.

```
                     as written today    corrected
256 bytes on the wire     102.4 us        122.9 us
two transfers             204.8 us        245.8 us
the ceiling              2500 kB/s       2083 kB/s
share of the wire in use     21%             26%
```

### The budget, with each part measured rather than apportioned

```
measured round trip                                     935.8 us
  wire, 2 transfers of 256 bytes at 16.67 MHz           245.8 us
  the coprocessor's handler                              ~32 us
  three in-band thread wakeups                           ~89 us
  ----------------------------------------------------------------
  accounted                                             ~367 us
  not yet accounted                                     ~569 us
```

**The coprocessor's handler is ~32 us**, and that is measured rather than
assumed. The same Linux path serves every peripheral — same send, same
interrupt, same threaded handler, same wait — so handlers of very different
weight isolate the firmware's contribution:

```
firmware version   p50  951.7 us   handler returns a string out of flash
chip identifier    p50  961.9 us
analog channel     p50  983.8 us   handler runs ConfigChannel/Start/Poll/Get/Stop
                        ^ 32.1 us apart
```

All three: **1.00 interrupt and 2.00 transfers per operation**, counted from
`/proc/interrupts` and the serial-peripheral core's own statistics. So the flow
read out of the driver is confirmed: `x8h7_pkt_send_sync` performs transfer 1,
the coprocessor raises its request line, and `x8h7_threaded_isr` performs
transfer 2, which is what carries the answer.

**Three thread wakeups cost ~89 us.** The path needs three in-band handoffs —
two `spi_sync` submissions to the controller's `spi2` worker thread, which
exists and was found in the process list, plus one threaded-interrupt wakeup.
Priced with a pipe round trip between two processes, which touches no hardware:

```
min 46.7 us   p50 59.1 us   p90 59.6 us    so about 29.6 us per wakeup
```

### What was eliminated, and the co-kernel twice

- **Power management.** There is no frequency driver on this kernel at all,
  and the deep idle state `cpu-pd-wait` has a usage count of **zero** — never
  entered. Pinning what could be pinned moved 935.8 us to 936.0 us.
- **The coprocessor's firmware.** ~32 us of 936, above.
- **The co-kernel, in both the forms I proposed it.** First as "a real-time
  kernel is slower", which was unfounded. Then, more precisely, as "in-band
  wakeups are deferred behind the out-of-band stage and this path needs
  three" — which is a real mechanism and is still not the answer: at ~30 us a
  wakeup, three is 89 us of 936.

### What the remainder almost certainly is, and this file already measured it

The transfers themselves cost far more than their wire time. From the
2026-11-24 frequency sweep, on the factory image at 10 MHz:

```
about 1.79 us per byte, or 4.5 Mbit/s effective,
with a fixed cost near 40 us per transfer
```

10 MHz allows 0.8 us per byte. The driver delivered 1.79 — **under half the
nominal clock** — plus a fixed cost per transfer. Carry that ratio to
16.67 MHz and 512 bytes costs around 550 us rather than 245.8, which together
with 80 us of fixed cost, the handler and the wakeups closes most of the 936.

**So "a 731 us wait between the two transfers" was the wrong picture.** Very
little of it is waiting. It is the i.MX controller driver moving 512 bytes at
roughly half the rate the clock allows, and the figure to attack is bytes per
read, not latency.

Not called settled: the ratio comes from a different driver and a different
protocol on a different image, so it is the right order rather than a
measurement of this stack. Settling it needs per-transfer timing, which means
`CONFIG_FTRACE` and a kernel rebuild.

---

## 2026-11-29 — WITHDRAWN: there is no "factor of 2.3 regression". The two images run different protocols.

Challenged by the hardware owner, who did not believe the vendor stack could
be faster and did not believe a real-time kernel would explain it. **Both
doubts were right**, and the comparison the claim rested on does not survive
being checked.

### The arithmetic contains a contradiction, and that was the tell

```
vendor, 2026-11-23, 10 MHz   p50 302.5 us
ours,   2026-11-29, 20 MHz   p50 913.8 us
```

Two fixed 256-byte transfers at 10 MHz need **409.6 us** of wire time. The
vendor's whole round trip was 302.5 us. **A round trip on that image therefore
cannot have moved 512 bytes**, so it was not doing the same work, and the
ratio between the two numbers measures nothing.

### What a read on our stack actually is, counted rather than assumed

The kernel's serial-peripheral core keeps its own statistics per controller,
so this needs no driver change:

```
2.00 transfers per read       256 bytes per transfer
```

So 204.8 us of the 935.8 us is wire time at 20 MHz and about 731 us is not.

### The two images run different protocols, and that is the whole answer

| | vendor image, 11-23 | ours, 11-29 |
|---|---|---|
| coprocessor firmware | `0.0.2-next-0980463-20221013` | `0.0.5-next-53df799-20250314:072359` |
| exchange shape | two phases: a 4-byte header, then a payload sized to the data | one fixed 256-byte transfer |
| link clock | 10 MHz | 20 MHz |
| bytes per round trip | tens | 512 |

A two-phase round trip of, say, two 4-byte headers and two 16-byte payloads is
40 bytes - **32 us** of wire at 10 MHz, leaving about 270 us of overhead
against our 731 us. So our per-exchange overhead is larger, by something like
2.7 times rather than 8, and the headline figure was never about speed at all:

```
bytes moved per second on the wire
  ours    2090 transfers  x 256 bytes  =  535 kB/s
  vendor  2380 round trips x ~40 bytes =   95 kB/s
```

**The vendor stack was not moving data faster. It was moving far less data per
exchange**, and a round trip that carries 40 bytes finishes sooner than one
that carries 512. Counted the way the acquisition design actually cares about,
ours is some five times ahead.

### And the real-time kernel was a bad hypothesis, now partly eliminated

Listing it as a leading candidate was unfounded. What has since been measured:

```
scaling_governor              <absent>   - there is no frequency driver at all
state0  WFI          latency     1 us   usage 148082
state1  cpu-pd-wait  latency  1700 us   usage      0   <- never once entered
```

And pinning what could be pinned changed nothing:

```
as found                p50  935.8 us   cadence 1032.6 /s
pinned, deep idle off   p50  936.0 us   cadence 1023.2 /s
```

**So power management is not the cause**, and the deep idle state the
hypothesis needed has never been entered in the life of this boot. The
co-kernel's deferral of ordinary interrupt delivery remains a real mechanism
and is not evidence for anything; it was listed as a candidate because it was
available, not because anything pointed at it.

### What the capacity figures become

The earlier entry divided by round trips and got 259 kB/s, which is correct
**for a request-reply pattern** - one payload arrives per round trip. Streaming
does not work that way: the coprocessor pushes, so every transfer can carry a
full payload.

```
transfers a second, measured              2090
usable payload in a transfer               248 bytes
so a streaming floor of                    518 kB/s
the converter's top rate                   512 kB/s
request-reply, for comparison              259 kB/s
the wire ceiling at 20 MHz                2500 kB/s, so 21% in use
```

**That floor already meets the converter's top rate**, and it is a floor
rather than a ceiling: the 2090 transfers a second were achieved with a 731 us
wait in the middle of every pair, which a streaming pattern does not have.
Stage 1's verdict changes from "the top rate is not reachable" to "the top
rate is met by the slowest regime measured, and the streaming measurement
should beat it."

### What is still unattributed, and what it would take

About 731 us per read, between the two transfers. That is where the
coprocessor notices the request, runs its handler, queues the answer and asks
for another transfer - none of it Linux and none of it the wire.

Two instruments were tried and neither is available here:

- **A write-only operation**, to price one transfer without a turnaround. The
  clock's set is exactly that and the board's python is a trimmed build with
  no `fcntl`, so the call cannot be made from a script there. The only other
  write paths on the bridge drive carrier pins with hardware attached.
- **The kernel's tracepoints**, which would timestamp both transfers and give
  the gap by subtraction. `# CONFIG_FTRACE is not set`, so it cannot be turned
  on at runtime and needs a kernel rebuild.

So the split is left open rather than guessed at, and the number that matters
for the design - bytes a second - does not depend on it.

---

## 2026-11-29 — the running coprocessor firmware IS the local source, matched field by field

The caveat the entry below ends on, closed. Every reading of that source now
stands.

### The version string decomposes exactly, and the Makefile says how

```
running:  0.0.5-next-53df799-20250314:072359
```

From the firmware's own Makefile:

```make
TAG_COMMIT := $(shell git rev-list --abbrev-commit --tags --max-count=1)
TAG        := $(shell git describe --abbrev=0 --tags ${TAG_COMMIT})
COMMIT     := $(shell git rev-parse --short HEAD)
DATE       := $(shell git log -1 --format=%cd --date=format:"%Y%m%d:%H%M%S")
VERSION    := $(TAG:v%=%)
ifneq ($(COMMIT), $(TAG_COMMIT))
    VERSION := $(VERSION)-next-$(COMMIT)-$(DATE)
endif
ifneq ($(shell git status --porcelain),)
    VERSION := $(VERSION)-dirty
endif
```

Each field checked against the local checkout:

| field | means | checked |
|---|---|---|
| `0.0.5` | newest tag in the repository | tags are `0.0.3`, `0.0.4`, `0.0.5`; `0.0.5` is `f9f0ec1` |
| `53df799` | the revision built | exists here: "Merge pull request #60 from arduino/fix-buf-overflow", and exactly one commit after `0.0.5` |
| `20250314:072359` | commit date of that revision | `git log -1 53df799` gives 2025-03-14 07:23:59 +0100 |
| no `-dirty` | the checkout was clean | the suffix is appended when `git status --porcelain` is non-empty, and it is absent |

### And the code that matters is identical

`53df799` is an ancestor of the local `HEAD` (`efe0c1a`). What differs between
them:

```
.github/workflows/smoke-test.yml  |  2 +-
.github/workflows/spell-check.yml |  2 +-
.github/workflows/sync-labels.yml | 10 +++++-----
3 files changed, 7 insertions(+), 7 deletions(-)
```

Three continuous-integration workflow files and nothing else. Asked
specifically about the clock - `src/rtc.c`, `include/rtc.h`,
`src/rtc_handler.c`, `src/main.c`, `include/opcodes.h` - the diff is empty.

### Read out of flash, not asked of the firmware

`/sys/kernel/x8h7_firmware/version` is the firmware reporting on itself. The
same bytes read over the debug port at `0x08040000`, where the linker puts
`.fw_version_section` and where the vendor's own update script looks:

```
0x08040000: 30 2e 30 2e 35 2d 6e 65 78 74 2d 35 33 64 66 37 39 39 2d 32 30 32 35 30 33 31 34 3a 30 37 32 33
0x08040020: 35 39 00 00 ...
```

Which decodes to `0.0.5-next-53df799-20250314:072359` - identical to what the
link reports. So the match does not depend on the firmware telling the truth
about itself.

### `git describe` and the Makefile disagree about the version, and both are right

`git describe --always` in that tree says `0.0.3-138-gefe0c1a`, which looked
like a contradiction of `0.0.5`. It is not: `git describe` without `--tags`
considers only annotated tags, and `0.0.4` and `0.0.5` are lightweight. The
Makefile passes `--tags` and also picks the newest tag by date rather than the
nearest ancestor. Worth writing down because the next person to check a
version here will run `git describe` first and get a number that disagrees.

### Every firmware build here has been naming its output after this machine

Found while clearing that checkout, and it is a defect rather than untidiness.

```
Makefile:14   NAME ?= STM32H747AII6_CM7
NAME in the environment: [the build machine's hostname]
```

**The build runs under the Windows Subsystem for Linux, which puts the Windows
machine name into `NAME` for every shell it starts**, and `?=` yields to an
environment value. So the artifacts were `<machine>.bin`, `<machine>.elf` and
`<machine>.hex` rather than `STM32H747AII6_CM7.*`.

Two consequences, and the second is the one that costs something:

- **The machine name travels.** A build log, a flashing command or a
  documented path quoting that filename carries the hostname into wherever it
  is written, which this bench's rules exist to prevent.
- **A flashing step looking for the intended name finds nothing.** It would
  either fail for a reason that looks unrelated, or pick up an older file and
  flash that, reporting success.

Cured by passing `NAME=STM32H747AII6_CM7` on the make line rather than
relying on the default. Verified: `make -n NAME=STM32H747AII6_CM7` produces
`STM32H747AII6_CM7.bin`, `.elf` and `.hex`. The three machine-named files are
removed and that checkout is clean.

---

## 2026-11-29 — the coprocessor's clock is set and correct, and there was never a stale payload

`rtc1` now reads the right time and keeps it across a reboot. The route is the
debug port, not the bridge, and the reason is the useful part.

```
before   coprocessor clock: 2000-01-15 15:16:22   (advancing one second per second)
after    coprocessor clock: 2026-11-29 13:49:01
         system clock:      2026-11-29 13:49:03

across a reboot
         coprocessor clock: 2026-11-29 13:50:21
         system clock:      2026-11-29 13:50:25   uptime 19 s
```

### RETRACTION: the clock was not storing a stale payload

The entry of 2026-11-29 below says the coprocessor's clock "faithfully stored
a stale payload" and that the arithmetic from the registers identified which
payload. **That was wrong, and the reasoning that produced it was reading
binary values as if they were a corruption pattern.**

The packet dump that patch 0005 made switchable - used here for the first
time for what it was kept for - shows the reply is always:

```
to the coprocessor    opcode  1  size  7  22 16 0B 04 02 1A 03
from the coprocessor  opcode  2  size  7  11 0F 0F 0F 00 00 00
```

Three consecutive `0F` bytes look like a fill pattern. They are not. `0x0F` is
15, and the fields are {sec, min, hour, mday, mon, year, wday}, so the reply
says 15 minutes, 15 hours, day 15 - which is exactly what the hardware holds,
confirmed independently over the debug port:

```
TR  0x00151622   hours 15 min 16 sec 22, packed decimal
DR  0x00000115   year 00, weekday 0, month 01, date 15
```

**So the read path is correct and the bridge reports the hardware faithfully.**
There is no substitution anywhere, and the firmware instrumentation that
`NEXT.md` wanted in order to find the substitution point was for a defect that
does not exist.

### What the registers actually said, and it is the whole diagnosis

```
ISR      0x00000027   bit 4 INITS CLEAR - the calendar has NEVER been initialized
BDCR     0x00008107   LSEON 1, LSERDY 1, LSEBYP 1, RTCSEL = LSE, RTCEN 1
PWR_CR1  0xf000c100   DBP 1 - the backup domain is writable
PRER     0x007f00ff   the prescalers the firmware configures
CR       0x00000000   24-hour format, outputs disabled
```

Every precondition for a set was already satisfied - oscillator on, ready and
selected, peripheral clocked, backup domain unlocked, prescalers right - and
`INITS` clear says no set had ever landed. The calendar was simply counting
from its own reset state, which is why it read 2000-01-15: about fifteen and a
half days of elapsed time since the part was first powered, in a domain a
reboot does not clear.

### The request is correct on the wire, and the firmware source is correct

Both checked rather than assumed, because the fault had to be somewhere:

- **The wire.** `SET_DATE` is `0x01` in the driver and `0x01` in the
  firmware's `opcodes.h`, and the handler dispatches `0x01` to the setter. The
  payload sent for 2026-03-04 11:22:33 was `22 16 0B 04 02 1A 03` - seconds
  34, minutes 22, hour 11, day 4, month 2 counting from zero, year 26, weekday
  3. Every field in range, including the weekday patch 0004 fixed.
- **The firmware.** Its `struct rtc_time` is seven `uint8_t` in the order
  {sec, min, hour, mday, mon, year, wday} - byte for byte what the driver
  sends - and `rtc_set_date` converts the month to the library's 1-to-12 base
  correctly.
- **Two different values were sent and neither landed.** The calendar did not
  move for either.

### Writing the registers directly works first time

```
--- before: TR DR CR ISR ---
0x58004000: 00151815 00000115 00000000 00000027
--- ISR in init mode, bit 6 INITF must be set ---
0x5800400c: 000000c7
--- after: TR DR CR ISR ---
0x58004000: 00134901 0026f129 00000000 00000037
```

`INITF` sets, so **init mode can be entered**; the registers take the value;
and `ISR` goes from `0x27` to `0x37`, which is `INITS` set - the calendar is
initialized for the first time in its life. The bridge then reported
2026-11-29 13:49:01 against a system clock of 13:49:03.

**So the hardware, the driver and the wire format are all willing.** The fault
is in the firmware's own set path and nowhere else, which is a far smaller
place to look than "somewhere between Linux and the chip".

### What this is and is not

- **It is a clock that is right.** The calendar lives in the backup domain, so
  the value survived a reboot and would survive a coprocessor reset. Verified
  across a reboot above.
- **It is not a fixed firmware.** `hwclock -w` still will not take. Anything
  that re-sets the clock has to go through the debug port until the firmware
  is fixed.
- **About a second or two of error** is the debug port's latency - the time is
  read before the sequence starts and lands a moment later. For a calendar
  that is immaterial.
- **Nothing was flashed** and the firmware kept running throughout: the link
  answered the version attribute and the analog channel read 5736 immediately
  afterwards.

### Command

`tools/x8rtc_swd_board.sh`, run on the board as root - `set` to write the
calendar from the board's own clock, no argument to read the registers. It is
tracked because it is the only way that works, and because the register
addresses and the unlock sequence are the kind of thing that gets re-derived
wrongly.

---

## 2026-11-29 — a memory-backed persistent store cannot work on this part: a reset does not keep DRAM

**The answer is no, and it is a useful no.** `pstore` with a `ramoops` region
was the item "that unblocks the most" in `NEXT.md`. It is now built, installed,
registered by the kernel, and shown not to do the one thing it was wanted for.

### What was built

A device tree overlay rather than a command-line carve or a replacement device
tree, and the reasons are measurements rather than preferences.

**Not a `mem=` carve at the top of memory.** The loader relocates itself to the
top of the memory the device tree declares, and its own configuration here is

```
CONFIG_SYS_MALLOC_LEN=0x8000000      128 MiB of heap
CONFIG_STACK_SIZE=0x1000000           16 MiB of stack
CONFIG_SYS_LOAD_ADDR=0x40400000
```

so a region carved off the top sits inside the loader's footprint. Clearing it
would have cost about 160 MiB of the 2 GiB.

**Not a replacement device tree on the boot partition**, because both banks
load it and this board has no local console to recover a bad one through.

**An overlay**, because the stock boot script applies them as
`${ovlload} ... && fdt apply` - an overlay that fails to load is skipped and
the boot continues - and because the file lives in the bank's own filesystem,
so the two banks can differ. `tools/x8pstore.py` builds it with the `dtc`
already on the board, installs it, and reverts.

It worked as a region:

```
[    0.367315] printk: console [ramoops-1] enabled
[    0.371101] pstore: Registered ramoops as persistent store backend
[    0.377074] ramoops: using 0x100000@0xb0000000, ecc: 0
[    1.453920] pstore: Using crash dump compression: deflate
/dev/pmsg0 present
```

### And it kept nothing across a reset, at two addresses

```
0x50000000   marker written to /dev/pmsg0, reboot, pstore entries: 0
0xb0000000   marker written to /dev/pmsg0, reboot, pstore entries: 0
```

Not the marker, and **not the console zone either**, which the kernel writes
continuously while the board runs. Zero entries of any kind. The two addresses
are 1.5 GiB apart, one 256 MiB above the base of memory and one 224 MiB below
the top, so this is not a collision with the loader, with the kernel load
address, or with the secure firmware.

**So the DRAM does not survive a reset on this part.** A reset re-runs the boot
ROM and the first-stage loader, which re-initializes LPDDR4 from scratch rather
than bringing it out of self-refresh, and the contents go with it. Nothing in
memory can be a persistent store here, at any address, with any zone layout.

### What was eliminated along the way, so it is not re-tried

- **Error correction was not the cause.** The first build used `ecc-size =
  <16>` and logged `ramoops: uncorrectable error in header` eight times, once
  per zone, on every boot - which is correct on a first boot and should not
  recur once ramoops has written the zones itself. That made the correction
  code the leading suspect. Rebuilt with `ecc-size = <0>`: the messages
  stopped and **nothing else changed**. The suspicion was reasonable and
  wrong.
- **The direct test could not be run.** Writing a pattern to the physical
  address and reading it back after a reset would settle it in one step;
  `/dev/mem` refuses a reserved region here, so that route proves nothing
  either way and the two-address comparison stands in for it.
- **A panic was NOT tried.** It goes through the same reset path, and the cost
  of being wrong is a board that hangs where nobody can reach the power. The
  remaining doubt is recorded in `NEXT.md` rather than resolved.

### What to do instead, which is simpler than what was attempted

The motivating case was the light sleep state resetting the board and
destroying the evidence. That does not need a crash dump: it needs an intention
written down before the risky operation. A marker written to a file and flushed
to flash survives a reset by being on flash, and the first attempt at this
failed only because it wrote to `/var/log`, which is a temporary filesystem
here. `CONFIG_PSTORE_BLK is not set`, so pstore's own block backend would need
a kernel rebuild.

### What was left on the board

Nothing. The loader environment is back to its sixteen overlays, with
`carrier_custom` deleted rather than emptied - `bootcmd_ovl_auto_detect` tests
`env exist`, so an empty value would still read as set. Verified after a
reboot: the bridge link's flow-control property present, nine bridge modules,
the wireless interface up, no ramoops node.

### A defect in `x8bank.py` that this found, and it was one reboot from mattering

`Board.setenv` built `fw_setenv -c <cfg> <name> <value>` with the value
**unquoted**. This `fw_setenv` then receives one argument per word and stores
the first alone, exiting 0 with nothing on stderr.

Every variable the tool had ever written was a single word - a partition
number, a device number, a path - so it never showed. The first multi-word
value was the loader's sixteen-name overlay list, and it came back as:

```
overlays = 'ov_som_lbee5kl1dx'
```

That is a board which boots with no bridge link, no wireless and no carrier
peripherals, and nothing reporting a failure. It was caught because the caller
read the value back and compared it, and repaired before any reboot. Fixed by
quoting, with the whole list rewritten and verified byte for byte.

---

## 2026-11-29 — a timed-out analog read is now an error, proved by holding the coprocessor in reset

Modules rebuilt with patch 0006. Only the two intended modules changed, which
is the signature worth checking before anything is installed:

```
x8h7_adc.ko  aa8dbb2eda134a52 -> b2c6e080f20274ea
x8h7_pwm.ko  d8ef557f1cb01a45 -> c20c584ed1238b6c
x8h7_drv.ko  0f388fa95cc815d1    unchanged, and the other six likewise
```

### The failure path, made to run on purpose

Two attempts tried to reproduce the wedge with the per-transfer dump, because
that had wedged the link once. **600 exchanges with the dump on did not
reproduce it**, so that is not an instrument. The coprocessor's own reset line
is: hold `GPIO1_IO10` low and the part cannot answer anything, release it and
it comes back, and nothing is flashed.

```
== 1. healthy ==
     1225.1 us  value 5413
      997.6 us  value 5380
      919.8 us  value 5389

== 2. holding the coprocessor in reset ==
   110663.5 us  ERROR errno 110  (ETIMEDOUT)
   111961.4 us  ERROR errno 110  (ETIMEDOUT)
   111917.8 us  ERROR errno 110  (ETIMEDOUT)
   111978.1 us  ERROR errno 110  (ETIMEDOUT)
  reset line released

== 3. after release ==
  x8h7-resync: link already up, firmware 0.0.5-next-53df799-...; no reset needed
     1210.7 us  value 5330
      979.9 us  value 5569
      995.0 us  value 5627
```

**Both sides are measured, on different occasions.** With the previous module,
the same condition produced `read 1: -110` five times over, each one a
successful read as far as the reading program was concerned. With this one,
four of four raise `errno 110` and none returns a number.

The reset line is released in a `finally`, so a failure in the script cannot
leave the coprocessor held down - which would look exactly like the wedge this
test exists to be distinct from.

### Also in the patch, and deliberately not in it

- **Stale replies are dropped before asking**, per channel. A reply arriving
  after its request gave up left that channel's counter at 1, so the next read
  returned at once with the previous sample and called it current.
- **The pulse peripheral did NOT have the -110 defect.** `x8h7_pwm_capture`
  already returns `-ETIMEDOUT` and the framework propagates it. It had a
  different one of the same family: the two fields the reply handler writes
  were zeroed *after* the request went out, so a reply arriving in that window
  was overwritten and 0 duty over 0 period returned as a successful capture.
  The zeroing is removed rather than moved ahead of the send - the request
  carries that same structure as its payload, so zeroing first would change
  what is asked, and nothing on this bench can exercise pulse capture.
- **The opcode check is still absent from both**, and still deliberately. Not
  checking an opcode makes a stale reply harmless; not checking the error
  value made a missing reply invisible. Different defects, and only the second
  was costing anything.

### The series is now in this repository, which it had never been

All six patches and the recipe lived in the vendor layer's working tree on one
machine - no commit, no backup - and that layer is a `repo`-managed checkout a
sync would have discarded. They are in `kernel/x8h7/` now, GPL-2.0-or-later
because the source they patch is, with `kernel/install_x8h7_patches.py` to put
them back and check them:

```
  same, and built               7fab88f5396ccda8  0001-validate-the-received-header.patch
  same, and built               b1a318ec79188a84  0002-match-a-reply-to-the-request-that-asked-for-it.patch
  same, and built               44cac08d257694d5  0003-let-the-coprocessor-wake-the-application-processor.patch
  same, and built               9a785ea08211e430  0004-stop-the-clock-and-expander-reporting-stale-data.patch
  same, and built               68368c02b634717b  0005-make-the-per-transfer-dump-switchable-at-runtime.patch
  same, and built               35cb6992f416cd86  0006-stop-reporting-a-failed-read-as-a-reading.patch

the build tree holds exactly this series, in this order
```

It prints a line per patch including the ones that are fine, because those
lines are what show the file was compared at all. It refuses a layer it cannot
find (exit 1, shown), and refuses a gap in the numbering - a dropped patch
means the ones after it were generated against a tree that included it.

Eleven `.bak-*` files this project had left in that layer are gone, each
checked against `git ls-files` first rather than matched on the name. The layer
is down to four intentional modifications and one new directory, every one of
them reproducible from a script in `kernel/`.

---

## 2026-11-29 — the dump is switchable, Stage 1 has a number, and the link wedged after a dump-on run

Image `c342f1811d7386f5` on `/dev/mmcblk2p3`, bridge modules rebuilt with a
fifth patch, `x8h7_drv.ko` `0f388fa95cc815d1`. Coprocessor firmware
`0.0.5-next-53df799-20250314:072359`.

### Where the debug flag is set, which the entry below says is not established

It is set in the build configuration, and it has a comment there explaining
itself:

```
EXTRA_OEMAKE:append:pn-x8h7 = " CFLAGS_MODULE=-DDEBUG"
```

**`kernel/README.md` has recorded that line since 2026-11-24**, twice. The
search that failed looked in the recipe, the module's Makefile, all four
patches and the module class - everywhere the flag might have been put - and
never in the place it was put, nor in this project's own notes about putting
it there. Worth naming the shape rather than the oversight: **the file that
answers a question is often the one written when the question was decided,
not the one being debugged when it is asked.**

### The dump now has a switch, and the switch was proved in both directions

Patch 0005 keeps the dump compiled in and stops it running unless asked:

```
/sys/module/x8h7_drv/parameters/pkt_debug
```

`DBG_ERROR` is left unconditional - it fires on a fault rather than on every
exchange, and every link diagnosis this week was read out of it. Removing the
flag would have taken that with it.

The parameter is declared only where `DEBUG` is defined, so **its presence is
also the answer to "is the real dump in this module or the empty stub"** - the
question `kernel/verify_pktdump.sh` was written to settle by measuring the
symbol's size. On the built module, before it went anywhere:

```
parm:  pkt_debug:log every transfer; costs hundreds of milliseconds per
       exchange while a serial console is enabled (bool)
pkt_dump is 484 bytes
  (the real implementation measured 376 before this patch, the empty stub 24)
```

Measured on the board, 300 samples a setting, with the per-transfer log lines
counted during each run:

```
  dump off          p50      935.8 us   cadence   1009.1 /s   dump lines   0   timeouts   0
  dump on           p50   326694.2 us   cadence      3.0 /s   dump lines  71   timeouts   0
  dump off again    p50   107962.8 us   cadence      8.9 /s   dump lines -11   timeouts 335
```

**The third row is the finding, and it is not the one that was being looked
for.** The first two settle the dump's cost: a factor of about 330, and 0 log
lines off against 71 on, which is what makes this a demonstrated switch rather
than a fast reading that would look identical if the parameter did nothing.

### The link wedged right after a dump-on run, and a later attempt did not reproduce it

> **Weakened the same day, and the heading above is the corrected one.** It
> first read "running the dump wedges the link". A later run made 600
> exchanges with the dump on, in blocks of 100, and the link stayed healthy
> throughout. One continuous run of about 340 wedged it; six of 100 did not.
> So the dump is associated with the wedge and **the mechanism is not
> established** - it may need continuous running, or the cause may be
> something else that happened to coincide. What follows is what was observed,
> which is still worth having.

After the dump-on run, every read timed out and kept timing out:

```
  read 1: -110      107497.8 us
  read 2: -110      107908.9 us
  read 3: -110      107986.5 us
  read 4: -110      107909.6 us
  read 5: -110      107969.9 us

  receive timeouts in the log:  345
  header rejections:              0
  coprocessor firmware version: cat: /sys/kernel/x8h7_firmware/version: Connection timed out
  oopses:                         0
```

A diagnostic session should therefore expect to need a resync after it, and
that is a second reason for the default being off - but on this evidence
"expect to need" is as far as it goes.

It is recoverable without a reboot, by the tool already written for this:

```
x8h7-resync: attempt 1: reset, link up, firmware 0.0.5-next-53df799-20250314:072359
  6008
  5837
  5945
```

The `-11` in the dump-lines column is the ring buffer wrapping - the flood
evicts older lines faster than the run adds them, so that count is not a
control and should not be read as one.

### A timed-out read is reported as a successful reading of -110

The 335 timeouts above produced **no error** in the reading program, which is
how they went unnoticed until something counted them. From `x8h7_adc.c`:

```c
*val = x8h7_adc_read_chan(adc, chan->channel);
mutex_unlock(&adc->lock);
if (*val == -1) {
  return -EIO;
```

`x8h7_adc_read_chan` returns `-ETIMEDOUT` on a timeout, which is **-110, not
-1**, so the test misses and the read succeeds carrying -110 as the sample
value. Every `-110` in the capture above is a failure wearing a reading's
clothes.

This is the same shape fixed in the clock and the input expander in the entry
below, in the one peripheral that was not touched - and the reason given for
not touching the pulse and analog peripherals was that neither checks an
opcode, which is true and is a different defect from this one. **Not checking
an opcode made a stale reply harmless; not checking the error value makes a
missing reply invisible.** Recorded in `NEXT.md` rather than fixed here,
because fixing it mid-measurement would mean the number came from an untested
module.

### Stage 1's cadence, on an image this project can rebuild

The whole point of the switch. Pasted from the capture:

```
before:  die 60.0 C   throttle cpufreq=None devfreq=0

single channel, 2000 samples over 1.91 s
  round trip   min    893.9 us   p50    913.8 us   p90    956.2 us
               p99   1501.4 us   max   1921.6 us   mean    934.4 us
               sd      92.9 us   jitter p99-p50 587.6 us   max-min 1027.7 us
  CADENCE      1045 round trips per second sustained

    893.9 -   931.9 us | #####################################  1620  81.0%
    931.9 -   969.8 us | ########                                236  11.8%
    969.8 -  1007.8 us | ##                                       62   3.1%
   1501.4 +          us | #                                       20   1.0%   <- beyond p99

all 8 channels in sequence, 200 sweeps over 1.51 s
  per sweep    min   7308.3 us   p50   7426.3 us   max   8802.8 us
  per channel     928.3 us  (p50 sweep / 8)
  CADENCE      1058 channel reads per second sustained

after:   die 60.0 C   throttle cpufreq=None devfreq=0
die temperature over the run: min 60.0 C  max 60.0 C
```

Three things fall out of that, beyond the headline:

- **The cost is per exchange, not per byte.** Eight channels in sequence cost
  928 us each, within 2% of a single channel's 914 us, measured
  independently of it.
- **The die sat at 60.0 C throughout**, against 73 to 74 C on the dump-on run
  below. The earlier run's temperature was the logging, not the link.
- **The 653-second run below took 1.91 seconds.** That is the same tool, the
  same board and the same 2000 samples.

### What that means for the acquisition design, stated carefully

The cadence figure is a **synchronous round trip** - a request out and its
answer back, one at a time - because each sample is one sysfs read.

**First, the clock, read off this image rather than assumed.** This project
already measured the factory image at 10 MHz and recorded an instruction with
it: record the clock beside any throughput number, or a later reading cannot
tell a faster link from a changed design. The first draft of this entry
ignored that and used 20 MHz from the vendor's overlay. Read as a four-byte
big-endian cell:

```
/proc/device-tree/soc@0/bus@30800000/spba-bus@30800000/spi@30840000/x8h7@0/spi-max-frequency
  4 byte(s): 01312d00   = 20000000 Hz = 20.0 MHz

flow-ctrl-gpios    present
interrupts         present
```

So **this image does run the link at 20 MHz**, and it is the vendor overlay -
`flow-ctrl-gpios` is the giveaway, and the factory image had no such property
anywhere in its tree. The 10 MHz entry predicted exactly this for an image
built with the current overlay; ours is that image. The figure was right and
it was asserted before it was read, which is a different thing.

With the clock known:

```
the transfer is a FIXED 256 bytes             so 102.4 us of wire time
measured round trip                           913.8 us
therefore per-exchange overhead               811.4 us of the 913.8
usable payload in one exchange                248 bytes (256 less two headers)
wire traffic achieved   1045 x 256 =          267 kB/s of 2500 kB/s, 10.7%
```

**The transfer length is fixed, so payload is free.** A 1-byte request and a
248-byte one cost the same 256-byte exchange, which means filling the frame
needs no new mechanism - it is the same exchange carrying more. The eight
channel reads cost 928 us each, measured, confirming the cost does not follow
the bytes.

Against the two rates that matter:

```
four channels, 4 kSPS, 4 bytes a sample   =  64 kB/s   258 exchanges/s needed
the converter's top rate, same width      = 512 kB/s  2065 exchanges/s needed
measured                                              1045 exchanges/s
```

**The lowest rate has four times the room it needs. The top rate needs twice
the measured cadence.** And since payload is free, no amount of frame filling
closes that: what has to come down is the 811 us of per-exchange overhead.

**Which makes the factor of 2.3 below the whole question, not a footnote.**
The vendor image's 302 us per exchange is 2380 a second, and 2380 x 248 is
590 kB/s - above the converter's top rate. So that rate is reachable on this
hardware and is not reachable on our stack as it stands. The gap between the
two images is exactly the gap between meeting the requirement and missing it.

### Still 2.3 times slower than the vendor image, and that is left open

```
2026-11-23  vendor image, kernel 5.10.93, no patches   302.5 us   2380 /s
2026-11-29  our image, kernel 6.1.24 real-time, five patches   913.8 us   1045 /s
```

Both measured on the board by the same script, so the host transport is not in
either number. The candidates are the kernel version, the real-time scheduling
model, and our patches, and nothing here distinguishes them.

**It is not the smaller problem, which is how it was first written up.** At
2380 exchanges a second the converter's top rate is met with margin; at 1045
it is missed by half. Nothing about filling frames changes that, because the
transfer length is fixed. So this factor of 2.3 is the Stage 1 question, and
`NEXT.md` now says so.

**Whatever it is, it is above the wire.** Our round trip is 913.8 us of which
102.4 us is wire time at 20 MHz, so 811 us is not. The 11-23 run's whole round
trip was 302.5 us, with a minimum of 275.2 us - less than our overhead alone,
whatever its clock was. So the difference cannot be the bus.

Its clock is not known and should not be guessed. The 10 MHz reading was taken
the following day on `lmp-factory-image` 4.0.3-674-88, which is probably what
was running, and "probably" is not a measurement. **The capture file does not
record the image it was taken on** - it records the board - which is the one
thing this document's own preamble asks for. Noted in `NEXT.md`.

This figure is on an image that can be rebuilt from this repository, so a
later change to the kernel or the patches can be measured against it. The
2380 figure cannot be re-measured at all - the image it was taken on is not
reproducible here - so it can only ever be quoted.

### Commands

```
wsl bash gen_patch5.sh          generate the patch against the applied series
wsl bash get_modules5.sh        unpack, check the parameter is declared, copy out
python install_modules.py       install all nine, reboot, verify
python onboard.py run_switch_proof.sh switch_proof.py
python tools/linkbench.py --host <address>
```

The parameter check in `get_modules5.sh` is on the built module before
anything is installed, because `modinfo` can answer it and the previous build
of this module could not be told from this one by any other quick check. A
skipped copy-out step installed the previous build once already, and only a
hash caught it.

---

## 2026-11-29 — Stage 1's measurement, and a thousandfold regression we introduced

The measurement the whole design defers to, run for the first time against a
working link. `tools/linkbench.py` existed from an earlier session and had
never had a link to measure.

```
single channel, 2000 samples over 653.68 s
  round trip   min 166776.8 us   p50 326507.5 us   p90 326578.4 us
               p99 345917.3 us   max 486892.7 us   mean 326790.7 us
               sd 11723.3 us
  CADENCE      3 round trips per second sustained

  98.2% of samples (1965 of 2000) in ONE bucket, 323524.8 - 334721.1 us
  1.0% beyond p99

all 8 channels in sequence, 200 sweeps over 523.95 s
  per sweep p50 2612619.8 us     per channel 326577.5 us
  CADENCE   3 channel reads per second sustained

die 73.0 C -> 74.0 C, and it did not throttle at any sample point,
so the timing is the link's and not the processor's
```

### This is a regression, not the link's speed

The same tool was run on 2026-11-23, and its captures were still on disk.
They are NOT in the repository - the capture directory is ignored by design,
and the capture files say so themselves, in a header line calling each one a
raw capture and directing that it be curated into this document. So the
numbers below are the surviving record of that run, and the raw file behind
them exists on one machine only:

```
2026-11-23   2000 samples over   0.84 s   p50    302.5 us   2380 round trips/s
today        2000 samples over 653.68 s   p50 326507.5 us      3 round trips/s
```

**About one thousand and eighty times slower.** The 11-23 run was taken over
the debug bridge on the vendor image, before any of our builds, with the die
at 59 C against 73 C today.

So the link sustains **2380 round trips a second**, which at 1024 bytes a
frame is around 2.4 MB/s - the arithmetic ceiling, near enough. Against the
project's needs:

```
four channels, 4 kSPS, 4 bytes a sample   =  64 kB/s
the converter's top rate, same width      = 512 kB/s
the link, as measured on 2026-11-23       = about 2.4 MB/s
```

**The link can carry the acquisition load with room to spare.** The
reduction-boundary question is not answered by a slow link; it is answered by
a fast one, and the three-per-second figure is something we introduced.

### What our stack is doing on every single exchange

Observed in the kernel log, not inferred - the context field `------` is
built only by the debug variant of the logging macro:

```
x8h7:------:x8h7_spi_trx: TX: len = 256, data = [ 04 00 51 55 ... ]
x8h7:------:x8h7_spi_trx: RX: len = 256, data = [ 00 00 55 55 ... ]
```

The code behind that, per exchange:

```c
char data_str[1024] = {0};
for (i = 0; (i < len) && (l < sizeof(data_str)); i++)
  l += snprintf(data_str + l, sizeof(data_str) - l, " %02X", *(data_ptr + i));
DBG_PRINT(" TX: len = %d, data = [%s ]\n", len, data_str);
   ...and the same again for the received buffer
```

**512 formatting calls and two log lines of some 800 characters, per
transfer.** That is the leading explanation of the pace, and it fits
everything: the tight single-mode distribution, the absence of any timer in
the driver, and a reply collected one cycle after its request.

**Where the flag that enables it is set has NOT been found.** It is not in the
recipe, not in the module's Makefile, not in any of the four patches, and not
in the module class - and the per-recipe compile log that would settle it was
deleted by `rm_work`. So the dump is established by observation and its origin
is not.

> Superseded the same day: it is in the build configuration, and
> `kernel/README.md` had recorded it since 2026-11-24. See the entry above.

### The honest status of Stage 1

The cadence measurement works and has now been run twice, five days apart,
with a thousandfold difference between them. **The number that belongs in a
design decision is the 11-23 one**, and it should be reproduced on a build
with the dump disabled before being relied on - a figure measured once, on an
image nobody can rebuild, is not yet a foundation.

> Done the same day, and the figure to use is neither of these two: 1045
> round trips a second on our own image with the dump switched off. See the
> entry above.

### The distribution says this is a pace, not a limit

A wire limit, contention, or load would spread the samples. This does not
spread: 98.2 percent sit inside a single 11-millisecond bucket, and the
eight-channel sweep gives the same 326.6 ms per channel independently.

Latency is also concentrated AT one period rather than spread uniformly
across it, which is what requests arriving at random phase against a periodic
service would produce. That is the signature of a request going out on one
cycle and its answer being collected on the next - which is exactly the
"reply arrives one request late" already recorded from the coprocessor's own
peripheral, at a consistent 346 ms.

### Where the pace does NOT come from

Read from the driver rather than guessed:

```
periodic machinery in the driver:  none
  no msleep, usleep_range, schedule_timeout, mod_timer or delayed_work
  the only constant is X8H7_RX_TIMEOUT (HZ/10)

CONFIG_HZ=250, so that wait is 25 jiffies = 100 ms   (measured, after being
                                                      asserted unchecked once)

x8h7_pkt_send_sync: enqueues and transmits immediately, under the mutex
the only other trigger: the coprocessor's own interrupt
```

So the host does not pace anything - it sends on demand. **Where the 326 ms
comes from is not established**, and it is the single most valuable thing to
chase next, because three orders of magnitude is the difference between a
platform that can stream acquisition and one that cannot.

Worth noting and not over-reading: 326 ms is about 3.26 times the 100 ms
receive wait. That is suggestive and it is not evidence.

> Settled the same day, and the suggestive arithmetic above was a coincidence
> worth having distrusted. The 326 ms is the dump writing to an enabled
> serial console; with the dump off the round trip is 914 us, which is nowhere
> near a multiple of the receive wait. The 100 ms figure does appear in the
> measurements of the entry above, but as the timeout of a link the dump had
> wedged - a different thing that happens to share the number.

---

## 2026-11-29 — the clock and the input expander stop reporting stale or missing data as a reading

Patch 0004, built, installed and verified. Three defects of the same family,
each of which turned a link failure into a plausible wrong answer.

```
x8h7_rtc.ko   c58f0433ffc2afe0 -> 9ca3f0457bac0311
x8h7_gpio.ko  f460742df135f259 -> 9cbff2c0443bce3c
every other module unchanged, which is the signature of the intended scope
```

- **A read that reported success after rejecting the response.**
  `x8h7_rtc_read_time` returned 0 after an invalid reply, leaving the caller's
  structure untouched, so whatever it held was reported as the time. The alarm
  reader had the same shape. Both report `EIO` now and check the size for what
  it must be rather than for being at least one byte.
- **An input read that returned a stale cached bit.** `x8h7_gpio_get` fell
  through on a non-matching reply and returned a bit out of its own previous
  value, with no error - a caller polling an input would be handed the old
  answer indefinitely.
- **Replies belonging to an earlier request**, the same fault fixed on the
  coprocessor's peripheral: flush before sending, then wait against a
  deadline.
- **A weekday the chip does not define.** Confirmed on the wire, today being
  a Sunday:

```
before: ... 00      Linux numbers Sunday 0
now:    32 0F 08 1D 0A 1A 07      the chip's range is 1 to 7
```

### Deliberately not touched, and why

The pulse and analog peripherals share the same wait-then-check shape and are
left alone: **neither checks an opcode at all** - measured, zero occurrences
in both - so there is nothing to discriminate and a stale reply there carries
the same kind of answer, one sample old at worst. They work, and changing a
working path for a fault that cannot manifest in it is the wrong trade. After
the change they still work: analog input reads, both network interfaces
present.

### The install was reported wrong once, and a hash caught it

The first install of this patch put the PREVIOUS build on the board, because
the step that copies the built modules into the staging directory was skipped.
Everything else succeeded and the verification passed - because it was
verifying the older patch, which also passes those checks.

```
on disk after the first install:  x8h7_rtc.ko c58f0433ffc2afe0   (the old one)
after the second:                 x8h7_rtc.ko 9ca3f0457bac0311
```

**Hashing what landed is what distinguished them.** Reporting "installed and
verified" on the strength of the install step returning success would have
been wrong and would have looked right.

---

## 2026-11-29 — the coprocessor firmware builds here, and the clock fault is narrowed but NOT solved

The toolchain is installed and the firmware builds, which makes the remaining
question answerable. It is not answered yet, and this entry says exactly how
far it got so the next attempt does not re-walk it.

### The build works

```
arm-none-eabi-gcc 10.3.1, cmake 3.22.1, ninja 1.10.1   (installed today)
BUILDDIR=... make -j8   ->  returned 0
text 264831  data 7488  bss 20352       binary 272328 bytes
initial stack pointer 24080000, same as the vendor image
```

The vendor file on the board is 272208 bytes, so the sizes are close and the
reset vector differs - a different revision of the same thing, as expected.

**No CMake project is shipped**, despite the habit of assuming one: the README
says `BUILDDIR=my-build-dir make -j8`, and configuring a CMake build failed
for the honest reason that there is no `CMakeLists.txt`.

**The artifact is named after the build machine**, taking the host's own name
as the file's base name. Harmless in a scratch tree and a leak if it ever
reaches a committed file or a release - so a build intended for release has to
override that name. (Writing the actual name here would have been the same
mistake this paragraph is about; it was caught by grepping the entry for it
before committing.)

### Flashing this build would be safe, which was checked rather than assumed

The board runs a March 2025 firmware and the installed driver does one fixed
256-byte exchange. If the current source had moved to the two-phase header
exchange, flashing it would break the link that took days to get working.

```
git log --since=2025-03-14 -- src/spi.c include/spi.h      ->  nothing
git log --since=2025-03-14 -- src/system.c include/system.h ->  nothing
#define SPI_DMA_BUFFER_SIZE 256
```

And the pathspec was verified to exist first, because `git log -- <path>`
returns nothing both when a file is unchanged and when the path is wrong -
which is the filtered-sweep trap in a new costume.

### Where the debug output goes, which rules out the obvious instrument

```
#define dbg_printf(...) printf(__VA_ARGS__)      (when DEBUG is defined)
src/uart.c:72  int _write(...)  ->  HAL_UART_Transmit_IT(&huart2, ...)
```

`printf` goes to a physical serial port this carrier does not bring out, so
adding print statements produces nothing readable. Sending the output over the
inter-chip link instead would mean diagnosing the link over the link.

**The instrument that avoids both is a memory buffer read over the debug
port**, and the symbols for it are at fixed addresses - see below.

### The receive buffers are readable in the *running* firmware, with no re-flash

The buffers are declared in a dedicated linker section at fixed alignment, and
the file declaring them has not changed since the board's firmware was built,
so a local build's addresses are the running image's addresses:

```
TX_Buffer_1 0x24000800   TX_Buffer_2         0x24001000
RX_Buffer   0x24001800   RX_Buffer_userspace 0x24002000   each 256 bytes
```

Read while a set was in flight:

```
TX_Buffer_1: 00 00 55 55 | 06 02 07 00 | 1c 0f 0f 0f 00 00 00
TX_Buffer_2: 00 00 55 55 | 06 02 07 00 | 1b 0f 0f 0f 00 00 00
             frame size 0, checksum 0x5555, then peripheral 6, opcode 2,
             size 7, and a date of 15:15:28 / 15:15:27 on 2000-01-15
```

**The firmware composes faithful replies from its own calendar** and the
seconds advance between the two buffers. The frame size reads 0 because the
completion callback clears the transmit header after every exchange, leaving
the payload behind it.

### A false conclusion avoided, and it was close

`RX_Buffer` read as 256 zero bytes in all five samples, which reads as "the
coprocessor receives nothing from the host" - a dramatic claim that would
reframe the whole link.

**It is not supported.** The host's idle poll IS all zeros - the driver's own
dump shows `TX: len = 256, data = [ 00 00 00 ... ]` when it has nothing to
send - so an all-zero receive buffer only says the last frame was an idle
poll. The five reads were seconds apart and the set occupies one transfer
among many. The interrupt counter settles the direction independently: idle
adds nothing, one request adds exactly one, so requests do arrive.

### What is actually established, and what is still open

Established:

- the clock hardware, its oscillator, its clock enable and the backup-domain
  write permission are all correct
- the firmware's read path is faithful to its own calendar
- the firmware's structure, opcodes and dispatch match the host exactly
- the calendar now reads `0x00151515`, *lower* than the `0x00151519` read
  twelve minutes earlier, so something rewrites it rather than it merely
  running

Open, and not to be guessed at:

- **where the stale payload is substituted.** The leading candidate from
  reading the source is that `is_rx_buf_userspace_processed` is cleared on
  every completion whether or not anything was received, which would let the
  previous frame be parsed again - and re-applying a stale SET_DATE forever
  would explain a calendar pinned near 15:15:15. That is a hypothesis from
  reading code, with no measurement behind it yet, and it is written here as
  one.

The next step is the memory-buffer instrument described above: record what the
clock handler receives into a global, flash it, and read the global over the
debug port. The build works, the flash path is proved to need no downtime, and
the vendor image is on the board to go back to.

---

## 2026-11-29 — RETRACTION: the coprocessor's clock is not a stub. It faithfully stored a stale payload.

Two earlier conclusions of mine were wrong, and the registers settle it
arithmetically rather than by argument.

### What was claimed, and what is true

Claimed on 2026-11-29: "the coprocessor's clock is not implemented in this
firmware: it accepts a set, keeps none of it, and answers a date request with
a constant plus a running seconds counter."

**Every part of that is wrong.** The firmware implements it properly - the
source calls `HAL_RTC_GetTime` and `HAL_RTC_GetDate` and fills the structure
the host expects - and the hardware is healthy:

```
RTC_TR  0x00181237 -> 18:12:37     six seconds later 0x00181243 -> 18:12:43
RTC_DR  0x00000115 -> 2000-01-15
BDCR    0x00008107 -> oscillator on and ready, source LSE, clock enabled
PWR_CR1 0xf000c100 -> backup domain writable
```

It runs, it is clocked correctly, and the value the bridge reports matches the
register to within the time taken to ask. **The read path is correct.**

### The set wrote exactly the wrong payload, and the arithmetic proves which

The host demonstrably sent the right bytes - its own log and the packet dump
agree:

```
x8h7_rtc_set_time:07:25:20 126/10/29
PKT peripheral: 6 RTC, opcode: 1, size: 7 data: 14 19 07 1D 0A 1A 00
   = sec 20, min 25, hour 7, mday 29, mon 10, year 26, weekday 0
```

Afterwards the registers read `TR 0x00151519`, `DR 0x00000115`. Working
backwards through what the library writes for a binary-format set:

```
if the payload received were  0F 0F 0F 0F 00 00 00
  = sec 15, min 15, hour 15, mday 15, mon 0, year 0, weekday 0

TR = (Bcd(15)<<16)|(Bcd(15)<<8)|Bcd(15) = 0x00151515
     observed 0x00151519, four seconds later      -> matches
DR = (Bcd(0)<<16)|(Bcd(0+1)<<8)|Bcd(15)  = 0x00000115
     observed 0x00000115                          -> exact
```

`0F 0F 0F 0F 00 00 00` is the payload of an **earlier reply**, seen repeatedly
in the dumps. So the firmware wrote a stale payload, bit for bit, and the date
register was not "unchanged" - it was written from that payload, which is why
it kept reading 2000-01-15 whatever was sent.

### What that rules out, each checked rather than assumed

- **A missing backup-domain unlock.** The library's clock-configuration call
  does it itself: `SET_BIT(PWR->CR1, PWR_CR1_DBP)` inside the branch the
  firmware takes. And the register confirms it: DBP set.
- **A structure or opcode mismatch.** The firmware's structure is seven
  `uint8_t` in the host's exact order, and `SET_DATE = 0x01`,
  `GET_DATE = 0x02` on both sides.
- **An initialization that overwrites the calendar.** The library's
  initialization assigns neither `TR` nor `DR`, so resetting the coprocessor -
  which the resync unit does every boot - cannot be what moved it.
- **A rejected argument.** `USE_FULL_ASSERT` is commented out, so
  `assert_param` expands to nothing and no field is range-checked or returns
  early. The weekday the host sends is 0, which this chip does not define
  (its range is 1 to 7) - a real defect, and not this one.
- **A silent failure.** `Error_Handler_Func` ends in `__disable_irq();
  while (1) { }`. The coprocessor kept answering, so neither set call failed.

### Why the first conclusion was reached, which matters more than the bug

**The clock was tested through a link that was not working.** That test ran at
kernel timestamp 1537; the link's first successful exchange was at 1682. A
conclusion drawn through a broken transport is a statement about the
transport.

The second attempt had the link working and still produced a wrong answer, and
that is the one that was worth chasing - because the staleness is in the link
path, not in the clock.

### What this leaves, stated as a question rather than an answer

The host enqueues the correct bytes and the coprocessor acts on an earlier
payload. That is the same shape as the reply latency already recorded - a
reply arriving one request late, 346 ms behind - and the two are probably one
fault seen from both ends.

**Where the stale payload is substituted is NOT established**, and nothing
here says whether it is the host's transmit buffer, the wire, or the
coprocessor's receive buffer. Settling it needs the firmware rebuilt with its
debug output reaching somewhere readable, and the toolchain for that is not
installed on the build host - `arm-none-eabi-gcc` and `cmake` are both absent.

So the clock is not implemented wrongly and does not need implementing. It
needs the link to deliver the payload that was sent.

---

## 2026-11-29 — p3 booted and verified, and the revert threshold is not what a one-line summary of it said

p3 had never been booted: a freshly written bank with an empty machine
identifier. It was selected on trial and came up working.

```
root: /dev/mmcblk2p3        machine id 593326d3, newly generated
h7  2cbfc2363e240e9c        drv c9728c69b80651eb
filesystem 3.9G total, 3.1G free
wlan0 holds an address      responder on wlan0, 0 name conflicts
resync: attempt 1: reset, link up
serial gadget active        status page 12353 bytes
home writable by the account: yes
version 5 of 5, chip_uid 5 of 5, alternated
analog input -110           wake control enabled
out-of-sync 0               oopses 0
```

Every item the offline preparation installed came up on a bank that had never
run, which is the thing worth proving: the preparation is the whole reason a
freshly written bank is reachable at all.

### A refused key, again, and this time it cost seconds

```
  28s  192.0.2.100: key refused (ssh-ed25519)
  63s  portenta-x8.local: key refused (ssh-ed25519)
```

The board was up and had been for thirteen minutes. The trust store had p2's
key because the ordering was wrong: the store was emptied and THEN `activate`
was run against p2, which connected and recorded p2's key before the reboot.

**The waiter reporting "key refused" separately from "no answer" is what made
that diagnosable immediately**, where the same situation twice before was
reported as a board that had not come back and cost a power cycle. The fix
for the ordering is to empty the store after the last connection to the
outgoing bank, not before it.

### The revert threshold, corrected

A line printed by the verification script said the next restart would return
to p2 by itself. **It would not.**

```c
setexpr bootcount ${bootcount} + 1
if test ${bootcount} -gt ${bootlimit}; then run bc_revert; fi
```

With `bootcount` at 1 and `bootlimit` at 3, the revert happens when the count
*exceeds* the limit - so the next three restarts would each boot p3 again and
only the fourth would return to p2. A trial left pending also refuses a bank
write, because the other bank is the way back.

So p3 was confirmed rather than left pending. Both banks hold the same image
and the same configuration, so which one runs is now arbitrary; what matters
is that no trial is dangling.

---

## 2026-11-29 — flash memory bandwidth: the card against the internal device

Measured because the choice of where acquired data lands depends on it. Both
figures are from the board, with direct transfers so the page cache is not
what is being timed, and three passes each because a first pass on either
device can differ.

### The buses, which explain the result rather than restating it

```
mmc0    50 MHz   4-bit   sd high-speed              (the wireless part)
mmc1   200 MHz   4-bit   sd uhs SDR104              -> mmcblk1, the card
mmc2   200 MHz   8-bit   mmc HS400 enhanced strobe  -> mmcblk2, internal
```

Same clock on both storage devices. The internal one has **twice the bus
width**, and HS400 transfers on both clock edges, which is where the read
difference comes from.

### Read, raw, 256 MB, direct

```
             pass 1    pass 2    pass 3
card         59.8      60.9      60.9   MB/s
internal      233       230       232   MB/s
```

**3.8 times.**

### Write

```
card,     file on its own ext4     10.3, 14.2      MB/s
internal, file on its own ext4      103, 106       MB/s
internal, raw to the data partition 110, 104, 103  MB/s
```

**About 8 times**, and the gap is wider than the read gap because sustained
writing is where consumer card flash is weakest. The internal figure is given
both raw and through a filesystem so the two file numbers are comparable with
each other and the filesystem's own cost is visible - which is to say almost
none, 103 against 110.

**No raw write was made to the card.** It still carries the partition set the
internal storage was repartitioned from, and a raw write would destroy that
rig. Its figure is therefore filesystem-level only, and the file it wrote was
removed afterwards.

### What this means for the work it was measured for

```
four channels, 4 kSPS, 4 bytes a sample   =  64 kB/s
the converter's top rate, same width      = 512 kB/s
```

**Neither device is anywhere near a bottleneck for that.** Even the card, at
10 MB/s sustained, is twenty times the top rate. The internal device's
advantage is in bulk work - writing a bank takes a quarter of the time - and
not in streaming samples. So this measurement argues against spending any
design effort on storage throughput for the acquisition path, which is the
useful conclusion even though it is a negative one.

### What this entry does not cover

This is flash bandwidth. **Main memory bandwidth has not been measured** and
no figure for it should be inferred from these numbers; they are different
subsystems and nothing here touches the memory controller.

---

## 2026-11-29 — both banks now carry the same image, and a fresh image ships a home its own account cannot write

Both root filesystems hold the image built today, with this board's
configuration carried into each, and p2 was trialed before being kept.

### The order was forced, and the reason is worth keeping

p2 could be written while p3 ran, but p3 could not be written until something
else was running - and `write` refuses while a trial is pending, because the
other bank IS the way back. So: write p2, trial it, confirm it, then write p3
from p2.

```
p2 written and verified   sha256 dce56c1021e297a8eed3613e907785c9...
trial boot: rootpart 2, pending 2, known_good 3, bootcount 1 of 3
confirmed, then p3 written and verified, same hash
both grown: 1048576 4k blocks, df 3.9G total 3.1G free
```

### Booting a fresh bank as shipped would have stranded the board

p2 held a freshly built image, which carries none of the configuration: no
wireless profile, no responder pinning, no status service, no coprocessor
resync, no serial gadget. The wired segment has no lease server on it, so a
p2 booted as it stood would have come up **with no network and no console**,
and a board that boots successfully does not retry - so returning to p3 would
have cost a power cycle per attempt, up to three.

So the configuration was installed into p2 offline first, from the running
system, with the wireless key copied on the board rather than through a
workstation. Units were enabled with `systemctl --root`, which writes the same
symlinks into an offline tree that enabling them on a running system would.

It worked on the first boot:

```
root: /dev/mmcblk2p2          machine id 84073c04, newly generated
wlan0 = 192.0.2.100           the offline-installed profile associated
responder on wlan0, 0 name conflicts
resync: attempt 1: reset, link up
serial gadget active          status page 12229 bytes
link and identifier both answer, 0 oopses
```

### The home directory defect

Writing p3 failed with permission denied, staging a 200 MB artifact into the
account's own home. The image ships it owned by root:

```
drwxr-xr-x 3 root root  /home/fio
drwx------ 2 fio  fio   /home/fio/.ssh
```

Only `.ssh` belongs to the account. So the account cannot write its own home,
and **the bank writer cannot stage there** - on a fresh image, which is
exactly when a bank most needs writing. The error names a path and not a
cause, which is what made it look like a tooling fault the first time it
appeared.

Corrected on both banks. On the offline one the ownership is set numerically,
because names resolve in the running system rather than in the one being
prepared, and the account's identifier was read rather than assumed: 1000.

### Where this leaves the two banks

Identical images, identical configuration, p2 running and confirmed, p3 a
fallback that has never been booted. **Neither carries a machine identifier
until it boots**, so p3's first boot will generate one and new host keys with
it - the identity change that was twice mistaken for a board that had not
come back.

---

## 2026-11-29 — a full image carrying the patches, written into p2, and the card is doing nothing

### The image

```
lmp-base-console-image, 5826 tasks, all succeeded
...-20261129062404.rootfs.wic.gz   211814464 bytes   sha256 c342f1811d7386f5
```

The modules inside it were read out of its own root filesystem rather than
taken from the manifest - a package name says what was installed, not what
bytes are in the filesystem. Extracted with `debugfs`, which needs no mount
and cannot modify the image:

```
x8h7_h7.ko   2cbfc2363e240e9c  (24136 bytes)
x8h7_drv.ko  c9728c69b80651eb  (22792 bytes)
"stale reply" 1    "carries no data" 2    "wake source" 1
```

Identical to what is running. **The revert trap is closed**: a bank written
from this image behaves like the hand-installed modules.

Also confirmed present, because a rebuild is exactly the event that could
drop it: the coprocessor reflash hold, with its `ExecStart=` override intact.
Without it a freshly written bank would reprogram the coprocessor unattended
on first boot.

### A check of mine that answered "present" for everything

The first version of the absence check used `debugfs -R "stat <path>"` and
tested the exit status. **debugfs exits 0 whether or not the path exists**, so
it reported all ten state-bundle files as present in the image - including
four that were installed by hand on a running bank and cannot be in any
image.

Rewritten to parse the output, and made to prove itself in both directions on
every run:

```
present  /etc/os-release
ABSENT   /this-path-does-not-exist-anywhere
```

after which the ten bundle files all read ABSENT, correctly, and the hold, the
patched module and the vendor scripts read present.

### p2 written and grown

```
running from p3, so the target is p2
200.2 MB compressed -> 1022.9 MB into p2
p2 written and verified, sha256 dce56c1021e297a8eed3613e907785c9...
```

`write` copies and verifies bytes and does nothing else, so the 975 MiB
filesystem had to be grown into the 4 GiB partition separately:

```
Resizing the filesystem on /dev/mmcblk2p2 to 1048576 (4k) blocks.
df: 3.9G total, 3.1G free
```

And what landed:

```
PRETTY_NAME="Linux-microPlatform Base (no ostree) 4.0.22"
patched module:  2cbfc2363e240e9c
reflash hold:    present
our configuration: absent, as intended - the bundle restores it
machine id:      EMPTY
```

**The empty machine identifier is worth noting before p2 is booted.** A fresh
image carries none, so the first boot generates one - and generates new
secure-shell host keys with it. That is the identity change that was reported
as a board which had not booted, twice, earlier the same day.

### Why the banks are numbered from 2

Asked whether starting at 2 is necessary. The number is, and the word in
front of it is not.

```
tools/x8bank.py:  BANKS = (2, 3)
loader:           rootpart=3   ->   root=/dev/mmcblk2p3
```

**It is the partition number** - what the loader stores and what the kernel
mounts. Renumbering the banks from 1 would put a translation between what a
person says and what is stored, and three separate off-by-one faults were
found in one day: a loader variable read as unset, a month field that is zero
based, and input numbers that are global in one listing and per-controller in
another.

What invents a missing bank 1 is calling the number a *bank* number, since
partition 1 is the shared boot partition. The live output says `p2` and `p3`
now. Historical entries in this file are left as they were written.

### The card is in the slot and nothing uses it

```
mmcblk1   29.0G  SD  SD32G     p1 200M, p2 28.8G - neither mounted
mounts naming a card:  0       fstab references:  0
loader: rootdev 2, devnum 2, mmcdev 2, devtype mmc
root:   /dev/mmcblk2p3
```

It was needed once, to boot from while the internal storage was being
repartitioned - a running system cannot repartition the device it runs from.
Nothing references it now, and the loader addresses the internal device
throughout. It can be removed, which is what the intent recorded after the
carve said and this measures.

---

## 2026-11-29 — both attributes answer, and the half of the fix that worked is not the half that was predicted

The corrected patch is built, installed and soaked. The defect is gone, and
the measurement says which change cured it - which is not the one the patch
was written around.

```
version:   20 of 20          chip_uid:  20 of 20
bad-address errors: 0        empty replies: 0
oopses: 0                    out-of-sync: 0
```

Alternating the two attributes is the test. Reading either one repeatedly
succeeded even before any patch, because the stale reply carried the opcode
the next read wanted, so only alternating exercises the fault.

### The deadline cured it. The flush never ran.

```
flush dropped a stale reply:   0 times
a reply discarded in the wait: 0 times
```

The patch does two things - drain stale replies before sending, and wait
against a deadline instead of an attempt count - and the drain was the one
described as "the one that matters". It fired **zero** times across forty
reads.

The timing says why:

```
chip_uid read 1: 346 ms
chip_uid read 2: 346 ms
chip_uid read 3: 346 ms
```

**346 milliseconds, three times, against a wait that was 100.** Once a reader
waits long enough, it consumes its own reply, so nothing is left over for the
next request to trip on. The off-by-one was never a property of the
coprocessor: it was a consequence of giving up early and leaving the answer in
the slot for whoever asked next.

So the flush is now belt and braces for a case that does not arise in normal
use - an unsolicited packet - and the honest description of the fix is "wait
long enough", not "drain first". **The explanation that was written into the
patch header reads convincingly and is not what the hardware did**, which is
why the counter was added rather than the message being trusted.

### Patch 0003, read at the right path

The earlier check searched for a file named `wakeup` and found a DIRECTORY of
that name, which is a different thing. The control is `power/wakeup`:

```
power/wakeup:        enabled
power/wakeup_count:  0
wakeup_sources:      spi2.0   active=0  events=0
```

So the device is registered and enabled as a wake source. Still nothing to
demonstrate, because the firmware denies every suspend.

### What is installed where

Bank 3 now carries modules newer than any image: `x8h7_h7.ko`
`2cbfc2363e240e9c` and `x8h7_drv.ko` `c9728c69b80651eb`. The patches are in
the recipe, so an image built from it carries them - but **a bank rewritten
from the current stored image would go back to the old modules**, and that is
worth knowing before anybody re-flashes a bank and wonders why the identifier
stopped answering.

The previous set is kept as `extra.bak-<stamp>` beside them, and the first
rebuild's set is still in the account's home directory.

---

## 2026-11-29 — the wake patch works, the reply-matching patch was wrong, and the board is back on the old modules

Both patches were built, installed and tested on the hardware. One did what it
was for. The other made the defect it targeted worse, and the measurement that
proved it also explains the original defect properly for the first time.

### The build, and getting the modules out of it

```
Tasks Summary: Attempted 1037 tasks of which 1020 didn't need to be rerun
               and all succeeded.
```

The modules are NOT in the work tree afterwards - `rm_work` deletes it - and
the recipe's own package is 908 bytes carrying only a blacklist file, because
the module class splits each module into its own package. They came out of
those, from a feed that sits beside the images rather than under the temporary
tree:

```
9 modules, all vermagic 6.1.24-lmp-xeno4
x8h7_h7.ko  "discarding a reply":    1
x8h7_h7.ko  "reply carries no data": 2
x8h7_drv.ko "wake source":           1
```

Installed with every module replaced rather than only the two that changed:
they are built from one tree against one kernel and loaded together.

### Patch 0003 works: the device is a registered wake source

```
power/wakeup:                enabled
/sys/kernel/debug/wakeup_sources:  spi2.0   0  0  0 ...
```

`device_init_wakeup()` took effect, the control exists, and the kernel lists
the device among those that may wake the board. **It cannot be demonstrated
end to end**, because the firmware denies every suspend - so this is a
correct change with nothing to show yet, which was predicted before it was
written.

### Patch 0002 is wrong, and here is the proof

```
version succeeded:  1 of 5          chip_uid succeeded: 0 of 5
bad-address errors: 0               discards logged:    9

discarding a reply for peripheral 9 opcode 120 while waiting for opcode 16
discarding a reply for peripheral 9 opcode  16 while waiting for opcode 120
discarding a reply for peripheral 9 opcode 120 while waiting for opcode 16
...alternating, one discard per request, then a timeout
```

Opcode 16 is the firmware version, 120 the unique identifier. **Every reply
arrives one request late.** The coprocessor's answer to request N comes back
during request N+1, about 350 ms afterwards:

```
83.67  discard                 84.56  PKT opcode  16, size 34
84.02  discard                 84.91  PKT opcode 120, size 12
84.37  discard                 85.26  PKT opcode  16, size 34
```

And the wait is far shorter than that:

```c
#define X8H7_RX_TIMEOUT (HZ/10)        /* 100 ms */
```

**So the original defect was never a mismatch to be detected.** Reading the
same attribute twice worked by accident, because the stale reply from read N
carries exactly the opcode read N+1 is waiting for. Alternating two
attributes always failed. That is why the identifier "worked on the second
try" and why reading the version straight after it failed.

My patch discarded the stale reply and waited for the fresh one, which cannot
arrive inside 100 ms. It turned a wrong answer that was accepted into the
right answer being thrown away.

**And a second defect of my own, in the same function:**

```c
    if (x8h7_h7_pkt_get(priv) < 0)
      return -ETIMEDOUT;
```

A timeout inside the retry loop *aborts* instead of continuing to wait, so the
loop never spends its four attempts: one discard plus one 100 ms wait, about
200 ms, against a 350 ms reply. The retry limit was decoration.

### What the corrected shape has to be

Two changes, and the first is the one that matters:

- **Drain stale replies BEFORE sending the request**, so the wait is not
  consumed by an answer to the previous question.
- **Wait against a deadline rather than a fixed number of attempts**, treating
  each 100 ms expiry as "keep waiting" until the deadline, since one reply
  takes three or four of those windows.

The two fixes that were not wrong stay: the error code, and the bound on the
copy into a 12-byte buffer.

### The board was put back

```
drv  c9728c69b80651eb  ->  50d2a365e27dd8ea
h7   5ce5e6bbc68ec385  ->  20bd459c56fb4f99

after rebooting: link up, analog input reading, 0 oopses,
                 reachable by name, status page serving
```

The rebuilt set is kept on the board beside the restored one rather than
deleted, so the next attempt starts from it.

**Stopping here with the rebuilt modules in place would leave a board whose
identifier attribute never answers at all**, and whoever used it next would be
debugging the coprocessor rather than a patch nobody told them about. The wake
registration that is given up by restoring is inert until a suspend succeeds,
so nothing working was traded for it.

---

## 2026-11-29 — three builds that never started, and a light that can be driven

### The build host asks a question nothing was going to answer

Three attempts to build the bridge driver produced no process, an empty log,
and a task that never finished. Each was reported as "the build is running".
None of them had started. The environment script opens an interactive menu:

```
┌──────────┤ Available Machines ├──────────┐
│ Please choose a machine                   │
│  aarch32-tc    meta-xilinx/...            │
│  am335x-evm    meta-ti/meta-ti-bsp        │
│            <Ok>        <Cancel>           │
```

It draws that menu **even with its input closed**, and waits. The build
directory has been configured for this board since the first image was built -
`MACHINE ?= "portenta-x8"`, `DISTRO ?= "lmp-base"`, in its own conf - and the
script asks anyway unless the choice is in the environment.

Passing `MACHINE` and `DISTRO` is what skips it.

Two earlier diagnoses of the same silence were both wrong and both plausible:

- **`set -u` was blamed first**, correctly as far as it went: the environment
  script reads variables it has not set, and under `set -u` the sourcing shell
  *exits* rather than returning, so the `|| true` after it catches nothing. That
  was a real fault and fixing it did not fix the silence.
- **A pipe into `head` was blamed second**, also correctly: it held every line
  in the pipe buffer, so output never reached the file being watched. Also
  real, also not the cause.

**Three independent ways to produce an identical silence**, and fixing the
first two made the third look like progress each time. What finally settled it
was keeping the environment script's own output instead of discarding it - the
menu was in there, drawn in escape codes, all along.

The general shape is one this file keeps meeting: a control that reports
nothing is not evidence of a control that is working. Here the thing reporting
nothing was the build itself.

### The lights are general-purpose outputs with class devices

Asked whether a class device is mapped to line 130. It is:

```
/sys/class/leds/   ledB  ledG  ledR  mmc0::  mmc1::  mmc2::

ledR   brightness=0  max=1  trigger=gpio       driver leds-gpio
ledB   brightness=1  max=1  trigger=heartbeat  driver leds-gpio
ledG   brightness=0  max=1  trigger=none       driver leds-gpio

gpio-124 ( |ledG ) out hi ACTIVE LOW
gpio-129 ( |ledB ) out hi ACTIVE LOW
gpio-130 ( |ledR ) out hi ACTIVE LOW

device tree: /leds, compatible "gpio-leds", children ledB, ledG, ledR
```

Line 130 is on the controller based at 128, so it is **line 2 of the fifth
input controller**, and it is **active low**. The name in the controller's
dump is the consumer's, which is why it reads `ledR`: the class device owns
the line.

Two things to know before driving one:

- **`ledR` has a trigger bound**, so its brightness is not simply a userspace
  value until the trigger is set to `none`. Writing brightness under a trigger
  produces a light that changes back.
- **`ledB` is the heartbeat** and is in use. `ledG` is free.

---

## 2026-11-29 — the coprocessor's interrupt line is real, wired and now observed working

The driver's header names two things that can start a transfer:

```
 * a) From this module (peripheral subdrivers ioctl'ed typically) to H7
 * b) When an interrupt event from H7 is received
```

Direction (b) needs a physical line. It exists, it is claimed, and it has now
been seen doing its job - which it had not, for the whole of an earlier
uptime, because the link was desynchronized rather than the line missing.

### The line

```
47: 402  gpio-mxc  9  Edge  x8h7
```

Interrupt 47, on line 9 of the first input controller, edge triggered. From
the official pinout that is the coprocessor's `PC_1`, which the pinout lists
only as spare. Requested as a threaded interrupt:

```c
    ret = devm_request_threaded_irq(&spi->dev, spi->irq,
                                    NULL, x8h7_threaded_isr,
                                    IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
                                    "x8h7", spidev);
```

### It fires, and only when there is something to say

```
count now:            411
count 10 s later:     411   (+0)
after one attribute read: 412   (+1)
handler entries logged:   35   ("Got IRQ from H7")
```

Idle adds nothing, so the line is not being toggled by polling. Asking the
coprocessor a question adds exactly one, so the coprocessor raises it when it
has an answer ready.

### What the line can and cannot do, which is the part worth knowing

```c
static irqreturn_t x8h7_threaded_isr(int irq, void *data)
{
  mutex_lock(&spidev->lock);
  DBG_PRINT("Got IRQ from H7\n");
  x8h7_pkt_send();
  mutex_unlock(&spidev->lock);
  return IRQ_HANDLED;
}
```

The handler's whole job is to run an exchange. **The coprocessor cannot send
anything on its own** - every transfer is clocked by the application
processor, and this line is how the coprocessor asks for one. So direction (b)
is a request for service rather than a delivery, and the data still arrives
only inside a transfer the host performs.

That matters for the planned acquisition work: a coprocessor with a block of
samples ready raises this line and waits. The latency of a block therefore
includes however long the host takes to notice, which is a scheduling
property of this side rather than a property of the link's bandwidth.

### The other line is still inert

```
gpio-14 ( |flow-ctrl ) in hi ACTIVE LOW
```

Held by the driver, never asserted, and never read after probe - recorded
separately. So the coprocessor has a way to *request* a transfer and no way to
say "not yet" once one starts.

### And it is still not a wake source

```
listed in the kernel's wake sources: 0
a wakeup control on the device:      none
```

Which is what the pending driver change adds, and this is the line it would
arm: the coprocessor already asserts it to request service, so a coprocessor
with something to say is exactly the event worth waking for.

---

## 2026-11-29 — there IS a serial console over the device port, and this image was offering nothing

The previous entry said there was no serial link to this workstation. That
was true and the reason given for it was wrong. The cable was connected the
whole time; **the board presented no USB device at all**, because this image
has nothing configured to present one.

### What the image is missing, and what it is not

```
adbd / adb binary            NOT INSTALLED
units referencing either     0
processes                    0

/sys/kernel/config/usb_gadget   present, and EMPTY
ci_hdrc.0 role-switch           device,  state "not attached"
ci_hdrc.1                       host
```

The vendor's route to a shell here is a debug bridge over that port, and the
serial port a workstation sees is a by-product of the gadget that bridge rides
on. No daemon, no gadget, so nothing to enumerate - and a workstation scan
found no port and no device, which looked like an absent cable.

But the kernel is not missing anything:

```
CONFIG_USB_GADGET=y            CONFIG_USB_CONFIGFS=y
CONFIG_USB_CONFIGFS_F_FS=y     (the function the debug bridge itself uses)
CONFIG_USB_CONFIGFS_ACM=y      CONFIG_USB_CONFIGFS_SERIAL=y
CONFIG_USB_FUNCTIONFS=m
```

**So the bridge daemon was never needed.** The serial function is built in,
and an ordinary serial port is opened by every operating system with no client
software, which is less machinery than installing a daemon and gives a console
rather than only a shell.

### Configured, and it works

On the board:

```
gadgets present:   x8serial
bound to:          ci_hdrc.0
vendor/product:    0x1d6b / 0x0104
product string:    Portenta X8 serial console
serial number:     31184fbaXXXXXXXX      (the machine identifier, truncated)
controller state:  configured            (so a host enumerated it)
/dev/ttyGS0        crw-rw---- root dialout 509, 0
login prompt:      active
```

On the workstation, where there had been nothing:

```
USB Serial Device (COMn)    VID_1D6B&PID_0104&MI_00
USB Composite Device        VID_1D6B&PID_0104\31184FBAXXXXXXXX
```

and opening it:

```
bytes waiting: 44
  portenta-x8 login:
```

The serial number in the workstation's device identity is the board's own
machine identifier, so the port is identifiable rather than merely present,
and two boards on one workstation would not be confused.

The identifiers are the Linux Foundation's own gadget values, which is what
configfs examples use. No other vendor's identifiers are claimed: a device
announcing somebody else's would be misidentified by every host it met.

### What it does and does not buy

- **It covers what the network cannot**: a board mid-boot, or one whose
  network configuration is the thing being changed.
- **It is no help with the suspend fault.** The controller suspends along with
  everything else, so this port disappears exactly when the interesting part
  happens. The suspend answer came from the kernel's own bookkeeping and the
  source, and still does.
- **It is not the coprocessor's console.** This is the application
  processor's. The coprocessor's own debug output still needs a connection
  this carrier does not bring out.

### The check that reported this machine's state as the board's

The first verification said the gadget had not bound and the port did not
exist. Both readings were from the WORKSTATION: the script had been written
through a `python -c "..."` one-liner, so every `$(...)` in it was evaluated
by the local shell before Python saw the text, and the missing port node it
reported was missing here. The gadget script itself went over as a file and
was unaffected, which is why its own log said the port was present while the
check said it was not.

**Written as a file with the editor and run by path, the readings came from
the board.** This is the documented hazard on this machine and it produced a
false negative about work that had in fact succeeded.

---

## 2026-11-29 — the secure firmware refuses the suspend, and the error code was a raw firmware value

The deep suspend's cause is settled, and a debugger was not involved. The
previous entry's closing claim - that going further needs a serial console -
was wrong, and wrong in two separate ways.

### The kernel's own bookkeeping had already narrowed it

```
/sys/power/suspend_stats
  fail 4, success 8          (the successes are the pm_test runs)
  failed_prepare        0    failed_suspend_noirq   0
  failed_freeze         0    failed_suspend_late    0
  failed_suspend        0    failed_resume*         0
  last_failed_dev    (empty) last_failed_step    (empty)
  last_failed_errno    -3
```

No device failed, no step failed. The failure is in the platform's own
`enter`, which is what the log had suggested and this states outright.

### -3 was never a Linux error code

```c
#define PSCI_RET_DENIED  -3

static int psci_system_suspend(unsigned long unused)
{
	phys_addr_t pa_cpu_resume = __pa_symbol(cpu_resume);

	return invoke_psci_fn(PSCI_FN_NATIVE(1_0, SYSTEM_SUSPEND),
			      pa_cpu_resume, 0, 0);
}
```

**It returns the firmware's value unmapped**, with no translation into a Linux
error - there is no `psci_to_linux_errno` in this path, and none in this tree.
`cpu_suspend` passes it through (`ret = fn(arg)` then `return ret`).

So the secure firmware answered `PSCI_RET_DENIED`, the value -3 traveled
untranslated to userspace, and the shell rendered errno 3 as "No such
process". **The firmware refused the suspend**, and the message that sent this
investigation looking for a missing process was an error code from a different
numbering system.

That is the whole answer for the deep state, and it came from two files and a
sysfs directory.

### Why a debugger on the application processor is not the instrument

Asked whether OpenOCD would do instead of a console. It would not, and the
reasons stack:

- **The debug path this board has runs ON the application processor**, driving
  the coprocessor's debug pins from its own general-purpose outputs. A
  debugger hosted on the processor being suspended stops when that processor
  does.
- **Nothing is connected to the workstation.** No serial port exists, no
  matching device is attached, and the probe is not plugged in. The board has
  been reachable only over the network throughout.
- **OpenOCD is not installed on the workstation**, and the recorded bench
  constraint is that OpenOCD cannot drive the available probe on this machine
  at all - the vendor driver is not compatible with the library OpenOCD uses,
  and the driver swap that would fix it breaks every tool from that vendor.
- **The probe's device table names this chip's companion core and not its
  application cores.** `MIMX8MM1_M4` through `MIMX8MM6_M4` are present;
  the Cortex-A53 entries are other parts entirely, plus one unspecified
  generic. So attaching would mean the generic entry rather than this device.

And the console confusion, which is the part worth correcting: the console
this carrier does not bring out is the **coprocessor's**. The suspend fault is
on the application processor, whose kernel log is fully readable because the
deep suspend does not reset the board.

### What the board does and does not carry for this work

```
tracefs (/sys/kernel/debug/tracing)   ABSENT, so no function tracing
kprobes interface                     present
kprobe_events                         absent (it lives in tracefs)
pstore                                mounted
pstore backing region                 NONE - 0 ramoops regions in the tree
devmem2                               present
suspend_stats, pm_debug_messages      present, and they answered the question
```

### The light state's reset cause is NOT established

The board has not rebooted since that crash - uptime climbed through every
later test - so the chip's reset-status register still describes it. It was
read and the reading is inconclusive: the offset could not be confirmed
against the kernel tree, and the word at the offset the reference manual
assigns reads zero.

**No interpretation is offered.** Naming a reset cause from an unverified
offset would be a guess wearing a register's clothes.

**What IS established is why nothing was recoverable**: `pstore` is mounted
with no backing region, so a reset keeps nothing. Giving it one is a
reserved-memory node in the device tree, which means an image rebuild - and
that, not a cable, is what diagnosing the light state actually needs.

---

## 2026-11-29 — suspend: the deep state refuses cleanly, the light state resets the board

The capability was read off the kernel earlier and reported as "can sleep".
Tried on the hardware, neither state actually sleeps, and the two fail in
very different ways. The difference matters because one of them costs a
reboot.

### Suspend-to-idle resets the board

With a clock alarm armed and verified 91 seconds out, writing `freeze`:

```
uptime before 2502 s   ->   uptime after 24 s
```

It did not suspend and it did not resume - it restarted. **And it destroyed
the evidence**: the test wrote its log to `/var/log`, which is a tmpfs on
this image, so the reboot being investigated deleted the record of itself.
Persistent places, measured:

```
/var/log   tmpfs  VOLATILE        /var/lib   ext4  persists
/home/fio  ext4   persists        /etc, /    ext4  persists
```

The leading suspect was a watchdog nobody was feeding across the suspend.
**Wrong**: `RuntimeWatchdogUSec` is 0, systemd is petting nothing, and while
`/dev/watchdog0` exists its state and timeout are empty.

### The phase ladder, which cost nothing

`pm_test` makes the kernel run the suspend sequence to a chosen phase, wait,
and resume by itself - no wake source, nothing powered down, every step
survivable. Repeating the real suspend would have cost another reboot and
learned less.

```
                freeze          mem
freezer         ok,  5 s        ok,  5 s
devices         ok,  8 s        ok,  7 s
platform        ok,  5 s        ok,  6 s
processors      EAGAIN          ok, 22 s
core            EAGAIN          ok,  5 s

uptime 108 s -> 173 s, no reboot
```

The two `EAGAIN` results are the expected answer rather than a fault: those
phases do not apply to suspend-to-idle. **The whole sequence is healthy up to
and including `core` for the deep state**, which places the failure in the
final power transition - the one thing `pm_test` deliberately never performs.

### The deep state aborts safely, with nothing failing

Deep suspend, for real, alarm armed:

```
uptime 269 s -> 392 s, climbing straight through: no reboot
echo: write error: No such process (ESRCH), status 1, after 2 s
```

Instrumented with `pm_debug_messages`, the sequence is complete and clean:

```
PM: suspend entry (deep)
PM: suspend of devices complete after 1116.228 msecs
PM: late suspend of devices complete after 2.942 msecs
PM: noirq suspend of devices complete after 2.262 msecs
Calling ledtrig_cpu_syscore_suspend / sched_clock_suspend /
        timekeeping_suspend / irq_gc_suspend / kvm_suspend / fw_suspend /
        mxc_gpio_syscore_suspend / cpu_pm_suspend
Calling cpu_pm_resume / ... / ledtrig_cpu_syscore_resume
PM: resume of devices complete after 163.728 msecs
PM: suspend exit
```

**Every device suspended and every syscore callback ran.** Nothing reported a
failing callback. The syscore chain completes, the final transition is
attempted, and the kernel unwinds from `cpu_pm_resume` backwards.

The transition is delegated to firmware on this platform:

```
psci.c:500  .valid = suspend_valid_only_mem,
psci.c:501  .enter = psci_system_suspend_enter,
psci.c:496  return cpu_suspend(0, psci_system_suspend);
psci.c:524  suspend_set_ops(&psci_suspend_ops);
```

so what refuses is the secure firmware's own system-suspend call, not Linux.

**Where the ESRCH comes from is NOT established.** It appears nowhere in
`kernel/power`, the firmware interface or the architecture's suspend path, and
the error mapping in that interface does not produce it. Saying which line
returns it would be a guess, and the guess would be believed. What is measured
is that the sequence unwinds at the final transition with every earlier stage
having succeeded.

### What this leaves

- **Do not write `freeze` on this board.** It costs a reboot and produces no
  diagnosis. The deep state is the one to experiment with: it refuses and
  comes back.
- Sleeping is not available today, so the wake-source work is preparation
  rather than a feature: the driver change can be correct and still have
  nothing to demonstrate until the firmware's system-suspend call succeeds.
- Going further needs the coprocessor's serial console, which this carrier
  does not bring out - already recorded as a bench dependency.

---

## 2026-11-29 — one clock is already set up and the other is a stub in the firmware

Asked to set up both real-time clocks. One needed nothing and the other
cannot be set at all.

### rtc0 needs no setting up, because the kernel does both halves

```
CONFIG_RTC_HCTOSYS=y    CONFIG_RTC_HCTOSYS_DEVICE="rtc0"
CONFIG_RTC_SYSTOHC=y    CONFIG_RTC_SYSTOHC_DEVICE="rtc0"

timedatectl: synchronized yes, NTP active, server time1.google.com
rtc0  snvs_rtc  2026-11-29 04:24:29   hctosys=1   wakealarm available
```

The kernel reads it at boot and writes it back once network time is
synchronized, so it is the authoritative clock and it is correct. It is also
the only one that can arm a wake alarm, which is what makes a suspend
recoverable.

### rtc1 accepts a set, stores nothing, and answers with a constant

Writing system time appeared to succeed and produced a clock reading
2000-01-15 15:15:17 that then ticked correctly, with none of the bytes that
had been sent appearing in it. Arithmetic on two timestamps cannot tell a
reordered field from an ignored request, so the bytes were read instead:

```
the driver's own log      x8h7_rtc_set_time:04:25:55 126/10/29

what it sent  opcode 1 (SET_DATE), size 7:   37 19 04 1D 0A 1A 00
              sec 55, min 25, hour 4, mday 29, mon 10 (zero-based: November),
              year 26, weekday 0            -> correct in every field

what came back  opcode 2 (GET_DATE), size 7:  0F 0F 0F 0F 00 00 00
                                              11 0F 0F 0F 00 00 00
                                              12 0F 0F 0F 00 00 00
```

Minute, hour and day fixed at 15, month and year zero, and only the first
byte advancing. That is `2000-01-15 15:15:1x` - exactly what the clock
reported. **The host side is correct and the coprocessor's clock is not
implemented in this firmware**: it accepts a set, keeps none of it, and
answers a date request with a constant plus a running seconds counter.

`rtc1` also exposes no `wakealarm` at all, so it could never bring the board
back from a suspend, whatever its time said.

### Why this one is worth putting on the status page

A reading of 2000-01-15 looks like a clock that has lost its backup battery.
It is not: it is a clock that was never implemented, and the difference
decides whether anybody tries to fix it by setting it again. Anything
timestamping with it would produce records that look merely stale rather than
fabricated. The page now names it:

```
rtc0 (snvs_rtc)   2026-11-29 04:32:20
note              the system clock is set from this one at boot
rtc1 (x8h7_rtc)   2000-01-15 15:21:40
note              it cannot arm a wake alarm, so it cannot bring the board
                  back from a suspend
note              this reading is a constant, not a clock: the coprocessor
                  firmware accepts a set, stores nothing, and advances only
                  the seconds
```

**The first version of that section reported every clock as unreadable.** The
row renderer treats a row's third element as an error, prefixes it with "could
not read" and drops the value; the explanations had been passed there. The
file already had a convention for annotations - a row keyed `note` - and it is
used now. `timedatectl` also had to be added to the allowed-program list,
which it was not, and the refusal had been discarded into `_`.

### A defect in the read path, found while reading it

```c
  } else {
    DBG_ERROR("Invalid response\\n");
  }
  return 0;
```

`x8h7_rtc_read_time` returns success after an invalid response, leaving the
caller's `rtc_time` untouched. Whatever that structure held is then reported
as the time. Not patched in this series - the responses being seen are valid
by that test, so it is not what produces the constant - and recorded because
it turns a link failure into a plausible wrong answer.

### What it means for the plan

The coprocessor's clock is the one that would stamp acquired samples, so
**our own firmware has to implement it** rather than inherit the vendor's
stub. Until then the authoritative time is the application processor's, and
anything crossing the link has to be stamped on this side or carry a counter
the host converts.

---

## 2026-11-29 — the application processor can sleep, and the coprocessor cannot wake it without a driver change

Asked directly: can this processor sleep its core while the coprocessor keeps
running, and can the coprocessor wake it?

### Sleeping: yes, and the coprocessor is unaffected either way

```
/sys/power/state       freeze mem
/sys/power/mem_sleep   s2idle [deep]
```

Both suspend-to-idle and suspend-to-memory are built in, with the deeper one
selected. The coprocessor is a separate part with its own clock and its own
reset line, so it keeps running through any of this - the same property that
made a wedged link survive every reboot, read the other way round.

**Not yet verified by suspending.** Suspending drops the connection this is
measured over, and a suspend that does not resume costs a power cycle at the
bench. The safe way to try it is to arm the real-time clock alarm first, and
that alarm exists:

```
rtc0   snvs_rtc 30370000.snvs:snvs-rtc-lp   wakealarm=available
rtc1   x8h7_rtc                             wakealarm=NOT available
```

Worth noting that the bridged clock cannot arm one, so the wake-up clock has
to be the application processor's own.

### Waking from the coprocessor: possible, and nothing arms it

The capability is there the whole way down. The input controller's interrupt
chip implements the wake hook:

```
gpio-mxc.c:328  static int gpio_set_wake_irq(struct irq_data *d, u32 enable)
gpio-mxc.c:339      ret = enable_irq_wake(port->irq);
gpio-mxc.c:394      ct->chip.irq_set_wake = gpio_set_wake_irq;
```

and the power controller that has to pass a wake through is present:
`gpc@303a0000`, `compatible = "fsl,imx8mm-gpc"`. The coprocessor's interrupt
is already one of these inputs - interrupt 47 on controller line 9, the line
the official pinout gives as `PC_1`.

What is missing is any request for it. The bridge driver has no suspend path
at all:

```
device_init_wakeup   absent
enable_irq_wake      absent
device_may_wakeup    absent
.suspend / .resume   absent
dev_pm_ops           absent
```

and the kernel's own list of what may wake the board does not mention it:

```
gpio-keys.1.auto  mmc1  mmc0  mmc2  alarmtimer.0.auto
30370000.snvs:snvs-rtc-lp   30370000.snvs:snvs-powerkey
```

**So the answer is: the hardware can, the software does not.** Making it work
is a driver change - `device_init_wakeup()` on the device, `enable_irq_wake()`
on its interrupt across suspend, and a `wakeup-source` property on the node -
after which the coprocessor asserting the line it already uses to request a
transfer would wake the application processor.

It is a small change and it is not made here, because it cannot be called
done without suspending the board to see it work, and that is a bench
decision rather than a code one.

---

## 2026-11-29 — a reboot, and the board repaired the link by itself

The boot-time coprocessor reset was installed and the board rebooted. Every
part of the chain came back unaided, including the one that needed repairing.

```
back in 30 s, and reached BY NAME
portenta-x8.local      -> 192.0.2.100
portenta-x8-2.local    -> absent, so no rename happened

bank:            /dev/mmcblk2p3   confirmed, no trial
responder on:    wlan0            chosen at boot from the addresses present
name conflicts:  0
resync said:     attempt 2: reset, link up, firmware 0.0.5-next-53df799-...
link firmware:   answers          out-of-sync 0, interrupts 8
analog input:    -110
status service:  active           page 11389 bytes
kernel oopses:   0
```

Three things that each failed earlier the same day now work without
intervention: the multicast name resolves, the bank selection is confirmed
rather than on trial, and **the link was silent at boot and was repaired**.

That last line is the direct confirmation of the cause: the coprocessor came
out of a Linux reboot still not talking, exactly as predicted, and the reset
fixed it.

### It took two resets, and the limit was raised because of it

```
attempt 2: reset, link up
```

The first reset did not bring the link up and the second did, on the only
boot there is evidence from. The retry limit was 2, which would have left no
margin at all, so it is 3 now and the unit's timeout went from 90 to 120
seconds. **A limit that was exactly enough once is not a limit with margin**,
and this one was set before anything had been observed.

Why a second reset would be needed is not established. Worth noting rather
than explaining.

---

## 2026-11-29 — the link carries traffic at last: a Linux reboot does not reset the coprocessor, so the wedge outlived every reboot

The first successful exchange over the inter-chip link on this board, and the
answer to several days of a dead end. **The originally shipped driver was
correct all along.** What was missing was resetting the coprocessor.

### What it took

```
version:  10 of 10 reads answered
          0.0.5-next-53df799-20250314:072359

Parse: Header size  6 0006, checksum 5553 OK
Parse: Header size 11 000B, checksum 555E OK
Send:  Header size  4 0004, checksum 5551 OK
out-of-sync errors since boot: 0

analog input channel 0:  -110        name: x8h7adc
real-time clock:         rtc1 = x8h7_rtc
network interfaces:      can0, can1
driver in use:           50d2a365e27dd8ea, TX: len = 256
```

A reading out of the bridged analog input is a value that only exists if the
coprocessor was asked for it and answered.

### The cause: a reboot resets the application processor and nothing else

Three facts, and the third is the one that hid the other two:

- **The driver must send one fixed 256-byte transfer**, which is what the
  vendor pinned and what the coprocessor's `TSIZE` register asks for. The
  repin to the two-phase revision was wrong, as the transfer size already
  said.
- **The coprocessor must be cleanly reset** so its transfer is armed and in
  step with the master's.
- **Rebooting Linux does not reset the coprocessor.** It is a separate part on
  a separate reset line, driven by a general-purpose output of the
  application processor. So once the mismatched driver had desynchronized it,
  that state survived every reboot and every bank switch, and the link was
  dead on both banks for reasons that had stopped being the same reason.

That is why reverting the pin looked like it had failed. Bank 3 carries the
correct driver, booted, and inherited a coprocessor still wedged by bank 2's
mismatched exchanges. The driver was right and the part was not listening.

**The reset that fixed it arrived as a side effect.** It came from the
programming run below, which ends in `reset run` - not from a diagnosis of
the wedge. Worth saying plainly: the fix was found by doing something else.

### What this means for the tooling

A boot-time reset of the coprocessor belongs in the platform, because the
condition that needs it cannot be detected from the application processor
without talking over the very link that is broken. `reset.sh` already does
it with one general-purpose output and the vendor ships it.

### Still not right, and these are the next thread

```
chip_uid                     Bad address
x8h7_adc_pkt_get   ERROR:timeout expired
x8h7_rtc_pkt_get   ERROR:timeout expired
timeouts since boot:  19          out-of-sync: 0
expander lines published: 0
```

The framing is correct and some exchanges still time out, so this is no
longer a transport fault. `chip_uid` returning a fault address is a defect in
the attribute rather than on the wire.

---

## 2026-11-29 — the coprocessor can be erased, written and verified with Linux fully up

Asked directly: can the coprocessor be flashed without taking the application
processor down? **Yes, and nothing about Linux is disturbed.**

### The write path, measured

```
** Programming Started **
Info : Device: STM32H74x/75x
Info : Bank (0) size is 1024 kb, base address is 0x08000000
Warn : Adding extra erase range, 0x08042760 .. 0x0805ffff
** Programming Finished **
** Verify Started **
** Verified OK **
took 9 seconds
```

And the application processor across that same window:

```
                before   after
uptime             1673    1682 s      no reboot
bridge modules        9       9        still loaded
kernel oopses         0       0
status service   active  active
responder        active  active
wireless path             192.0.2.100/22   session never dropped
```

The read half was measured first, at no cost in erase cycles: `flash probe`
found both banks, and `flash verify_image` read all 272224 bytes back and
matched them against the vendor file.

**The flash written was the one already on the part**, verified byte for byte
beforehand, so the content afterwards was known before starting and the only
new information was whether the erase and write path works from here. That is
the difference between a measurement and a guess.

### Why this is the architecture's biggest advantage, concretely

The debug transport does not depend on the coprocessor running any particular
image, so a write that fails halfway leaves a part that can be written again
from the same place, with the file on the board's own filesystem. **No probe,
no cable, no jumper, and no downtime on the side that would have to
coordinate a retry.**

Two details for whoever automates it:

- **`flash verify_image` wants the part halted** and says so - `Warn: target
  not halted`, `Error: error executing cortex_m crc algorithm` - then falls
  back to reading the flash and comparing. The verification is still real;
  the fast on-target checksum is what it loses.
- **The run leaves the part reset and running**, which is the behavior the
  link needs, and it is the reason this run fixed the link.

---

## 2026-11-29 — the flow control line is read once at probe and never used again

Read from the driver source, because the late reply made the flow control
line the obvious suspect. It is not involved at all.

`x8h7_drv.c` at `f64ada7`:

```c
  /* Example: read flow control pin */
  if (spidev->flow_ctrl_gpio) {
    value = gpiod_get_value_cansleep(spidev->flow_ctrl_gpio);
```

That is in `x8h7_probe`, it runs once, and the comment calls itself an
example. The transfer path never consults it:

```c
int x8h7_spi_trx(struct spi_device *spi, void *tx_buf, void* rx_buf,
                 unsigned len)
{
  struct spi_transfer   t = {};
  ...
  ret = spi_sync(spi, &m);
```

One transfer, no wait, no handshake. So the line is wired in the device tree
as `flow-ctrl-gpios`, claimed by the driver, logged at probe as `Flow control
GPIO value: 0`, and then ignored. **The slave has no way to say "not yet"**,
and the host has no way to hear it.

This matters for the planned work rather than for the bug that was actually
found: a protocol built on this transport cannot rely on the slave applying
back pressure, because nothing reads the line it would use.

---

## 2026-11-29 — the name was published nowhere, and the original driver fails too

> **Superseded the same day on the second half.** The original driver does
> work; it needed the coprocessor reset, which a Linux reboot does not do.
> See the entry at the top of this file. The multicast name findings below
> stand.

### The responder followed an event instead of the interfaces

The requirement is that the multicast name is served on the wired path and
falls back to the wireless one, and back again. `50-avahi-iface` decided from
NetworkManager's **event name**: `up` meant publish on the wired interface,
`down` meant fall back. Bank 3 booted with no wired address and the name was
published **nowhere at all**:

```
allow-interfaces=eth0        addresses: wlan0=192.0.2.100/22 only
portenta-x8.local            -> gaierror, from the workstation
```

Two defects, and the board showed both:

- **A board that boots wireless-only never receives a wired event.** The
  dispatcher only runs on events, so nothing ran, the stored value stayed at
  the wired interface, and the responder published on an interface with no
  address. The board was reachable by address and unreachable by name.
- **"up" and "usable" are different claims.** The wired interface read
  `carrier 1, operstate up, speed 1000` while NetworkManager held it
  disconnected with no address. An event-derived answer and the interface
  disagreed.

Rewritten to read the addresses rather than the event, preferring the wired
path, and paired with `avahi-iface.service` so the state the board *boots*
into is evaluated too. Both are bundle items now, so a bank gets them by restore.

**One direction is proved on hardware, and one is not.**

```
before   allow-interfaces=eth0    addresses: wlan0 only
after    allow-interfaces=wlan0   conflicts=0
log      boot state: publishing on wlan0 (was 'eth0'), restarting the responder
avahi    Registering new address record for 192.0.2.100 on wlan0
name     portenta-x8.local -> 192.0.2.100   (and portenta-x8-2.local absent)
```

The switch BACK to the wired path **has not been tested**, because the wired
path could not get an address to switch back to. What that run did show is
the distinction the rewrite was for: an interface with a carrier and no
address did **not** take the name.

### The wired segment has a link partner and almost nothing behind it

```
nmcli            eth0 ip-config-unavailable after a 45-second transaction
udhcpc           3 discovers, no lease
static + ping    3 transmitted, 0 received, gateway FAILED in the neighbor table
arping           3 probes, 0 responses
rx_packets       4 frames in 20 s, 102 since boot
link             carrier=1 speed=1000 duplex=full, 1 carrier change
```

Frames do arrive, so the segment is not dead; there is no lease server on it
and the gateway does not answer. That is a port or switch isolated from the
rest of the network, and it is a cable-side fact rather than a board one. It
is recorded because it is **the whole reason bank 3 looked like a stalled
reboot**: it booted correctly, got only a wireless address, and had its name
pinned to a dead interface.

### The original driver fails too, and the reply arrives late rather than wrong

Bank 3 carries the driver as the vendor pinned it, and it does send what the
coprocessor's transfer size register asks for:

```
TX: len = 256, data = [ 04 00 51 55 06 02 00 00 00 ... ]
RX: len = 256, data = [ 00 00 FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF FF
                        00 00 55 55 00 00 ... ]
```

256 bytes, matching `TSIZE = 256`. **So the repin was the wrong direction and
reverting it is not the fix either** - the attribute still times out and the
interrupt count stays at 0.

But the reply is not noise. `00 00 55 55` is a **valid header**: size 0 with
checksum `0 XOR 0x5555`. It appears at **byte offset 18** in that exchange and
at **offset 32** in a later one:

```
RX: [ 00 00 ... 00 1F FF FF FF FF FE 00 01 FF FF FF 00 00 55 55 00 ... ]
```

A constant offset would point at a clock phase or chip-select alignment error.
**An offset that moves points at latency**: the coprocessor is composing its reply
after it has seen the header, and the master has already clocked out tens of
bytes by the time it starts driving. Which makes the flow-control line the
thing to look at next - the driver logged `Flow control GPIO value: 0` at
probe, and that line exists to let the slave say "not yet".

This is a hypothesis with a measurement attached to it, not a conclusion.

---

## 2026-11-29 — the coprocessor is healthy, and the driver pin was changed in the wrong direction

Read over the debug port from Linux, with no probe and nothing written to
flash. This answers the question the silent link had left open and it reverses
an earlier conclusion of mine.

### The part, and the firmware it carries

```
SWD DPIDR     0x6ba02477    the debug port answers
CPUID         0x411fc271    Cortex-M7 r1p1
DBGMCU_IDC    0x20036450    device 0x450 (STM32H74x/75x), revision 0x2003
bank 1 vectors  24080000 0800d771 08001175 08001179
version at 0x08040000   "0.0.5-next-53df799-20250314:072359"
```

The vector table's first two words and the version string are **byte-identical
to the vendor image staged on the filesystem**, so the coprocessor is
programmed with vendor firmware 0.0.5 and that image is intact.

### It is not crashed. It is idle.

```
CFSR HFSR DFSR MMFAR BFAR   all 0x00000000
xPSR  0x61000000             IPSR = 0, so thread mode, not in a handler
pc    0x080005b8             identical on all 8 samples, msp 0x2407ffe8 too
instruction at 0x080005b6    0xbf30 = WFI
```

No fault has ever been taken. **Halting a core asleep in WFI reports the
program counter of the instruction after it**, which is why eight samples
return the same address: the core is parked in an idle loop with nothing to
wake it. A tight error-handler spin would look the same from one sample, which
is why eight were taken.

Flash bank 2 reads `ffffffff`, so there is no Cortex-M4 application. The
firmware's validity test is `(first_word & 0xFF000000) == 0x10000000`, which
an erased word fails, so the M7 correctly never starts one.

### The transfer size says the driver pin is wrong, and it was my change

```
SPI3 CR1   0x00000001   SPE set, the peripheral is enabled
SPI3 CFG2  0x04000000   MASTER clear, so slave - correct for this part
SPI3 CR2   0x00000100   TSIZE = 256
SPI3 SR    0x00150000   CTSIZE = 21 outstanding, mid-transfer
```

A stalled count is a consequence and cannot say what was intended, so the part
was reset and the register read three times with no history:

```
after reset   CR2 0x00000100   TSIZE = 256   (CTSIZE 0xa5, 0xb1, 0xb1)
```

**The resident firmware arms a 256-byte transfer.** That is the single fixed
exchange the ORIGINALLY SHIPPED driver pin implemented, and the repinned
driver sends a 4-byte header instead. The firmware waits for 256 bytes,
receives 4, desynchronizes, and stalls - which is the whole of the symptom.

**So the repin was in the wrong direction.** The two-phase protocol it
implements belongs to a newer firmware than this board carries, and the pin
that shipped was the one that matched. The reasoning that produced the change
read the protocol document and never read the part.

### And the coprocessor had not been running at all

The interrupt line had fired **exactly 0 times** across the whole of a
2000-second uptime. During the debug session it reached 4, and the bridged
serial port received characters from the coprocessor for the first time:

```
x8h7_uart:------:x8h7_uart_rx_chars:add char '9'
x8h7_uart:------:x8h7_uart_rx_chars:add char '
```

It then stopped at 4 and stayed there, because the length mismatch wedges the
exchange again within moments of each reset.

Two things follow, and the second is a caution about the first:

- **The link can work.** The line asserts, the i.MX sees it, and real bytes
  crossed. Nothing is broken in the wiring or the pin mapping.
- **Whether the core was stopped BEFORE the debug session is not settled.**
  The first reading of the halting control register already had C_DEBUGEN set,
  because attaching sets it, so that reading cannot distinguish a core stopped
  by the part from one stopped by the debugger. The zero interrupt count
  across the whole uptime is consistent with a core that was never running,
  and it is not proof. Say the count, not the cause.

### The vendor image is a symlink, and this file had already recorded it

`stat` and `ls` report `STM32H747AII6_CM7.bin` as **66 bytes** while `wc -c`
reads **272208**. It is a symbolic link and 66 is the length of its target
path. A dump of the file built on the 66-byte reading ran to 34 kilobytes and
truncated every measurement after it.

**This was a rediscovery, and the record it rediscovered was four days old.**
The 2026-11-25 entry below prints the link and its real size outright:

```
# /usr/arduino/extra/STM32H747AII6_CM7.bin -> ../../../usr/lib/firmware/arduino/stm32h7-fw/STM32H747AII6_CM7.bin
size: 272208   version (offset 0x40000): 0.0.5-next-53df799-20250314:072359
```

So the cost was not a missing fact. It was not reading the file that holds the
facts before measuring the same thing again, and the measurement that followed
destroyed its own run's output.

A size that decides how much output a command will produce is worth two
sources. The giveaway here was free and was not taken: the file's own first
bytes were a plausible vector table, which a 66-byte file cannot hold.

**The same caution applies to the version string above, and that entry is
where it is written down.** It records flash at `0x08040000` still decoding to
an older version string while the vector table was a different image
entirely - a short image never erased that far, so the string was a leftover.
**A version read out of flash can name firmware that cannot run.** Today's
reading is not open to that, because the vector table and the version string
both match the same vendor file, but the reading alone would not have settled
it and the entry below is why.

### What the debug path cost, which was nothing

OpenOCD 0.11.0 is on the image and the transport is the vendor's own:
`imx_gpio`, peripheral base `0x30200000`, SWCLK on i.MX line 15, SWDIO on 8,
reset on 10. On GPIO1 only line 14 is claimed, so none of the debug lines had
to be taken from another driver. **Nothing in this session wrote flash**, and
the vendor's config was copied rather than used, because it ends in
`reset halt` and a reset destroys the state being asked about.

Also confirmed: the reflash hold works. `stm32h7: automatic reflash held by
local policy`, so the vendor service did not reprogram the part.

---

## 2026-11-29 — the state bundle restored onto a fresh image, and a read that reported a set variable as unset

Bank 2 is confirmed and carries the repinned driver plus this board's whole
configuration. The restore was the first against a filesystem that had never
been configured, which `docs/OTA.md` had recorded as an untested gap.

### Nine items, onto a bank that had none of them

```
  arp       /etc/sysctl.d/10-arp-dualhome.conf              written
  mdns      /etc/systemd/resolved.conf.d/10-mdns-to-avahi.conf  written
  ifpin     /etc/avahi/avahi-daemon.conf                    written
  ifswitch  /etc/NetworkManager/dispatcher.d/50-avahi-iface written
  wifi      /etc/NetworkManager/system-connections/x8-wifi.nmconnection  written
  avahi     /etc/avahi/services/x8status.service            written
  unit      /etc/systemd/system/x8status.service            written
  statusd   /usr/local/lib/x8status/statusd.py              written
  whoami    /usr/local/lib/x8status/whoami.py               written
  no-hold-shadow                                            GONE
```

Every follow-up command reported ok, and the result was checked rather than
taken from that:

```
  avahi allow-interfaces: allow-interfaces=eth0
  avahi use-ipv6:         use-ipv6=no
  avahi publish-aaaa:     publish-aaaa-on-ipv4=no
  resolved protocols:     -LLMNR -mDNS
  arp_ignore/announce:    1 / 2
  dispatcher:             present 0755
  x8status:               active, 11841 bytes served
  avahi name:             Host name is portenta-x8.local.
  name conflicts:         0
```

Then the wireless fallback, which was loaded but had never associated — a
profile that has never come up is not evidence that it would:

```
  wlan0:connected:x8-wifi
  eth0    192.0.2.87/22      default via ... dev eth0  metric 100
  wlan0   192.0.2.100/22     default via ... dev wlan0 metric 600
  name conflicts: 0
```

Both interfaces on one subnet and no rename, on a bank that got the pinning
by restore rather than by hand.

### The key never left the board

The restore reads the wireless key from an environment variable and refuses
without it, which would have meant carrying the key through a conversation
and a command line to put it somewhere it already was. Instead the restore
ran with a deliberately fake value and the profile was then replaced from
bank 3, on the board:

```
  bank2 is the placeholder: 1   ->   placeholder remaining: 0
  identical to bank 3:      yes
  mode:                     600
```

Nothing printed could carry the key: the checks count lines and compare, and
no line of the profile is echoed. **The tool should grow a way to take a
secret from a path on the board**, because bank-to-bank restore is the normal
case for a two-bank system and the environment variable is the wrong
interface for it.

### A set variable reported as unset, which could have caused a wrong action

Immediately after `confirm`, `status` said:

```
  rootpart         <unset>
  The loader has no bank selection stored, so it boots the
  way this board boots today: bank 2 ...
```

Read directly from the environment, one variable at a time, `rootpart` was
**2**. The state was right and the report was wrong.

**The cause: this image's `sudo` echoes its password prompt into the output
stream.** With `2>&1` the prompt lands ahead of the first line, so
`fw_printenv`'s first answer arrives as `Password: rootpart=2`. `getenv`
split each line on `=`, got the name `Password: rootpart`, found it was not
one of the names it asked for, and dropped it — reporting a set variable as
unset.

It is worth more than a cosmetic fix for three reasons:

- **It reads as "no bank selection stored"**, which invites re-activating or
  re-carving a board that is correctly configured.
- **It is position-dependent.** Only the first variable of each read is
  affected, so most of the report is right and the wrong line sits among
  correct ones.
- **The same tool read one bank correctly and the other wrongly**, because
  whether `sudo` echoes the prompt differs between these two images. A tool
  that works on the bank you tested and misreports the bank you updated to is
  the shape of defect a two-bank system invites.

Fixed at the source with `sudo -S -p ''`, and the parser now matches the name
at the end of whatever precedes it rather than trusting the split. `getenv`
also now **fails loudly when a name produced no reading at all**, because a
dropped variable and an unset one were indistinguishable downstream.

```
  rootpart         2
  selected bank p2, fallback p2
  No bank is on trial.
```

`bootlimit` was returned to 3 afterwards; it had been lowered to 1 for the
trial boot and leaving it there would quietly change how the next update
behaves.

---

## 2026-11-29 — the repinned driver exchanges two phases on the wire, and the coprocessor is silent

The image built from the repinned recipe is running from bank 2. The host
side of the link is fixed and the fault that remains is a different one.

### The wire, with the repinned driver running

```
x8h7_pkt_send:
TX: len = 4, data = [ 04 00 51 55 ]
RX: len = 4, data = [ 00 00 00 00 ]
TX: len = 4, data = [ 09 10 00 00 ]
RX: len = 4, data = [ 00 00 00 00 ]

TX: len = 4   2 occurrences      RX: len = 4   2 occurrences
```

Two transfers of four bytes: a header phase and then a payload phase. The
same read against the old driver produced one fixed transfer of 256 bytes.
**The pin did what it was for**, and this is the first time this board has
been seen performing the exchange the protocol document describes.

The payload phase is four bytes rather than 1020 because its length is
`max(hdr->size, x8h7_txl)` and the coprocessor declared `hdr->size = 0`.

### What is actually silent

```
47:  0  0  0  0  gpio-mxc  9  Edge  x8h7
```

**The coprocessor's interrupt line has fired zero times since boot.** It is
the line the coprocessor raises to ask for a transfer - `PC_1` on the STM32,
`GPIO 9` on the i.MX, from the official pinout - and nothing has ever come up
that path. Every exchange in the log was started by the host.

The returned headers are all zero rather than all ones, which is also a
change: against the old driver the coprocessor's bytes read `00 00 FF FF FF
FF`, the pattern of a line left idle. Zeros are what a slave that is clocked
but not driving produces here.

So the host now frames correctly and the far end does not answer, which is a
statement about the coprocessor rather than about the driver. The attribute
read reflects it:

```
cat: /sys/kernel/x8h7_firmware/version: Connection timed out   after 156 ms
```

156 ms, where the old driver took about 275. A different exchange failing,
not the same one.

**This was the predicted meaning of a continued timeout** and it is worth
holding to: with the repinned driver loaded, a silent link is information
about the firmware or the wiring. The next question is whether the Cortex-M7
is running at all - the reflash hold is in this image, so it carries whatever
was last written to it, and `docs/OTA.md` records that as vendor 0.0.5.

### Bank 2 boots, and reporting that it did not was a defect in my tooling

**The board booted bank 2 on both attempts.** It was reported as a failed boot
twice, and a power cycle was requested on the strength of that, because the
connection helper could not tell a refused host key from an absent board:

```
192.0.2.87: BadHostKeyException
portenta-x8.local: BadHostKeyException
```

A bank is a whole root filesystem and carries its own secure-shell host keys,
so **changing banks changes the board's identity** and `sshtrust` refuses the
new key exactly as it was designed to. The helper caught that exception
alongside every other, retried until its deadline, and printed "THE BOARD DID
NOT COME BACK".

Three things follow:

- **A refusal is not an absence.** The helper now has to distinguish them; a
  changed key means something answered.
- **The wait was also too short.** The board appeared after the five-minute
  window, so even without the key problem the first attempt would have been
  reported wrongly.
- **A two-bank board should keep one identity across its banks.** The host
  keys belong in the state bundle and should be restored into a new bank, or
  every update will present as a different machine to everything that has
  ever connected to it. That is a design consequence of banking the whole
  root filesystem and it was not anticipated.

The bank 3 key is kept beside `tools/known_hosts` in a dated copy rather than
discarded, because it is still the identity of the other bank.

---

## 2026-11-29 — unloading the bridge driver oopses this kernel, and the pin was blamed for it twice

The repinned module could not be tested by swapping it on the running board.
Two attempts reset the board, and the fault is in the driver already
installed, on a path a boot never takes.

### The log had to leave the board to exist at all

journald on this image is volatile — there is no `/var/log/journal` — and
there is no pstore, so the first attempt destroyed its own evidence: the
previous boot's log does not exist after a reset. The second attempt streamed
`dmesg --follow` off the board over one connection while a second connection
triggered the insert through `systemd-run`, so what the kernel printed on its
way down had already arrived here.

### What it says

```
[  628.289507] x8h7_uart:------:x8h7_uart_remove:destroying work queue
[  628.582585] Unable to handle kernel paging request at virtual address ffffffc000f80aa0
[  628.590551] Mem abort info:
[  628.593375]   ESR = 0x0000000096000007
[  628.597150]   EC = 0x25: DABT (current EL), IL = 32 bits
[  628.608701]   EA = 0, S1PTW = 0
[  628.613598]   FSC = 0x07: level 3 translation fault
[  628.616481]   ISV = 0, ISS = 0x00000007
[  628.620340]   CM = 0, WnR = 0
```

A read of unmapped memory 0.29 s after `x8h7_uart_remove` tears down its work
queue. **The module being removed is the board's own `c0b3550` build, not the
repinned one** — the unload runs before any insert.

### Two conclusions this retracts, both mine

- *"The insert crashed the board."* No. `rmmod` returned success and printed
  "all nine unloaded", the kernel faulted behind it, and the `insmod` that
  followed appeared to hang because the system was already going down. The
  order of the output invited the wrong reading and I took it.
- *"Booting the new image would hit the same fault."* No, and this one
  mattered because it was an argument against the only remaining test. A boot
  inserts modules and never removes them, so this code does not run. The
  reasoning that produced it was sound — the new image carries a byte-identical
  kernel, device tree and module, confirmed by digest — and the premise it
  rested on was wrong.

```
device tree:  new image 2eec9eda97d5dc91   running 2eec9eda97d5dc91   identical
kernel:       new image 66beca860b0b2d22   running 66beca860b0b2d22   identical
module:       in image  f3f2b0433e384571   inserted f3f2b0433e384571  identical
```

That identity is what makes the retraction necessary rather than convenient:
the swap was not a mismatched hybrid, so the fault had to be explained by
something other than the pairing, and the oops names it.

### The vendor ships this unload path, which is why it was reasonable to use

`/usr/arduino/extra/unload_modules.sh` does exactly these `rmmod` calls in a
fixed order, and `load_modules_pre.sh` and `load_modules_post.sh` reload them
either side of flashing the coprocessor. So unloading is a supported operation
on this board and it faults on this kernel — which means **the vendor's own
coprocessor flashing procedure would reset this board too.** Worth knowing
before `m7load.py` is ever pointed at hardware, since it was written to use
that procedure.

### The wire, captured for the first time

The packet dump in the same log shows the variant mismatch directly, which
until now was read from source rather than observed:

```
x8h7_pkt_send:
Send: Header size 4 0004, checksum 5551 OK
TX: len = 256, data = [ 04 00 51 55 09 10 00 00 00 00 ... ]
RX: len = 256, data = [ 00 00 00 00 00 00 00 00 00 00 ... 1F FF FF FF FF FE 00 ]
x8h7_h7:------:x8h7_h7_pkt_get:ERROR:timeout expired
```

The host declares a four-byte header — `0x0004`, checksum `0x5551`, which is
`0x0004 ^ 0x5555` and correct — and then clocks **256 bytes in one transfer**.
The coprocessor answers `size = 0x0000, checksum = 0xFFFF`: it is waiting for
chip select to lift after the header phase before arming a payload phase, and
that never happens. Every read then times out. This is the fault the pin
exists to fix, seen on the wire.

### What this leaves

The pin cannot be tested by swapping modules on a running system, because
getting to the swap requires an unload that faults. It can be tested by
booting the new image, where modules are only ever inserted — which is the
bank delivery the carve was built for.

---

## 2026-11-29 — the bridge driver repinned behind "Use fixed packet size", and the module built

The link blocker, diagnosed 2026-11-25 and not fixed until now: the driver
this image builds exchanges ONE fixed 256-byte transfer, and every coprocessor
firmware for this board exchanges TWO phases, so nothing crosses in either
direction whatever firmware is loaded.

### Which revision, decided from the source and not from commit subjects

The recipe is `meta-partner-arduino/recipes-kernel/kernel-modules/x8h7.bb`,
pinning `SRCREV = c0b3550` on `main`. The history of that repository, read out
of the build's own download mirror so nothing was fetched:

```
c0b3550 Fix: update path to location of *.ko kernel modules.
...
cc4be31 Use fixed packet size
f64ada7 Change method position to avoid build errors
```

`cc4be31` is the commit that did it, and its diff says so in two lines:

```
+#define FIXED_PACKET_LEN  64
-  len = max(hdr->size, spidev->x8h7_txl);
+  len = FIXED_PACKET_LEN;
```

**Counting `spi_sync` calls was the wrong test and reported nothing.** Every
revision has exactly one, because `x8h7_spi_trx()` is a one-transfer helper;
two transfers per exchange means the *caller* invokes it twice. Comparing the
callers settles it:

| | `c0b3550`, which this board runs | `f64ada7` |
|---|---|---|
| calls to the helper | one | **two** |
| first phase | — | `sizeof(x8h7_pkthdr_t)` |
| second phase | — | `len = max(hdr->size, spidev->x8h7_txl)` |
| length | `FIXED_PACKET_LEN` | negotiated |
| `X8H7_PKT_SIZE` | 248, from a 256-byte buffer | **1024** |

`f64ada7` is `cc4be31`'s parent — the newest revision that still exchanges two
phases — and `git merge-base --is-ancestor` confirms it is reachable from
`main`, so this is a pin and not a fork. It was already in the download
mirror, so the change needed no network.

**The subject of the commit that left this board mute is "Fix: update path to
location of \*.ko kernel modules".** Nothing in the log would have found this.

### It also fixes the size ceiling, which our own rejection log had recorded

```
[  533.559126] x8h7: header claims 1020 bytes, buffer holds 248, discarded (1 so far)
```

That line came from the local header-validation patch. The coprocessor
declares 1020 — `X8H7P_PAYLOAD_BYTES`, which is `X8H7_MAX_SUPERFRAME - 4` and
exactly what `shared/x8h7_phase.h` says it always declares — and the pinned
host could accept 248. At `f64ada7` the host's ceiling is 1024, so 1020 fits.

**No firmware change is needed, and that is a property of the firmware's own
design** rather than luck. `shared/x8h7_phase.h`: "THE PAYLOAD LENGTH IS
CONSTANT. The controller clocks max(our length, their length), so this side
always declares the maximum." The firmware was built for this host.

### Three things checked before changing the pin

- **The local patch does not apply** to `f64ada7`, tested with `git apply
  --check` against a throwaway worktree rather than discovered at `do_patch`.
  It is dropped. Most of what it added is already upstream here, and placed
  better: a header whose checksum does not match its size is refused *before*
  the payload phase rather than after a transfer has happened. What is
  genuinely lost is the oversize check and two rejection counters — both
  instrumentation for a silent link, worth reinstating against this revision
  if the link is still silent.
- **The packet dump still reaches the module.** `EXTRA_OEMAKE:append:pn-x8h7 =
  " CFLAGS_MODULE=-DDEBUG"` is keyed on the recipe name, not a revision.
- **What pinning back gives up**: commits after `f64ada7` carry
  controller-area-network fixes, general-purpose input/output interrupt rework
  and serial work. Each drives a peripheral that is unreachable *because* of
  this link, so they can be brought forward once something crosses.

### A build that reported total success and had never run

The first attempt looked like this and was wrong in three ways at once:

```
NOTE: Tasks Summary: Attempted 1037 tasks of which 972 didn't need to be rerun and all succeeded.
Summary: There were 2 WARNING messages.
```

That log was dated **2026-11-24**. The build had not run at all:

- `nohup ./lmp_build.sh 3 &` inside `wsl -- sh -c` **does not outlive the
  invocation**. The process died when `wsl` returned.
- Two signals said so and were passed over: `echo "pid $!"` printed an empty
  pid, and the output file stayed **0 bytes**.
- Liveness was then "confirmed" with `pgrep -f bitbake`, **which matches its
  own command line** — the shell running the check contains the word it
  searches for. That same self-match left a waiting loop running forever.

**What caught it was checking which source the build compiled, not whether
tasks succeeded.** That check existed because shared-state reuse can report
total success while rebuilding nothing, and it found a different fault than
the one it was aimed at:

```
HEAD:   c0b3550...     wanted: f64ada7...
len = FIXED_PACKET_LEN;
```

Re-run in the foreground of a tracked task, so the process is owned by
something that reports its exit rather than inferred from a process list.

### The module, verified three ways

`rm_work` deletes a recipe's source once it finishes, so the first
verification could only report "no git checkout" — not a wrong revision. The
module binary survives, and the source restores with one task:

```
log.do_fetch    11-28 17:26:18      log.do_compile  11-28 17:26:19
log.do_unpack   11-28 17:26:18      log.do_install  11-28 17:26:24

x8h7_drv.ko  21096 bytes  17:26:24
  vermagic: 6.1.24-lmp-xeno4 SMP preempt mod_unload aarch64
  packet-dump strings present: 2
  the out-of-sync message: Out of sync %04X %04X
  Transaction length is zero: 1

HEAD:   f64ada7055653de752b9d3f2a2a871b0448ba03c
wanted: f64ada7055653de752b9d3f2a2a871b0448ba03c   MATCHES
payload length line:  len = max(hdr->size, spidev->x8h7_txl);
calls to the transfer helper: 3
X8H7_PKT_SIZE 1024
```

`Out of sync %04X %04X` and `Transaction length is zero` exist only on the
two-phase path, so the binary itself is evidence independent of the checkout.

### What the frame-layout reference at the top of this file now describes

That section states `X8H7_PKT_SIZE` is 248 and a subframe payload caps there.
**That is a property of `c0b3550` and not of the protocol.** It stays until
the new image is running and the figure is re-measured on the board, because
editing it now would replace a measured number with an expected one.

---

## 2026-11-29 — one reboot, and everything today changed is still in force

Today changed four layers that each have a different way of not surviving a
restart, so the test is one reboot with every value taken before and after and
compared. **Taken before as well as after**, because "it was already like
that" would otherwise pass as "it survived".

```
what                   before                             after
  running root         /dev/mmcblk2p3                     /dev/mmcblk2p3
  kernel cmdline       console=... root=/dev/mmcblk2p3     same
  partitions           p1:16384:170392 p2:196608:8388608   same
                       p3:8585216:8388608 p4:16973824:13602816
  avahi allow-iface    allow-interfaces=eth0              same
  avahi ipv6           use-ipv6=no                        same
  avahi aaaa           publish-aaaa-on-ipv4=no            same
  resolved protocols   -LLMNR -mDNS                       same
  avahi name           Host name is portenta-x8.local.    same
~ avahi conflicts      1                                  0
  dispatcher present   0755-and-executable                same
  arp_ignore / announce  1 / 2                            same
  statusd size         55828                              same
  x8status             active                             same
  interfaces           eth0=...87/22 wlan0=...100/22      same
  env rootpart         3                                  3
  env rootdev          2                                  2
  env bank_known_good  3                                  3
  env rootdev_good     2                                  2
  env bank_pending     (unset)                            (unset)
  env bootcount        0                                  0
  env k_path           /boot/Image-6.1.24-lmp-xeno4       same
  env dtb_path         /boot/devicetree/arduino_portenta-x8.dtb   same
~ uptime seconds       5220                               42
~ page median ms       35                                 32
  name resolves        6 of 6, IPv4                       6 of 6, IPv4

it rebooted: uptime 5220s -> 42s
```

Four things in that table are the point of it:

- **The board came up on bank 3**, which means the loader read its selection
  from the stored environment and loaded the kernel and device tree out of the
  bank's own filesystem with `ext4load` — the confirmed bank surviving a cold
  start rather than only a tested one.
- **`avahi conflicts` went 1 to 0.** The 1 was from the boot before the fix;
  this boot had none. The rename was a boot-time race between two interfaces
  and it did not recur.
- **The dispatcher logged nothing this boot**, which is the designed quiet
  case rather than an absence of wiring. `allow-interfaces` was already `eth0`,
  so the idempotence check skipped the restart — and that check is the reason
  the name does not flap on every interface event during boot. Its firing was
  proved separately by removing the carrier.
- **The name resolves 6 of 6, IPv4 only**, so both responder settings and the
  record-publishing setting all came back from `/etc`.

### The one failed unit, which is the vendor's and not new

```
ModemManager.service loaded failed failed Modem Manager
  modem_off.sh[429]: Env file /var/run/arduino_hw_info.env not found
  ModemManager.service: Control process exited, code=exited, status=1/FAILURE
```

A vendor pre-start script looking for a file this image never creates. It has
failed on every boot in the journal, there is no modem on this board, and
nothing in this session touched it. Recorded so it is not read as fallout from
today.

---

## 2026-11-29 — the status page gathered everything twice, which was the larger half of its cost

Each page load took about 1.5 s. The expensive part was not any one probe.

### Timed by importing the module on the board and calling each gather

Guessing would have found the wrong thing twice over. The first guess was the
toolchain inventory, which probes 24 tools; measured on the board it costs
168 ms of command launches, nowhere near the total. So each gather was timed
individually:

```
function           ms (three runs, median last)
  interfaces       median 14      services       median 55
  routing          median  7      toolchains     median 319
  resolvers        median  1      coprocessor    median 302
  wireless         median 17      reflash_state  median 37
  thermal          median  1

  sum of medians   752 ms
  report_lines()   736 ms
  page()          1492 ms
```

**`page()` cost almost exactly twice the sum.** `report_lines()` gathers every
section to build the report text, and `page()` then called every section
*again* for the HTML tables — `interfaces`, `routing`, `services`,
`toolchains`, `coprocessor`, `thermal`, each a second time. The duplicate was
the larger half of the cost, and no amount of making an individual probe
faster would have found it: every one was already as fast as the thing it
asks.

### The two expensive probes, and what each actually answers

- **`toolchains` 319 ms** answers *what does this image contain*. It cannot
  change while the image is running, and it was being re-measured on every
  request.
- **`coprocessor` 302 ms** is the kernel blocking on the inter-chip link and
  returning a timeout. The code already knows this: the attribute is answered
  over a link whose driver speaks a different framing than the resident
  firmware, so the read is done in a thread with a 2 s deadline *because it is
  expected to fail*. It is the most expensive item on the page and the one
  least likely to have changed.

### Three lifetimes, each taken from what the value answers

| kept | for | why |
|---|---|---|
| 5 s | addresses, routes, resolvers, wireless, services, temperature, reflash state | long enough that one request gathers once instead of twice, shorter than the page's own 10 s refresh |
| 30 s | the coprocessor read | the most expensive probe and the least volatile; its age is printed |
| 60 min | the tool inventory | answers what the image contains; its age is printed |

**Anything kept longer than the refresh says how old it is.** A page that
presents a kept answer as a current one is the defect this file keeps
recording in other costumes, so the two long-lived sections carry their age:

```
toolchain  8 of 24 probed tools present (measured 23s ago)
Interpreters, compilers and build tools (measured 23s ago)
STM32H747 coprocessor (measured 24s ago)
live figures kept 5s, the coprocessor read 30s, the tool inventory 60m,
and anything older than this page says so
```

The value is computed outside the lock on purpose: two requests arriving
together may both compute it, which is harmless for read-only probes, where
holding a lock across a 300 ms kernel read would make every request wait for
whichever arrived first.

### Measured on the board, before and after, against the running service

```
-- BEFORE --
  11661 bytes, [1469, 1477, 1505, 1519] ms, median 1506
-- AFTER --
  11837 bytes, [20, 20, 21, 23, 24, 775] ms, median 23
```

```
/          10630 bytes   median    28 ms   fastest   16   slowest   50
/whoami     3756 bytes   median    27 ms   fastest   13   slowest  135
```

**1506 ms to 28 ms.** The 775 ms outlier is the honest cold case — the first
request after a restart fills every cache, and one request in twelve pays for
whichever lifetime has just lapsed.

### What is NOT the page, and was nearly blamed on it

Fetched by name rather than by address the same page takes about 477 ms, and
that difference is this host's resolver, not the board:

```
by address   median  28 ms
by name      median 477 ms
```

Multicast resolution measured 20 ms earlier in repeated back-to-back calls,
which were cache hits; a cold lookup costs around 450 ms here. A browser
holding a connection and caching the answer does not pay it per request. It is
recorded so the next person timing this page does not attribute it to the
page.

### Fourteen selftest cases, each shown to fire

Added to the service's own selftest, because every way of getting this wrong
leaves a page that still renders: a cache that never hits leaves the duplicate
in place, one that never expires serves yesterday's answer as today's, and one
that reports no age presents a kept value as fresh.

```
toolchains gathered without being kept     -> 2 failure(s)
     FAIL toolchains is gathered without being kept, so the report and the page would each pay for it
     FAIL the tool inventory is kept no longer than the page refresh, which is the case this was written for
tool inventory kept only as long as the refresh -> 1 failure(s)
age never reported                         -> 2 failure(s)
     FAIL a 42-second-old value was not reported as such: ''
     FAIL a two-hour-old value was not reported in minutes: ''
nothing planted                            -> 0 failure(s)
```

The service's selftest was run on the board before the restart, and the
previous copy is kept beside it as `statusd.py.prev`:

```
# cache: 14 case(s), 0 failure(s)
# report is 70 lines, 4343 bytes
# reference parser: schema 1.0005, speaks [1], 26 field(s), 3 block(s)
# RESULT pass
```

---

## 2026-11-29 — the board had renamed itself, and the name that answered was not multicast

Addresses are placeholders on the same terms as the dual-homing entry below:
documentation space (`192.0.2.0/24`, Request for Comments 5737) stands in for
the real subnet.

Reported by the owner as "the mDNS did not seem to work". It did not, and the
measurement said so against this repository's own recorded baseline of 10 of
10 at 39 ms:

```
resolving portenta-x8.local, 10 attempts
   1  192.0.2.87         6798 ms
   2  FAILED             6712 ms   gaierror
   ...
7 of 10 resolved
  fastest 6716 ms   median 6770 ms   slowest 6798 ms
192.0.2.87    open in 19 ms
```

The address was right and the board answered on it in 19 ms, so the fault was
in the lookup. Every attempt took the same ~6.7 s whether it succeeded or
failed, which is a timeout and not a lookup.

### The board had renamed itself, and said so

```
23:32:20  Server startup complete. Host name is portenta-x8.local.
23:32:38  Host name conflict, retrying with portenta-x8-2
23:32:40  Server startup complete. Host name is portenta-x8-2.local.
```

Confirmed by asking for both names:

```
portenta-x8-2.local    6/6 resolved   median    21 ms   -> 192.0.2.100 (wlan0)
portenta-x8.local      5/6 resolved   median  6754 ms   -> 192.0.2.87  (eth0)

http://portenta-x8-2.local:8080/  -> 10451 bytes
http://portenta-x8.local:8080/    -> URLError
```

**`portenta-x8.local` was not being answered by multicast at all.** The 6.7 s
is the multicast query timing out, after which something else answers. So the
name resolved, to the correct address, by a mechanism nobody chose — and the
status page URL built on it failed.

> **Correction, same session.** The paragraph above first named the router's
> unicast service as that something else. It is not, and two direct questions
> disproved it: `nslookup portenta-x8.local` against the configured resolver
> and against the local gateway both answer "Non-existent domain". The real
> second responder is identified two sections down. The guess was plausible,
> cost nothing to test, and was wrong.

**That is how this hid, and it caught me out in this session.** Earlier the
same day I tested the URL, saw it serve 10,329 bytes, and told the owner to
prefer the name because it was stable. The test passed for the wrong reason.
A name that resolves is not a name that is published: the two have to be
distinguished by asking what the responder claims, not by whether a lookup
returns something.

### The cause, and what it is not

```
eth0     192.0.2.87/22     metric 100
wlan0    192.0.2.100/22    metric 600
#allow-interfaces=eth0
```

With `allow-interfaces` commented out the responder publishes on every
interface, so one name went out on eth0 with `.87` and on wlan0 with `.100`.
Each announcement arrives on the other interface as a different address for
the same name, the responder reads that as a foreign host claiming it,
withdraws every record and renames.

**The earlier "one responder instead of two" fix is intact and is not this.**
`/etc/systemd/resolved.conf.d/10-mdns-to-avahi.conf` still sets
`MulticastDNS=no`, and exactly one socket is bound to port 5353. This is a
second, distinct consequence of the dual-homing whose *first* consequence was
already fixed: the address-resolution entry below stopped the board answering
for an address configured on another interface, which kept sessions from
dropping. Nothing covered the name. One mitigation does not imply the other,
and the second only showed up when a lease moved between interfaces.

### The fix keeps both the stable name and the fallback

Pinning the responder to the wired interface alone removes the conflict and
removes the name whenever the wired carrier drops — which is the one condition
the wireless path exists for, and the requirement that already ruled out
switching the wireless profile off. So the allowed interface follows the
carrier:

```
/etc/avahi/avahi-daemon.conf                      allow-interfaces=eth0
/etc/NetworkManager/dispatcher.d/50-avahi-iface   0755, root:root
```

The script reads the configured value before writing and skips the restart
when it is already right. A restart withdraws and re-announces every record,
so a dispatcher firing on unrelated events would make the name flap, which is
the symptom it exists to cure.

Back at the baseline immediately:

```
10 of 10 resolved
  fastest 17 ms   median 21 ms   slowest 61 ms
  answers: {'192.0.2.87': 10}
```

### Proved by taking the carrier away, watched from off the board

The disconnect and restore are owned by init, because the command that removes
Ethernet kills the session carrying it. The observation is from the host,
because asking the board what it publishes would mean reaching it, which is
the thing under test:

```
  t+91       192.0.2.100      WIRELESS
  t+141      192.0.2.100      WIRELESS
  t+154      192.0.2.87       wired
  t+194      192.0.2.87       wired
what was seen: {'wired': 7, 'WIRELESS': 13}
```

```
00:22:59  avahi-iface: eth0 down: publishing on wlan0 (was 'eth0'), restarting
00:25:29  avahi-iface: eth0 dhcp4-change: publishing on eth0 (was 'wlan0'), restarting
conflicts since the pinning: 0
```

The name followed the carrier to the wireless path and came back, keeping
`portenta-x8.local` across all three restarts.

**The restore event was `dhcp4-change`, not `up`.** The script handles both,
which is the only reason it recovered — a dispatcher written for `up` alone
would have left the board publishing on wireless after Ethernet returned, a
state that works and is wrong, and would be found only the next time the
wireless path went away.

Both files are in the state bundle now, so a reflash reproduces them:

```
  ok     ifpin       1806 bytes  ae7a72967781e654
  ok     ifswitch    2690 bytes  b508f621a8eb046a
# 9 file(s) matched, 0 problem(s)
```

`tools/50-avahi-iface` in the repository hashes to the same `b508f621a8eb046a`
as the captured copy, so a restore writes what the board is running.

### The second responder, which spoke the other protocol

With the name stable at 21 ms, browsing it still took 3.5 seconds. Two costs,
and separating them took measuring the address directly:

```
192.0.2.87           10452 bytes in   1468 ms     <- the page generating itself
portenta-x8.local    10452 bytes in   3537 ms     <- plus ~2.1 s

getaddrinfo order:  IPv6 2001:db8::1009 first, then IPv4 192.0.2.87
```

An IPv6 address was offered first, the client waited on it and fell back. The
first guess — that the responder was advertising it — was tested by setting
`use-ipv6=no`, and the address was still offered after a cache flush and a
full record lifetime. The next two guesses, the configured resolver and the
local gateway, were each disproved by asking them directly.

**What was answering: systemd-resolved's link-local responder.**

```
Protocols: +LLMNR -mDNS
/proc/net/udp    00000000:14EB uid 993        (5355, IPv4)
/proc/net/udp6   ...:14EB       uid 993        (5355, IPv6)
LLMNR: eth0 yes, wlan0 yes, Global yes
```

**The earlier "one responder instead of two" fix named one protocol and the
responder speaks two.** `MulticastDNS=no` was set; `LLMNR` was left at its
default of yes. So resolved stopped answering multicast queries and went on
answering link-local ones, on every link, for the system hostname, with every
address the system has — including the global IPv6 address on each interface.

That is what hid the rename. Avahi had given the name up, and the name went on
resolving through the responder nobody had turned off. **A name that resolves
is not a name that is published, and only one of those was being checked.**

`LLMNR=no` added to the same drop-in, which now explains both halves:

```
Protocols: -LLMNR -mDNS
```

### And one more setting that looked right and was not

With both responders apparently restricted to IPv4, the IPv6 address was
*still* offered. `use-ipv6=no` stops the responder **joining** the IPv6
multicast groups — its log shows only `eth0.IPv4` afterwards — and it goes on
publishing the host's IPv6 addresses as AAAA records over the IPv4 transport,
because that is a separate option which defaults to yes:

```
54:#publish-aaaa-on-ipv4=yes
55:#publish-a-on-ipv6=no
```

Setting `publish-aaaa-on-ipv4=no` is what actually removed it:

```
addresses offered: [('IPv4', '192.0.2.87')]
families: ['IPv4']
resolution: 8/8, median 20 ms
http://portenta-x8.local:8080/  10455 bytes in 1922 ms
```

Three settings in force, each for a reason that was measured rather than
assumed:

| setting | what it stops |
|---|---|
| `allow-interfaces=eth0` | one name announced with two addresses, which the responder reads as a foreign claim |
| `use-ipv6=no` | joining the IPv6 multicast groups on an interface whose IPv6 does not complete from here |
| `publish-aaaa-on-ipv4=no` | advertising those addresses over the IPv4 transport anyway |

**The remaining ~1.5 s is the status page generating itself**, measured by
fetching the address directly, and has nothing to do with naming. It is not
addressed here and is recorded as its own open item.

---

## 2026-11-28 — bank 3 activated and booted, with the kernel loaded out of a bank by `ext4load`

Image 1007. First attempt, first boot.

### What was new about this boot

Every boot before it loaded the kernel and the base device tree with
`fatload` from the boot partition. With `k_path` and `dtb_path` set, the chain
takes its other branch and uses **`ext4load` against the bank's own
filesystem** — a command whose presence was checked in the loader binary
first, because it had never been executed here:

```
ext4load     present, 1 occurrence(s)
ext4ls       present, 1 occurrence(s)
load binary  present: load binary file from a Ext4 filesystem <interface> [<dev[:part]> [addr ...
```

`bootlimit` was set to 1 for the attempt, for the reason the card boot
established: the revert counts boot ATTEMPTS, and a board stopped in the
loader does not attempt anything again by itself, so `bootlimit` decides how
many power cycles a recovery costs.

### What `activate` wrote, and what came back

```
trial bank    p3   kernel /boot/Image-6.1.24-lmp-xeno4
fallback bank p2   kernel /boot/Image-6.1.24-lmp-xeno4

  the selection as stored
    rootpart         3          bank_pending     3
    rootdev          2          bootcount        0
    bank_known_good  2          k_path           /boot/Image-6.1.24-lmp-xeno4
    rootdev_good     2          dtb_path         /boot/devicetree/arduino_portenta-x8.dtb
                                k_path_good      /boot/Image-6.1.24-lmp-xeno4
                                dtb_path_good    /boot/devicetree/arduino_portenta-x8.dtb
```

```
running root:        /dev/mmcblk2p3
kernel command line: console=ttymxc2,115200 earlycon=ec_imx6q,0x30880000,115200 root=/dev/mmcblk2p3 rootwait rw
    bootcount        1
```

So the bank switch works end to end: the selection is read from the stored
environment, the kernel and device tree come out of the selected bank's own
ext4 filesystem, the root argument names that bank, and the trial counter
advanced to 1 and persisted.

### The fallback is still intact, which is the half that matters

A bank on trial is only as good as the bank it can return to, so bank 2 was
checked from inside bank 3 — unmounted, and read without being written:

```
bank 2 is not mounted
  Pass 5: Checking group summary information
  root: 10035/499712 files (0.2% non-contiguous), 182950/1048576 blocks
```

Identical counts to the clone taken from it, and `e2fsck -n` clean.

```
/dev/root       3.9G  573M  3.2G  16% /
ID=lmp-base
NAME="Linux-microPlatform Base (no ostree)"
```

### Confirmed, which closes the cycle

```
before:  bank_known_good  2    bank_pending  3    bootcount  1
         rootdev_good     2    rootpart      3    rootdev    2

p3 confirmed and is now the fallback. The other bank still holds the previous system.

after:   bank_known_good  3    bank_pending  <unset>    bootcount  0
         rootdev_good     2    rootpart      3          rootdev    2
         k_path_good      /boot/Image-6.1.24-lmp-xeno4
         dtb_path_good    /boot/devicetree/arduino_portenta-x8.dtb

selected bank p3, fallback p3
No bank is on trial.
```

So every verb in the cycle has now run on hardware: `clone-bank`, `activate`,
the trial boot, the automatic revert, and `confirm`. The next update targets
p2, and if it fails the loader returns to p3.

**`confirm` was changed first, because it wrote three of the four variables
that make up the fallback record.** `rootdev_good` was left alone, on the
reasoning that both banks are on the eMMC so it could not be wrong. It can
be: a card excursion sets `rootdev` to the card, and a stale `rootdev_good`
would leave a fallback naming the card with a bank's partition number — a
device with no such partition. `confirm` has already established that the
running root is on the eMMC by the time it writes, so that is the value, and
all four are written together now.

**What `confirm` checks here is thinner than what a real update needs**, and
that is a property of this rehearsal rather than of the design. Bank 3 is a
byte-identical copy of bank 2, so there is nothing in it whose health could be
tested: the gate verifies that the running root IS the bank on trial, which is
the one thing that distinguishes "the bank booted" from "the upload returned
success". An update carrying new content would gate on that content answering
for itself.

### Left on trial on purpose, until it was confirmed

`bootlimit` was put back to 3 and the trial was **not** confirmed, because
that is what activation means:

```
selected bank p3, fallback p2
A BANK IS ON TRIAL: p3, with bootcount 1 of bootlimit 3.
The running root IS the bank on trial, so `confirm` would accept it.
```

Three more boots without a confirmation and the loader returns to bank 2 by
itself — the behavior already observed firing in the four-boot rehearsal. The
two banks are byte-identical copies, so nothing distinguishes them except the
device path: `/proc/cmdline` and `findmnt` are the only evidence of which one
is running, and they agree.

---

## 2026-11-28 — bank 3 filled from bank 2, and three defects that made `activate` unable to succeed

Image 1007.

### Why bank 3 holds a copy rather than the factory image

The bank artifact extracted earlier came from the vendor factory image, which
is an ostree deployment: no `/usr`, `/bin` or `/sbin` at its top level and no
`/boot/Image`. A bank filled from it would be selected, fail to load a kernel,
and fall back. The running root is the only filesystem on this bench that this
loader configuration is known to boot, so `clone-bank` copies it.

### The copy is from a live source, so it is not verified as a byte-for-byte one

`write` hashes the whole bank against the image it was given, which is sound
for a file that cannot change underneath it. The source here is the mounted,
running root: blocks read early can be superseded while later ones are still
being read, so a digest of the two devices would differ for a copy that is
perfectly good. Reporting that as a mismatch would be a measurement of the
method rather than of the result.

Three different checks instead, each answering a different way to fail:

```
checking the copy
  root: recovering journal
  root: 10035/499712 files (0.2% non-contiguous), 182950/1048576 blocks
  e2fsck exit 0
  a second pass, read-only:
  root: 10035/499712 files (0.2% non-contiguous), 182950/1048576 blocks

the loader's kernel path inside p3: /boot/Image-6.1.24-lmp-xeno4
its base device tree:                /boot/devicetree/arduino_portenta-x8.dtb

  files in the copy:    8429
  files in the source:  8429
  /etc/os-release                              matches
  /boot/Image-6.1.24-lmp-xeno4                 matches
  /usr/lib/systemd/systemd                     matches
  /dev/mmcblk2p3      3954   573      3200  16% /run/x8bank-clone
```

`recovering journal` is the expected cost of copying a mounted filesystem, and
is why the check runs at all. The kernel path check is the same one `activate`
applies, so a bank that passes here is one `activate` will accept.

**The copy carries the source's filesystem identifier and nothing on this
board can change it** — `tune2fs` is absent. Two filesystems now share one,
which this loader configuration tolerates only because it selects a root by
device path and never by identifier. Anything added later that resolves a root
by identifier would find two and pick one.

### `activate` had never worked, and the reason was hidden by its own error

The first `activate --dry-run` after the carve refused, and refused about the
bank that was certainly fine:

```
REFUSED: the RUNNING bank p2 has no resolvable kernel (no kernel found at
/boot/Image in p2), so there would be nothing to fall back to.
```

`/boot/Image` is plainly there. The lookup mounts a bank read-only to inspect
it, and the running bank cannot be mounted a second time:

```
-- /boot/Image on the running root, which IS p2 --
lrwxrwxrwx 1 root root 22 Mar  9  2018 /boot/Image -> Image-6.1.24-lmp-xeno4
/boot/Image-6.1.24-lmp-xeno4

-- link 1: can p2 be mounted a second time, read-only? --
mount: /run/diag2: /dev/mmcblk2p2 already mounted on /.
mount exit 32
  readlink: readlink exit 1

-- the same on p3, which is NOT mounted --
mount exit 0
/run/diag3/boot/Image-6.1.24-lmp-xeno4
readlink exit 0
```

**Three defects, and the second is what kept the first invisible:**

- **The running bank was inspected by mounting it.** `activate` looks the
  running bank up to record a fallback, so it could never succeed on any
  board. A verb that had been written, reviewed and never run.
- **The lookup's shell chained everything with `&&` and ended in `rmdir`**, so
  the exit status handed back was always `rmdir`'s - zero - and a mount that
  failed arrived at the caller as "no kernel found in this bank". A wrong
  diagnosis for a different cause, pointing at the filesystem's contents when
  the filesystem had never been read.
- **The root was read as a partition number with its device discarded.**
  `root=/dev/mmcblk1p2` and `root=/dev/mmcblk2p2` both returned 2, so a board
  running from the card looked like a board running from bank 2 - and the
  tools that decide which bank to overwrite from that answer would have
  written the eMMC's bank 3 as the idle half of a pair the board was not
  booted from.

Fixed: the running bank is read through `/`, every failure reports itself by
its own exit status, and the root is parsed as a device and a partition. The
parsing moved into a pure function so it is testable without a board, with
nine cases - four of them roots that must be refused rather than guessed - and
the gate was proved against the original behavior:

```
planted: the partition-only parse; exit 1
  FAIL parse_root('root=/dev/mmcblk1p2 rootwait rw') gave (None, 2), not (1, 2)
  FAIL a root on the card and a root on the eMMC parse the same, which is the defect this checks for
```

`activate` now resolves both halves:

```
trial bank    p3   kernel /boot/Image-6.1.24-lmp-xeno4
fallback bank p2   kernel /boot/Image-6.1.24-lmp-xeno4
```

It also writes `rootdev` and `rootdev_good` explicitly now, rather than
leaving the device to the guard's default, and refuses outright when the
running root is not on the eMMC.

### The commit gate refused a filesystem identifier, for the wrong stated reason

One of the new test cases used this board's real filesystem identifier as an
example of a root the parser must refuse. The pre-commit gate blocked it,
naming its last twelve hex digits as a bare hardware address. It is not one -
but the gate was right for a better reason than the one it gave: a filesystem
identifier names this unit as surely as an address does. The case needed only
a root that is not an mmcblk device, and now uses a placeholder.

---

## 2026-11-28 — the carve is done: the board booted from the card, the eMMC was repartitioned, and it booted back

Image 1007. The layout is installed on this unit.

### Booting the clone on the card

`bootlimit` was set to 1 for this one step, and the reason is a limit of the
revert worth stating plainly: **the count advances on boot ATTEMPTS, and a
board stopped inside the loader does not attempt anything again on its own.**
So the revert cannot recover a failed card boot without the power being
cycled, and `bootlimit` decides how many times. At 1, one power cycle returns
the board; at 3 it would take three.

`k_path` and `dtb_path` were left unset on purpose, so the chain loads the
kernel and device tree from partition 1 of `${rootdev}` — the card's own boot
partition, whose two files were already verified byte-identical to the eMMC's.
Setting `k_path` would have loaded the kernel out of the clone's ext4 instead,
a second unproven thing in a step that already had one.

```
  before    rootpart=2  rootdev=2  bank_known_good=2  rootdev_good=2  bank_pending=-  bootcount=-  bootlimit=3
  armed     rootpart=2  rootdev=1  bank_known_good=2  rootdev_good=2  bank_pending=1  bootcount=-  bootlimit=1

running root:        /dev/mmcblk1p2
kernel command line: console=... root=/dev/mmcblk1p2 rootwait rw
  after     rootpart=2  rootdev=1  ...  bank_pending=1  bootcount=1  bootlimit=1
(nothing from the eMMC is mounted)
```

First attempt, first boot. The trial was then cleared so the card boot would
persist through the resize, and `bootlimit` put back to 3.

GPT support was checked in the loader binary first, because the card is GPT
and the eMMC is MBR, so it was unproven on this loader: `Verify GPT`,
`*** ERROR: Invalid GPT ***`, `do_gpt` and the whole `gpt` command are in it.

### The procedure's shrink target was wrong, and would have corrupted the filesystem

Found before it was run. `cmd_carve` printed `resize2fs <part> 4230M`,
computed as the decimal megabyte figure for a bank minus a margin. **resize2fs
reads `M` as mebibytes.** A bank is 8388608 sectors — 4295 MB and 4096 MiB,
the same number said two ways — so 4230 MiB is 4435476480 bytes against a
partition of 4294967296: the filesystem would have been left 140 MiB **larger
than the partition it was about to be given**, with its last blocks lying
inside bank 3. It would have mounted and passed a check immediately
afterwards, and been corrupted by the first write to bank 3.

Now computed in the units the command takes, and gated. The gate was proved
against the exact value that shipped:

```
planted SHRINK_MIB = 4230 (the original formula)
# 28 check(s), 1 failure(s)
  FAIL the shrink target is 4230 MiB = 4435476480 bytes and a bank is 4294967296 bytes, so the filesystem would not fit the partition
```

### The carve

Target identified four ways before anything was written, because every
destructive command names a device and `dd` does not ask:

```
  running from              /dev/mmcblk1p2
  /dev/mmcblk2 size         15655239680
  disk signature            c631249d
  mounted from the eMMC     nothing
  partition 1 starts at     16384
```

```
== checking the filesystem ==
root: 10035/1811456 files (0.2% non-contiguous), 265348/3797504 blocks
  e2fsck exit 0

== shrinking it to 4000 MiB, with a bank at 4294967296 bytes ==
Resizing the filesystem on /dev/mmcblk2p2 to 1024000 (4k) blocks.
The filesystem on /dev/mmcblk2p2 is now 1024000 (4k) blocks long.

== verifying the shrink arrived, before anything is written ==
  the filesystem is now 1024000 blocks of 4096 = 4194304000 bytes
  a bank is                                  4294967296 bytes
  it fits, with 100663296 bytes to spare

== writing the 66 table bytes ==
  66 bytes, sha256 0105cfb4e2bd09e8
  staged on the board and hashed: matches
  66 bytes copied, 0.00300699 s, 21.9 kB/s
  read back byte for byte: matches
```

The verification between the shrink and the write is the step that matters:
the one state nothing recovers automatically is a table written while the
filesystem is still too large, so the write is refused unless the shrink is
read back and found to fit.

```
Device         Boot    Start      End  Sectors  Size Id Type
/dev/mmcblk2p1 *       16384   186775   170392 83.2M  c W95 FAT32 (LBA)
/dev/mmcblk2p2        196608  8585215  8388608    4G 83 Linux
/dev/mmcblk2p3       8585216 16973823  8388608    4G 83 Linux
/dev/mmcblk2p4      16973824 30576639 13602816  6.5G 83 Linux

== growing the filesystem into its new partition ==
  Resizing the filesystem on /dev/mmcblk2p2 to 1048576 (4k) blocks.
root: 10035/499712 files (0.2% non-contiguous), 182950/1048576 blocks
  e2fsck exit 0
  /dev/mmcblk2p2  3.9G  573M  3.2G  16% /run/fin
  bin boot dev etc
```

`blockdev --rereadpt` answered `Device or resource busy` — the card was
booted from the same controller — but `partx -u` created the new device nodes
and `sfdisk` read the table back, so the kernel saw it either way.

### And back onto the eMMC

No trial was armed for the return, because `rootdev` 2 with `rootpart` 2 is
the known-good selection the revert itself falls back to: arming one would
mean a failure reverting to the configuration it was already using.

```
running root:        /dev/mmcblk2p2
kernel command line: console=... root=/dev/mmcblk2p2 rootwait rw
/dev/root       3.9G  573M  3.2G  16% /
mmcblk2     14.6G
|-mmcblk2p1 83.2M vfat
|-mmcblk2p2    4G ext4   /
|-mmcblk2p3    4G
`-mmcblk2p4  6.5G
```

```
  p2  start       196608       8388608 sectors    4295.0 MB
  p3  start      8585216       8388608 sectors    4295.0 MB
  p4  start     16973824      13602816 sectors    6964.6 MB
  -> two banks present
selected bank p2, fallback p2
```

### What the carve did not finish, and why

**Partition 4 has no filesystem.** The procedure's step 8 assumed `mkfs.ext4`
was present on the card image and absent from the installed one. The card here
does not carry the vendor image — it carries a clone of the installed system,
made because the factory image turned out to be an ostree deployment this
chain cannot boot — so whatever is missing from the installed system is
missing from the card too:

```
  mkfs.ext4    ABSENT
  mke2fs       ABSENT
  tune2fs      ABSENT
  dumpe2fs     ABSENT
```

So the data partition exists and is empty, and nothing on this board can give
it a filesystem. It is not on the path for the bank work. The same absence
means **a bank's filesystem can only ever be written as a whole image**, which
is what the design already does, and that **a duplicate filesystem identifier
cannot be changed** once bank 3 holds a copy of bank 2 — tolerable here only
because the chain selects a root by device path and never by identifier.

---

## 2026-11-28 — the two-bank chain is live in the stored environment, and the automatic revert has been seen firing

Image 1007. `tools/x8bank.py install-env` wrote 20 variables into the stored
loader environment, each read back and compared, `bootcmd` last:

```
20 variable(s) to write, bootcmd last
  bootlimit            ok
  bg_rootpart          ok
  bg_rootdev           ok
  ...
  bootcmd_args         ok
  bootcmd              ok
WROTE 20 variable(s), each read back and compared.
```

`bootcmd` goes last because every other variable is inert until `bootcmd`
names it, so a failure part way through leaves the previous chain running.

### The chain ran, and the first reading of the evidence was wrong

The check was to reboot and look for the six variables `bootcmd_bankguard`
defaults. Four of them came back still unset:

```
AFTER the reboot
  rootpart         <unset>    (unchanged)
  rootdev          <unset>    (unchanged)
  bank_known_good  <unset>    (unchanged)
  rootdev_good     <unset>    (unchanged)
  ovldev           2          (unchanged)
  ovlpart          2          (unchanged)
  kernel command line: console=... root=/dev/mmcblk2p2 rootwait rw
  running root:        /dev/mmcblk2p2
```

The script called that a partial run, on the strength of `ovldev` and
`ovlpart` being set — **and those two were already 2 before the reboot**, as
the stock values. They are no evidence at all, and counting them nearly
produced the conclusion that the chain half-executed.

The real evidence is in the same capture. The kernel booted
`root=/dev/mmcblk2p2`, and the installed `bootcmd_args` builds that string
from `${rootdev}` and `${rootpart}`:

```
bootcmd=run bootcmd_bankguard; run bootcmd_bankcount; run bootcmd_ovl_auto_detect; run bootcmd_dtb; run bootcmd_ovl; run bootcmd_args; run bootcmd_load_k; run bootcmd_saveenv; run bootcmd_run
bootcmd_args=setenv bootargs console=${console} root=/dev/mmcblk${rootdev}p${rootpart} rootwait rw
```

Both are empty in the stored environment, so a command line naming
`mmcblk2p2` could only come from a boot in which something set them to 2 —
and `bootcmd_bankguard` is the only thing that does. **The chain ran.** Had it
not, `bootcmd_args` would have produced `root=/dev/mmcblkp2` and the board
would not have come up at all.

### Why the guard's defaults are not persisted, and why that is correct

```
envsave=1
carrier_name=breakout
old_carrier_name=breakout
is_on_carrier=yes
```

`bootcmd_saveenv` saves only when `envsave` is 1, and `envsave` is set by the
vendor's `set_envsave`, which `bootcmd_ovl_auto_detect` runs: with
`old_carrier_name` equal to `carrier_name` it sets `envsave` to 0. So an
ordinary boot on an unchanged carrier does not write the environment, which is
the vendor keeping flash writes off the every-boot path.

The one boot previously seen saving had `bootcmd_ovl_auto_detect` replaced by
a probe, so `set_envsave` never ran and `envsave` stayed 1. That is the whole
discrepancy.

**This is why `bc_count` ends with its own `saveenv` rather than leaning on
`bootcmd_saveenv`.** A counter that depended on the conditional save would
stop counting on precisely the boards where the carrier has not changed, which
is every board in normal service. The guard's defaults need no persisting —
they are recomputed every boot.

### The automatic revert, four boots, observed rather than written down

Armed by setting `bank_pending` with the bank selection left at its defaults,
so every boot was an ordinary boot of the running system and still took the
counting path:

```
  armed      bootcount=-  bank_pending=1  rootpart=2  rootdev=2  bank_known_good=2  rootdev_good=2  k_path=-
boot 1
  after      bootcount=1  bank_pending=1  rootpart=2  rootdev=2  bank_known_good=2  rootdev_good=2  k_path=-   root=/dev/mmcblk2p2
boot 2
  after      bootcount=2  bank_pending=1  rootpart=2  rootdev=2  bank_known_good=2  rootdev_good=2  k_path=-   root=/dev/mmcblk2p2
boot 3
  after      bootcount=3  bank_pending=1  rootpart=2  rootdev=2  bank_known_good=2  rootdev_good=2  k_path=-   root=/dev/mmcblk2p2
boot 4
  after      bootcount=1  bank_pending=-  rootpart=2  rootdev=2  bank_known_good=2  rootdev_good=2  k_path=-   root=/dev/mmcblk2p2
  the trial cleared itself on this boot
```

`setexpr` increments and persists, `test -gt` does not fire early, and past
`bootlimit` `bc_revert` clears the trial, puts the selection back to the
known-good bank and device, clears the kernel path and resets the count — with
no tool and no operator. The guard's four defaults also appear from boot 1
onward, because `bc_count`'s save writes whatever the guard decided.

A first attempt at this reached the post-revert state during a gap in
communications. That end state is one only `bc_revert` writes — `bootcount` of
1 with `bank_pending` cleared, where the rehearsal's own cleanup sets
`bootcount` empty — but an end state that matches is not the same as watching
the transition, so it was re-run from the arming step and the sequence above
is the observed one.

### A name that will not resolve is not a board that did not boot

The gap had a cause worth recording. The board stopped answering on its name
AND on the address it had held all session, and the gateway answered
`Destination host unreachable` for that address — which reads exactly like a
board that failed to come up. Addresses here are rewritten into documentation
space and the hardware address is a placeholder, with the shape kept:

```
Ping request could not find host portenta-x8.local.
Reply from 192.0.2.55: Destination host unreachable.
```

It had taken a new lease. Found in the host's own neighbor table by the
board's hardware address, which is the one identifier a new lease does not
change:

```
  192.0.2.87          AA-BB-CC-11-22-33     dynamic
```

The reconnection logic now reads that table and tries every address the board
answers at, and reports which one worked. Chasing a boot failure that had not
happened would have been the expensive version of this.

The rewriting is not cosmetic. The real values are a live bench address and
the board's own generated hardware address, and this repository is swept for
both before anything is published — the hardware address especially, because
it is this board's only stable network identity and it exists in exactly one
place, the environment on its boot partition.

---

## 2026-11-28 — RETRACTION: there was no truncation. The capture had been sorted, and /uEnv.txt is inert on this board

Image 1007. This entry retracts the two entries below it and replaces what
they concluded. It is the important one.

### The truncation was an artifact of my own capture

The two entries below rest on a comparison of the stock `uEnv.txt` against
the loader's stored environment, variable by variable, which appeared to show
every multi-line value stored as its first physical line alone. **That
comparison was invalid.** The capture it used was passed through `sort`.

Values in this environment contain embedded newlines, so sorting moved every
continuation line away from the variable it belongs to — leading whitespace
sorts ahead of letters, so all of them went to the top of the file:

```
=== first 14 lines of the capture ===
                              setenv overlays $som_ovl $breakout_ovl $
                              setenv overlays $som_ovl $max_ovl $
                              setenv overlays $som_ovl $rasp_base_ovl $
                            fi $
                            fi $
                            fi $
                            if test "${carrier_name}" = "breakout"; then $
...
=== how many lines start with whitespace ===
57
=== is it sorted? ===
YES, the file is in sorted order
```

Re-captured with no filter, one multi-line value verbatim:

```
captured 8551 bytes, 160 lines
  lines that begin a variable:      103
  lines that continue one:          57

|set_envsave=if test "${is_on_carrier}" = "yes"
|              if env exist old_carrier_name; then
|                if test "${carrier_name}" = "${old_carrier_name}"; then
|                  setenv envsave 0
|                else
|                  setenv envsave 1
|                fi
|              else
|                setenv old_carrier_name $carrier_name
|                setenv envsave 1
|              fi
|            else
|              setenv envsave 0
|            fi
14 physical lines in that one value
```

**`env import -t` honors the vendor's continuations exactly as intended**, the
backslash becoming a newline. Four claims in the entries below are therefore
wrong, and each had consequences:

- *"The loader keeps one line per variable."* No. It keeps the whole value.
- *"The previous boot configuration would have hung the board unrecoverably."*
  No. It would have worked. The rewrite it justified was not needed.
- *"The vendor's carrier detection never runs on this board."* No. It runs,
  which is where the stored `overlays` and `envsave` come from.
- *"The overlay loop never applies an overlay."* No. It is intact and runs —
  and acting on that claim removed the overlay loop from this project's own
  boot chain, which would have silently stopped applying overlays the first
  time that chain became active.

The 57 continuation lines were in the capture the whole time, at the top of
the file, where nothing would make me look. **This is the same failure this
file already records twice in other costumes: a check or a capture that
reports truthfully about itself and not about the board.** The specific lesson
to carry: a capture of values that may contain newlines must never be sorted,
filtered or line-counted, and a comparison between a sorted file and an
unsorted one is a comparison of two orderings.

### What the same probe did establish, by direct measurement

One boot, three questions, with the kernel command line as the channel
because there is no console on this unit. The probe replaced two values in
the **stored** environment — `bootcmd_ovl_auto_detect`, which is first in the
stored chain, and `bootcmd_args` — and cleared `extra_args` beforehand:

```
read back before the reboot:
  bootcmd_ovl_auto_detect  setenv extra_args x8probe.stored=1; if test "${probe_ne}" != ""; then setenv extra_args x8probe.stored=1 x8probe.ne=1; fi
  bootcmd_args             setenv bootargs console=${console} root=/dev/mmcblk${devnum}p2 rootwait rw ${extra_args}
  probe_ne                 1
  extra_args               <unset>

the kernel command line now:
  console=ttymxc2,115200 earlycon=ec_imx6q,0x30880000,115200 root=/dev/mmcblk2p2 rootwait rw x8probe.stored=1 x8probe.ne=1

stored extra_args after the boot: x8probe.stored=1 x8probe.ne=1
```

Both stored values were written back afterward, verified by read-back.

**1. THE STORED CHAIN IS WHAT RUNS, AND /uEnv.txt IS INERT ON THIS BOARD.**
Both tokens reached the kernel. The loader's built-in default `bootcmd` is
`fatload mmc ${mmcdev}:1 ${loadaddr} /boot.scr; source ${loadaddr}`, and
`boot.scr` is what imports `/uEnv.txt` — but a **stored** `bootcmd` replaces
the built-in default, and the stored `bootcmd` here is the chain itself. So
`boot.scr` is never sourced and `/uEnv.txt` is never read.

This is a latch, and it explains the whole afternoon. On the first boot after
an image is written the environment is absent, so the built-in default
applies: `boot.scr` runs, imports `uEnv.txt`, and the imported chain ends with
`bootcmd_saveenv`, which with `envsave=1` saves the imported environment —
`bootcmd` included. From the next boot onward the stored chain runs directly
and `uEnv.txt` is never consulted again. **The vendor's `uEnv.txt` is a
first-boot seed, not a per-boot configuration.** Editing it on a board whose
environment is already saved changes nothing, ever, with no error anywhere.

That is why installing a new `uEnv.txt` and rebooting four times produced no
observable change: the file was correct, verified by hash on the partition,
and irrelevant.

**2. `test ... != ...` WORKS.** `x8probe.ne=1` is in the command line, and it
is set only inside a `!=` branch. This matters because with `k_path` set the
kernel is loaded only through a `!=` branch.

**3. `saveenv` FROM THE BOOT SCRIPT WRITES.** `extra_args` was cleared before
the reboot, is set only by a command that runs during boot, and was stored
afterward. So the boot counter and the automatic revert are implementable: the
earlier entry's doubt about this is resolved, and it was resolved in the
affirmative.

The earlier arming of the counter did nothing for the plain reason that
nothing in the stored chain read `bank_pending` — the variables that read it
were in the file the loader never opens.

### What this changes about the design

The two-bank scheme moves into the **stored environment**, written with
`fw_setenv` and read by the loader at every boot, both of which are now
measured. `/uEnv.txt` keeps the same chain so that an erased or
checksum-failed environment re-seeds to the same behavior, which is the only
thing that path is for.

And the change set against the stored environment should be minimal rather
than wholesale: the stock `bootcmd_ovl`, `bootcmd_ovl_auto_detect`,
`set_envsave`, `bootcmd_saveenv` and `bootcmd_run` are working multi-line
values that need no edit. Per-bank overlays come from setting `ovldev` and
`ovlpart` alongside `rootdev` and `rootpart`, so the stock overlay loop is
pointed at the selected bank without being touched.

---

## 2026-11-28 — the new boot configuration is installed and the board boots; the loader reads its stored environment and has not been seen to write it

**Superseded by the retraction above.** The install and the read probe in this
entry stand. Its doubt about `saveenv` is resolved — it writes — and its
reading of the counter's silence is wrong: nothing in the chain that actually
ran read those variables.

Image 1007. Four reboots, every one of which came back.

**Installed, and verified by hash on the board rather than by the copy
returning success:**

```
generated 2156 bytes, 24 variables, sha256 cef414352b7d839f
what the new configuration reads and does not define:
  console    ttymxc2,115200 earlycon=ec_imx6q,0x30880000,115200
  devnum     2
  fdt_addr   0x43000000
  fdt_file   portenta-x8.dtb
  image      Image
  loadaddr   0x40400000
the stock file on the partition: saved
staged on the board and hashed: matches
installed and hashed:           matches
```

The stock file is kept beside it as `uEnv.txt.stock`, 2251 bytes, and the
whole partition was imaged before the carve, so there are two ways back.

### The loader reads the stored environment

This was assumed for a day and is now measured. The probe uses the kernel
command line as the observation channel, because `bootcmd_args` builds
bootargs from `${console}` and the loader is the only thing that reads the
stored value. A token was appended to the stored `console` with `fw_setenv`,
the board rebooted, and `/proc/cmdline` read back:

```
before:  console=ttymxc2,115200 earlycon=ec_imx6q,0x30880000,115200 root=/dev/mmcblk2p2 rootwait rw
after:   console=ttymxc2,115200 earlycon=ec_imx6q,0x30880000,115200 x8probe.read=1 root=/dev/mmcblk2p2 rootwait rw
```

The token reached the kernel. **So `uboot.env` on the eMMC boot partition is
the environment the loader loads, and `fw_setenv` from Linux is a working way
to put state into it.** The original value was written back.

It needed a probe at all because an unrecognized kernel parameter is the only
effect that is both visible from Linux and harmless: there is no console on
this unit.

### Arming the boot counter changed nothing, and two causes explain that

`bootcount` was set to 41 and `bank_pending` to 1, with `rootpart` left alone
so every load stayed the one the board performs today. Past `bootlimit` of 3
the boot script should have counted, reverted and saved. After the reboot:

```
variable         before                       after
   bootcmd        run bootcmd_ovl_auto_detec... run bootcmd_ovl_auto_detec...
   rootpart       <unset>                      <unset>
   bank_pending   <unset>                      1
   bootcount      <unset>                      41
   bg_rootpart    <unset>                      <unset>
   envsave        1                            1
```

Nothing moved, and the stored `bootcmd` is still the stock chain rather than
the one that was installed. **Two explanations remain and this does not
separate them:**

- the boot script's `saveenv` does not write, so the count rose in memory and
  was lost; or
- `/uEnv.txt` is not being imported at all, so the stock stored chain ran and
  there was nothing of ours to save.

A single boot separates them — an unconditional `saveenv` plus a probe
variable carried into bootargs through a `!=` test — and that boot has not
been taken yet.

### What the loader binary carries, read locally from the backup

Bounded to the loader's own extent in the partition. The first attempt
searched the whole partition and reported sixty crypto driver names, because
a 22 MB kernel sits in the same image and matches almost any short needle:

```
the loader occupies offset 23172584, searching 1604874 bytes
  version string: U-Boot 2022.04+fio+g605d0aa5c01
```

```
minimal test like      (present - cmd/test.c is compiled in)
setexpr                (present)
saveenv                (present)
exists name            (present - `env exist` is a real subcommand here)
```

```
Saving Environment to %s...
Unable to write "%s" from %s%d:%d...
** Unable to write file %s **
## Error: illegal character '='in variable name "%s"
import [-d] [-t [-r] | -b | -c] addr [size] [var ...] - import environment
Warning - %s, using default environment
## Resetting to default environment
```

Two things follow. **The save path for a FAT environment is compiled in** —
that `Unable to write "%s" from %s%d:%d` is the environment saver's own
failure message, so saving is present and can fail. And **`test` supports
`!=`**: its operator table is one static array holding `=` and `!=` in the
same function, so a binary with the command has both. That was listed
yesterday as an unproven construct; it is now as settled as a binary can make
it without executing, which matters because with `k_path` set the kernel is
loaded only through a `!=` branch and a `!=` that silently tests false loads
no kernel at all.

### Retraction: the truncation is evidence about the file's producer, and that is probably not `env import -t`

The entry below attributes the one-line-per-variable behavior to `env import
-t` at boot. **That attribution is more than was measured, and the evidence
here undercuts it.** The stored `uboot.env` was dated 1980 until a host-side
`fw_setenv` touched it, and after a reboot with the new file installed its
content was still the stock chain. So the stored environment is most likely
an artifact of the image build — a flat variable list assembled by the build
tooling from the vendor's `uEnv.txt` plus the board defaults, which is also
why it carries `overlays`, `carrier_name` and `envsave` that `uEnv.txt` never
defines. The truncation is then that tool's behavior, not the loader's.

**What survives the retraction, and it is the part that mattered:** whatever
produced the stored environment dropped every continuation, so a file written
with continuations is one whose tail is discarded by at least one tool in the
path, silently. A flat `name=value` list per line is correct under every
candidate producer, and that is what the rewrite and the four refusals in
`tools/x8bank.py selftest` now enforce. The conclusion stands; the mechanism
named for it does not, and the claim that the previous file would have hung
the board is now conditional on which tool truncates.

---

## 2026-11-28 — the loader keeps one line per variable, and the stock file's continuations are dead text

**FULLY RETRACTED the same day — see the retraction entry above.** There was
no truncation. The capture this entry compares against had been sorted, and
sorting a file whose values contain newlines separates every continuation
line from its variable. The loader stores multi-line values whole.

Kept because the reasoning is worth reading against its own refutation: it
was internally consistent, it had a verbatim capture behind every claim, and
it was wrong about all of them.

Image 1007, the installed no-ostree build. This was found while preparing to
install the two-bank boot configuration and it stopped that install.

The stock `/uEnv.txt` writes long values across several lines, each but the
last ending in a backslash. An earlier version of `tools/uEnv.x8bank.txt`
copied that style on the reasoning that the stock file relies on it. The
loader does not honor it.

The stock file was recovered from the pre-carve backup of the boot partition —
not read off the board, because the point was to compare the source against
the stored result and the backup is the source as it was when that result was
produced:

```
partition image: 87240704 bytes
  directory entry 'UENV    TXT' at [174400]
  directory entry 'BOOT    SCR' at [174176]
uEnv.txt text: offset 24940544, 2251 bytes
```

Its own text, as shipped:

```
set_envsave=if test "${is_on_carrier}" = "yes"; then \
              if env exist old_carrier_name; then \
                if test "${carrier_name}" = "${old_carrier_name}"; then \
                  setenv envsave 0 \
...
bootcmd_ovl=fdt addr ${fdt_addr}; fdt resize 0x${filesize}; \
            for ov in ${overlays}; do; \
              echo overlaying ${ov}... \
              ${ovlload} ${ovltype} ${ovldev}:${ovlpart} ${fdtovaddr} ${ovlpath}/${ov}.dtbo && \
              fdt apply ${fdtovaddr} \
            done
bootcmd_dtb=fatload ${devtype} ${devnum}:1 ${fdt_addr} ${fdt_file}
bootcmd_args=setenv bootargs console=${console} root=/dev/mmcblk${devnum}p2 rootwait rw
```

And the same variables as the loader stored them, every value read with
`fw_printenv` into the pre-carve capture:

```
set_envsave                set_envsave=if test "${is_on_carrier}" = "yes"; then
bootcmd_ovl_auto_detect    bootcmd_ovl_auto_detect=if env exist carrier_custom; then true;
bootcmd_ovl                bootcmd_ovl=fdt addr ${fdt_addr}; fdt resize 0x${filesize};
bootcmd_dtb                bootcmd_dtb=fatload ${devtype} ${devnum}:1 ${fdt_addr} ${fdt_file}
bootcmd_args               bootcmd_args=setenv bootargs console=${console} root=/dev/mmcblk${devnum}p2 rootwait rw
bootcmd_load_k             bootcmd_load_k=fatload ${devtype} ${devnum}:1 ${loadaddr} ${image}
bootcmd_saveenv            bootcmd_saveenv=if test "${envsave}" = "1"; then saveenv; fi
bootcmd_run                bootcmd_run=booti ${loadaddr} - ${fdt_addr}
bootcmd                    bootcmd=run bootcmd_ovl_auto_detect; run bootcmd_dtb; run bootcmd_ovl; ...
```

**Every single-line value is stored complete and byte-identical. Every
multi-line value is stored as its first physical line alone**, the backslash
consumed and the trailing space left where it was. `env import -t` ends a
variable at the newline; the following lines carry no `=` and are skipped
without a message. The import did not abort, because `bootcmd` is the last
line of the stock file and it arrived intact.

Three consequences, and the first is the one that mattered:

- **The version of `tools/uEnv.x8bank.txt` that was about to be installed
  would have hung the board unrecoverably.** `bootcmd_bankguard` cut to its
  first line sets `rootpart` and leaves `rootdev` unset, so `bootcmd_args`
  builds `root=/dev/mmcblkp2`: the kernel loads, finds no such device and
  waits on `rootwait` forever. The same cut removes `bootcmd_bankcount`'s
  counting and its fallback — the two things that exist to recover exactly
  that case. There is no console on this unit and the universal serial bus
  path has never enumerated it.

- **The vendor's carrier detection never runs on this board.**
  `bootcmd_ovl_auto_detect` reduces to `if env exist carrier_custom; then
  true;`, a complete command that does nothing, and `set_envsave` reduces to
  an `if` with no body that nothing calls. The stored `overlays`,
  `carrier_name=breakout`, `is_on_carrier=yes` and `envsave=1` therefore come
  from the loader's built-in environment and its own carrier read, not from
  this file. `som_ovl` is stored as a single space, which is further evidence
  that `setenv overlays $som_ovl $breakout_ovl` never executed: the stored
  list begins with `ov_som_lbee5kl1dx ov_som_x8h7 …`, which an empty
  `som_ovl` could not have produced.

- **The overlay loop never applies an overlay.** `bootcmd_ovl` reduces to
  `fdt addr ${fdt_addr}; fdt resize 0x${filesize};` and the `for` loop is
  gone. Whether this board ought to be applying overlays is a real open
  question recorded here and not acted on: the base `portenta-x8.dtb` is a
  whole-board device tree and the board runs, so the overlays may be optional
  extras rather than required. Restoring the loop would enable, for the first
  time, a device-tree modification that has never run on this unit — it is not
  something to do in the same change that moves the root filesystem.

**What this is an instance of.** The premise was written down in the
function's own docstring — "the stock file relies on that, so a continuation
must never be mistaken for a line of its own" — and `uenv_installable` was
built to preserve the construct faithfully. Reading the vendor's file told me
what the vendor intended; only the stored result told me what the loader did.
A configuration format is not documented by the file written in it.

The rewrite keeps one physical line per variable and expresses nesting with
`run` rather than a nested `if`, because a single-level `if test …; then …; fi`
on one line is a form the stock file proves here (`bootcmd_saveenv`,
`usb_boot`) and a nested one is not. `else` is not used at all: every stock
value containing one is among the truncated values, so no `else` on this board
has ever executed. Two branches are written as two single-branch tests.

Four checks in `tools/x8bank.py selftest` now refuse the construct instead of
preserving it — a value continued across lines, a line that is not an
assignment, an `else`, and a conditional nested by depth rather than by text
pattern. Proved by planting a continuation in the real file:

```
--- uenv ---
REFUSED: line 129 ends in a backslash; the loader would keep this line and discard the rest of the value
REFUSED: line 130 ends in a backslash; the loader would keep this line and discard the rest of the value
REFUSED: line 131 is not an assignment; the loader would skip it without reporting anything
exit 1
--- selftest ---
# 24 check(s), 3 failure(s); 2 exist only to show the layout guards fire
  FAIL the boot configuration would not install: line 129 ends in a backslash; ...
  FAIL stripping comments changed the set of variables
  FAIL the boot configuration continues a value across lines 129, 130, and the loader would keep only the first
# RESULT FAIL
```

The first version of the nesting check fired on `bc_count`, which places two
conditionals one after another rather than one inside the other. It counted
`; then` occurrences. It now tracks depth, so the proven form passes and the
unproven form does not.

Then every name the new file reads was cross-checked against the three places
a value may come from, because a reference to an undefined name expands to the
empty string silently and that is the same failure as the truncation:

```
the installable file, 2130 bytes, 23 variables
...
  console            stored env
  devnum             stored env
  envsave            stored env
  fdt_addr           stored env
  fdt_file           stored env
  filesize           stored env
  image              stored env
  loadaddr           stored env
  rootdev            state, written by x8bank
  rootpart           state, written by x8bank
...
stock variables this file no longer defines:
  bootcmd_ovl_auto_detect    not run by the new bootcmd
  set_envsave                not run by the new bootcmd
  ovlload / ovlpart / ovlpath / ovltype / fdtovaddr   not run by the new bootcmd
every `run` target in the new file resolves:
  all resolve
RESULT pass
```

---

## 2026-11-28 — the bank artifact, and a tool scan that was a fact about its own needles

### The artifact a bank gets filled with

`mkfs.ext4` is absent from the installed image, so the board cannot create a
filesystem. A bank is therefore filled with a whole filesystem image — and
the factory image already contains one, in its second partition.

```
source   1007/lmp-factory-image-portenta-x8.wic.gz
partition p2   start sector 180224, 4462246 sectors, 2284.7 MB

uncompressed   2284669952 bytes (2284.7 MB)
sha256         49b5aea5b29544f832839adfe5bf2353e748238f2cfc103e898889060b49eb69
compressed     772887475 bytes (772.9 MB)
```

Gzip rather than xz, because `xz` is absent from the board and the artifact
has to be decompressed there. The recorded hash is of the **uncompressed**
bytes, which is what a bank is compared against after being written. A short
read is refused rather than recorded: an artifact that is almost the
partition produces a bank that almost mounts.

### A scan that reported six tools absent, and was wrong

The carve has to run from an SD card, so which tools the factory image
carries decides the procedure. The first scan searched for each program's
usage banner and reported this:

```
ABSENT from the factory image: resize2fs, e2fsck, mke2fs, sfdisk, dumpe2fs, tune2fs
```

**Every one of those six verdicts was an artifact of the needle.** e2fsprogs
and util-linux build their usage text as `Usage: %s ...` and substitute the
program name at run time, so the literal `Usage: e2fsck` exists in no
binary. The names themselves appeared hundreds of times — `e2fsck` 484
times — which is what made the result worth distrusting.

The one needle that was a real literal, OpenOCD's `Open On-Chip Debugger`,
did match. So the method worked and the list did not. **This is the
list-based-check lesson again**: the same shape as a word-list spelling
checker reporting clean, and as `ss -ltn` reporting a free port on a board
with no `ss`.

Re-run with strings those programs actually print while working:

```
mke2fs     PRESENT    "Creating filesystem with "      3    "Allocating group tables"  2
mkfs.ext4  PRESENT    filename only, so a weak result  3
resize2fs  PRESENT    "Resizing the filesystem on "    1    "The filesystem is already" 3
openocd    PRESENT    "Open On-Chip Debugger"          4    (the control)
fw_setenv  PRESENT    "Configuration file wrong or corrupted"  2

blkid      not found  "low-level probing error"                0
e2fsck     not found  "Pass 1: Checking inodes, blocks, and sizes"  0
gzip       not found  "compressed data not read from a terminal"    0
sfdisk     not found  "sfdisk is a tool for manipulating disk partition tables"  0
tune2fs    not found  "Setting maximal mount count to "        0
```

**The limit, stated rather than papered over:** for the five not found, this
cannot tell an absent binary from another wrong needle. `gzip` is the proof —
it is installed on the running board at `/usr/bin/gzip` and its needle still
missed, which most likely means that build is busybox's and prints different
text. `e2fsck` and `sfdisk` are both present on the *installed* image, and
the factory image is a different package set, so either answer is plausible
for them.

So five tools are established present, five are unknown, and the procedure
was changed to suit that rather than to assume: the first step of the carve
is an inventory on the card itself.

### Which removed the dependency on sfdisk

A carve abandoned half way leaves the root filesystem already shrunk and the
table not yet written, which is the one state nothing here recovers. So the
table is no longer written by `sfdisk`. It is 66 bytes — four 16-byte entries
and the boot signature — computed on the host and written with `dd`, which is
on every image here.

`python tools/x8bank.py mbr`, run against this unit's real first sector:

```
the table now on the device
  p1  type c   start        16384        170392 sectors      87.2 MB
  p2  type 83  start       196608      30380032 sectors   15554.6 MB

the table these bytes would install
  p1  type c   start        16384        170392 sectors      87.2 MB
  p2  type 83  start       196608       8388608 sectors    4295.0 MB
  p3  type 83  start      8585216       8388608 sectors    4295.0 MB
  p4  type 83  start     16973824      13602816 sectors    6964.6 MB

  dd if=table66.bin of=<device> bs=1 seek=446 count=66 conv=notrunc
```

**Partition 1's entry is copied byte for byte, not regenerated.** It is the
bootable entry the first-stage loader is found through and it is unchanged by
this layout; rewriting it from computed values would risk changing a status
flag or a cylinder field for no benefit. The selftest fails if that entry
changes, if the 446 bytes of boot code before the table change, or if the
disk signature changes.

**And the target has to be identified before the write.** Booted from an SD
card the eMMC may not be `/dev/mmcblk2`, and `dd` does not ask which device
it was handed. Three things must agree: the device size is 15655239680
bytes, its disk signature matches the live one, and its first partition
starts at sector 16384.

---

## 2026-11-28 — the stored recovery image carries no coprocessor reflash hold

A prediction in `docs/OTA.md` turned into an observation. It had been read off
the vendor's boot script and recorded as not verified against the archive.

**How it was tested without an ext4 reader.** The hold's drop-in carries a
sentence this project wrote. Searching the decompressed image for that
sentence answers the presence question outright, and presence is the whole
question — no filesystem parsing is needed to decide it. Three further
strings were searched as controls, because a miss has to be distinguishable
from a scan that was reading the wrong bytes.

The chunked read overlaps by the longest needle, so a match straddling a
chunk boundary cannot be missed. Without that overlap the one string that
matters could have come back absent for an arithmetic reason.

```
scanning 1007/lmp-factory-image-portenta-x8.wic.gz
decompressed 2376944640 bytes (2.38 GB) in 10 s

  absent  automatic reflash held by local policy     OUR HOLD's own message
  absent  hold-m7.conf                               the drop-in's filename
  FOUND   Program stm32h7 on Portenta-X8 boards      the VENDOR unit (control)
  FOUND   program-h7.sh                              the vendor script (control)
  FOUND   STM32H747AII6_CM7.bin                      the vendor image (control)
```

All three controls matched and both hold strings are absent, so the scan was
reading the vendor root filesystem and the hold is not in it.

**The consequence, now established rather than reasoned:** a recovery using
the stored image runs the vendor's flashing unit on its first boot, with no
hold present, and that unit always takes its update branch on this board
because the version it compares against is read over a link this kernel
cannot speak. The coprocessor image has to be written again after any
recovery, as a step in the procedure.

---

## 2026-11-28 — the coprocessor's flash erase sector, from another board carrying the same part

Recorded here rather than in `docs/HARDWARE_FROM_MANUAL.md` because it was
measured rather than read from a datasheet — and qualified, because it was
measured on a **different board on this bench** that carries the same
STM32H747 silicon, not on this unit.

```
slot0 : erased 0x20000  at +0x160000   128 KB, internal flash
slot1 : erased 0x1000   at +0x17f000     4 KB, external QSPI
```

**128 KB internal erase sectors.** That number forces every partition
boundary in any two-slot arrangement for this coprocessor, and it had been
asserted from recollection in conversation before this. It is now evidence,
with the limit stated: same part, different board, not yet seen on this one.

The same source gives the layout that board uses, which is the shape the X8
cannot copy directly:

```
boot_partition   0x08000000   256 kB   bootloader, 37,420 bytes measured
slot0            0x08040000  1792 kB   the running application
slot1            QSPI 0x100000         the staged update, in EXTERNAL flash
```

Two slots did not fit that part's 2 MB of internal flash, so the second one
lives in external quad serial peripheral interface flash. On the Portenta X8
the Cortex-M7 has only bank 1's 1 MB to work with, because bank 2 at
`0x08100000` belongs to the Cortex-M4 — so a two-slot arrangement here is a
different layout rather than a copied one, and it is deferred.

---

## 2026-11-28 — the i.MX boot chain, and the four things a two-bank update needed from it

Taken against image `Linux-microPlatform Base (no ostree) 4.0.22`, u-boot
`2022.04+fio+g605d0aa5c01` built `Oct 05 2023`. Every command here is a read.
Nothing was written to the environment, to a partition, or to the boot
partition, and the boot partition was mounted read-only throughout.

A two-bank root filesystem needs four things, and each was a question about
this board rather than about the idea: somewhere to put the second
filesystem, a way to tell the loader which one to use, a way for the loader
to give up on one, and a boot path that can be aimed at either. All four
came back answerable.

### The partition table, and how much of it is in use

```
$ fdisk -l /dev/mmcblk2
Disk /dev/mmcblk2: 14.58 GiB, 15655239680 bytes, 30576640 sectors
Disklabel type: dos

Device         Boot  Start      End  Sectors  Size Id Type
/dev/mmcblk2p1 *     16384   186775   170392 83.2M  c W95 FAT32 (LBA)
/dev/mmcblk2p2      196608 30576639 30380032 14.5G 83 Linux

$ df -h /
Filesystem      Size  Used Avail Use% Mounted on
/dev/root        15G  573M   13G   5% /
```

**573 MB in use out of 15 GB.** The single root partition is not large
because anything needs it; it is large because the image expands it to fill
the device.

### The boot chain, read end to end

```
$ strings /dev/mmcblk2boot0 | grep -m1 '^bootcmd='
bootcmd=fatload mmc ${mmcdev}:1 ${loadaddr} /boot.scr; source ${loadaddr}
```

So the loader's built-in command loads **`/boot.scr` from the FAT
partition** and sources it. That partition is not mounted by the running
system; mounted read-only it holds:

```
Image             22864384     the kernel the loader actually boots
boot.scr              1198     u-boot script, legacy image header
imx-boot            213543     the first-stage loader
portenta-x8.dtb      61113
u-boot.itb         1604874
uEnv.txt              2251
uboot.env            16384     THE ENVIRONMENT, as a file
```

`boot.scr` decompiles to a script whose first two lines are the whole
mechanism:

```
fatload mmc ${mmcdev}:1 ${loadaddr} /uEnv.txt
env import -t ${loadaddr} ${filesize}
...
run bootcmd
```

**The boot logic is a text file on a filesystem Linux can mount.** `uEnv.txt`
defines `bootcmd` and everything it calls, including the line that decides
the root filesystem:

```
bootcmd_args=setenv bootargs console=${console} root=/dev/mmcblk${devnum}p2 rootwait rw
bootcmd_dtb=fatload ${devtype} ${devnum}:1 ${fdt_addr} ${fdt_file}
bootcmd_load_k=fatload ${devtype} ${devnum}:1 ${loadaddr} ${image}
bootcmd=run bootcmd_ovl_auto_detect; run bootcmd_dtb; run bootcmd_ovl; run bootcmd_args; run bootcmd_load_k; run bootcmd_saveenv; run bootcmd_run
```

The `p2` there is literal, which is why the running kernel reports
`root=/dev/mmcblk2p2` and why a bank selection has nowhere to live until that
line is parameterized.

**The overlays already load from the root filesystem over ext4:**

```
ovlload=ext4load     ovltype=mmc     ovldev=2     ovlpart=2
ovlpath=/boot/devicetree
```

40 overlay files are there. So reading a kernel or a device tree from a
bank's own ext4 filesystem is not a new capability for this loader — it is
already in the boot path.

### `env import` overwrites, and the whole design turns on it

The stored environment's `bootcmd` is **the one from `uEnv.txt`**, not the
loader's built-in default:

```
built into u-boot : bootcmd=fatload mmc ${mmcdev}:1 ${loadaddr} /boot.scr; source ${loadaddr}
stored in uboot.env: bootcmd=run bootcmd_ovl_auto_detect; run bootcmd_dtb; ...
```

Those differ, so `env import -t` replaced an existing variable and a later
`saveenv` persisted the replacement.

**The consequence is a trap that was avoided by measuring rather than by
care.** A two-bank `uEnv.txt` that wrote `rootpart=2` as a default would
overwrite the stored selection at every boot. The board would return to bank
2 on each restart while every tool reported the switch had been made — a
failure that looks like the update not sticking and reads, from the tools, as
success. So no state variable may be assigned in that file; the boot script
defaults missing ones instead. `tools/x8bank.py selftest` refuses the file if
any state name is assigned in it.

### The environment is a file, and Linux can read it

```
$ fw_printenv --help
fw_printenv (compiled Nov 25 2026)
 -c, --config <filename>          : configuration file (old fw_env.config)

$ printf '%s 0x0000 0x4000\n' /mnt/uboot.env > /tmp/fw_env.config
$ fw_printenv -c /tmp/fw_env.config | sort | head
arch=arm
baudrate=115200
board=portenta-x8
...
--- exit 0 ---

$ fw_printenv -c /tmp/fw_env.config old_carrier_name
old_carrier_name=breakout
```

**This is the keystone.** `/etc/fw_env.config` does not exist on the image, so
`fw_printenv` fails out of the box with `Configuration file wrong or
corrupted` — which reads as "the environment is unreachable" and is only a
statement about a missing one-line file. With the file pointing at
`uboot.env` as a plain file at offset 0, length `0x4000`, the checksum
verifies and real values come back. `fw_setenv` is installed beside it.

So **Linux can write what the loader reads, with no bootloader rebuild.**
Without this, a two-bank scheme on this board would have needed a u-boot
change, which needs a reflash, which is the event the scheme exists to make
safe.

One behavior worth recording because code was written against the wrong
assumption first: **this `fw_printenv` prints `name=` and exits 0 for a
variable that is not in the environment**, so a reader cannot tell "absent"
from "set to empty". The tool now treats both as absent, which matches what
the loader's own `test "${rootpart}" = ""` does.

### This u-boot cannot count boots

```
$ strings /dev/mmcblk2boot0 | grep -E '^(bootcount|bootlimit|altbootcmd|upgrade_available)'
(no match)
$ strings /dev/mmcblk2boot0 | grep -iE 'bootcount|Bootlimit'
(no match)
$ strings /dev/mmcblk2boot0 | grep -xE 'setexpr|saveenv|gpio'
gpio
saveenv
setexpr
```

No `CONFIG_BOOTCOUNT_LIMIT`, so the loader will not count boots and will
never run `altbootcmd`. `setexpr` and `saveenv` are both present, so the
counting goes in the boot script instead.

**Counting in the script is better placed than it first looks.** The count
rises before the kernel is handed control, so a board that boots the kernel
and then hangs is still counted — which is the failure the counter exists
for. A counter incremented by Linux would never see it.

The cost: `saveenv` writes the 16 KB environment on every boot. A power cut
inside that write fails the checksum, and a failed checksum means the loader
falls back to its built-in default, whose `bootcmd` sources `boot.scr`, which
imports `uEnv.txt`, which has no stored selection and therefore boots bank 2
with the FAT kernel. **The degraded path is the stock boot**, which is why
that is the shape the defaults were given.

### The factory image's own layout, which sized the banks

Read from the stored archive's `.wic` without unpacking it — the master boot
record is the first 512 bytes of the compressed image:

```
disk identifier 0x076c4a2a

n   boot   type                  start      sectors         size
1   yes    FAT32 (LBA)            8192       170392      87.2 MB
2          Linux                180224      4462246    2284.7 MB

the image describes 2376944640 bytes (2.38 GB) of device
```

So a vendor root filesystem is **2.28 GB**, and a bank has to be at least
that or a recovery image cannot be installed into one. The chosen bank size
is 4 GiB, and `x8bank.py selftest` fails if a bank is ever sized below the
measured vendor partition.

### Tools present and absent on the board, which changed the update format

```
dd /usr/bin/dd            e2fsck /usr/sbin/e2fsck     resize2fs /usr/sbin/resize2fs
sfdisk /usr/sbin/sfdisk   sgdisk /usr/sbin/sgdisk     partx /usr/sbin/partx
blkid /usr/sbin/blkid     tar /usr/bin/tar            gzip /usr/bin/gzip
flock /usr/bin/flock

mkfs.ext4 ABSENT   tune2fs ABSENT   parted ABSENT   partprobe ABSENT
rsync ABSENT       xz ABSENT        bmaptool ABSENT
```

**`mkfs.ext4` is absent, so the board cannot create a filesystem.** That
decides the update unit: a bank is filled with a whole filesystem image
written by `dd`, not populated from an archive. And `xz` is absent while
`gzip` is present, so a compressed update has to be gzip.

### The layout this produced

```
n   name           type        start      sectors  size
1   boot              c        16384       170392      87.2 MB
2   bank 2           83       196608      8388608    4295.0 MB
3   bank 3           83      8585216      8388608    4295.0 MB
4   data             83     16973824     13602816    6964.6 MB

unallocated after the last partition: 0 sectors
```

Four primaries exactly, which is what a master boot record holds, so no
extended partition is needed. Every start is 1 MiB aligned. The FAT
partition does not move, because moving it changes the path the first-stage
loader is found on. Bank 2 starts where the current root starts, so
`root=/dev/mmcblk2p2` keeps meaning today what it means now.

**The selftest caught a wrong constant before the plan was printed.** The
bank size was written as `8 * 1024 * 1024 * 1024` under a comment saying
4 GiB. Two 8 GiB banks do not fit a 14.58 GiB device and the data partition
came out at **-1625.3 MB**; the layout check refused it by name. Without that
check the number would have reached `sfdisk` by way of a printed procedure.

### What still blocks installing it, and the route that avoids the unproven path

The root filesystem cannot be shrunk while it is mounted, and it is the
filesystem the commands would run from. So the layout has to be installed
with the eMMC not mounted.

**The route that does not need the universal serial bus: boot the board from
an SD card**, which its boot-mode switches select, and operate on the eMMC
from there. The USB recovery path has never enumerated this unit on this
bench, so it is not the route to plan around. `python tools/x8bank.py carve`
prints the procedure and runs none of it.

> **Two corrections to the paragraph above, added 2026-11-28 rather than
> edited into it.** The boot-mode switches do **not** select a card: `SW1
> BOOT SEL` documents all-ON for serial download and all-OFF for normal boot
> and nothing else, and that error was made twice. The card was booted by
> setting `rootdev` in the loader's stored environment and rebooting — no
> switch, no cable, no reflash. And what went on the card was a **clone of
> the running root**, not the factory image, which is an ostree deployment
> this loader configuration cannot boot. The route was right; both of its
> mechanics were wrong.

Until the layout exists, every board verb refuses. Proved against the real
single-bank board rather than argued:

```
$ python tools/x8bank.py write --host <board> --image <file> --dry-run
REFUSED: this board has no bank 3. Its table is p1, p2, which is the
single-bank layout. Run `carve` for the install procedure; nothing here
operates on a single-bank board.
rc=1
```

---

## 2026-11-28 — the coprocessor flashing path, read from the vendor's own scripts rather than recalled

Taken against image `Linux-microPlatform Base (no ostree) 4.0.22`, kernel
`6.1.24-lmp-xeno4`, with the reflash hold in force. Everything here is a read;
nothing was flashed.

### The mechanism is already on the board

```
$ command -v openocd
/usr/bin/openocd
$ openocd --version
Open On-Chip Debugger 0.11.0 (2026-11-25-05:44)
```

`/usr/arduino/extra/openocd_script-imx_gpio.cfg`, verbatim and complete:

```tcl
adapter driver imx_gpio
imx_gpio_peripheral_base 0x30200000
imx_gpio_speed_coeffs 500000 50
imx_gpio_swd_nums 15 8
imx_gpio_srst_num 10
reset_config srst_only srst_push_pull
transport select swd
source [find target/stm32h7x_dual_bank.cfg]
init
targets
reset halt
```

So serial wire debug clock is GPIO1_IO15, data is GPIO1_IO8, and reset is
GPIO1_IO10 driven push-pull as the only reset. BOOT0 on GPIO1_IO11 appears
in `program-h7.sh` as a commented-out export and is never driven.

**Note the last three lines.** Every invocation of this configuration — a
read-only `flash verify_image` included — ends in `reset halt`. There is no
way to use this tooling to look at the coprocessor without stopping it.

Three entry points ship with it:

| unit or script | what triggers it | what it runs |
|---|---|---|
| `stm32h7-program.service` | boot, `WantedBy=sysinit.target` | `program-h7.sh` — compare versions, then flash bank 1 at `0x8000000` |
| `monitor-m4-elf-file.path` | a write to `/tmp/arduino/m4-user-sketch.elf` | `openocd -f <cfg> -c "program <elf> verify reset exit"` |
| `program.sh` | by hand | `flash verify_image`, then program only if the verify fails |

```
monitor-m4-elf-file.path     enabled   active
monitor-m4-elf-file.service  static    inactive      (triggered, not enabled)
stm32h7-program.service      enabled   active        (held, see below)
```

**The Cortex-M4 upload path therefore needs no tool written at all**: a write
to one path flashes the core. The unit's `ExecStart` passes an executable and
linkable format file, which carries its own load addresses, so bank 2 comes
from the image rather than from an argument.

### `program-h7.sh` is not a version check on this board

```sh
for i in 1 2 3 4 5 6 7 8 9 10
do
    FIRMWARE_H7_ON_MCU=$(cat /sys/kernel/x8h7_firmware/version)
    res=$?
    if [ $res == 0 ]; then
        break
    else
        echo "Failed to read h7 firmware version"
        sleep 0.1
    fi
done

sudo -u fio dd if=/usr/arduino/extra/STM32H747AII6_CM7.bin of=/tmp/version bs=1 count=40 skip=$((0x40000))
FIRMWARE_H7_ON_LINUX=$(strings /tmp/version | head -n1)

if [ "$FIRMWARE_H7_ON_MCU" = "$FIRMWARE_H7_ON_LINUX" ]; then
  echo "Firmware on H7 matches firmware stored on X8. No Update."
else
  ...
  openocd -f ... -c "program ... verify reset exit 0x8000000"
fi
```

That read fails on this board, measured again for this entry:

```
$ timeout 10 cat /sys/kernel/x8h7_firmware/version
cat: /sys/kernel/x8h7_firmware/version: Connection timed out
exit=1
```

It is the transfer-size mismatch diagnosed further down this file: the kernel
module does one fixed 256-byte exchange and every vendor firmware in this
image does two, so the version attribute never answers.

**The loop breaks only on success.** After ten failures `FIRMWARE_H7_ON_MCU`
is the empty string, which never equals a version read out of the binary, so
the comparison always takes the update branch. On this board that service
flashes the vendor image on **every** boot it is allowed to run.

The only thing stopping it is our own drop-in, and that drop-in is baked into
the image rather than written into `/etc`:

```
$ ls /etc/systemd/system/stm32h7-program.service.d/
ls: cannot access ...: No such file or directory

$ systemctl cat stm32h7-program.service | tail -8
# /usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf
[Service]
ExecStart=
ExecStart=/bin/echo stm32h7: automatic reflash held by local policy
```

That location is deliberate and is checked in the image before a flash, per
`docs/bringup_sop.md`. The consequence below follows from it rather than
contradicting it.

### What the pinned recovery image means for the coprocessor, and it is not good

The stored image `1007` is the **vendor's** factory image. Our hold exists in
our own build and would not be in it.

The sequence a recovery would actually produce:

1. reflash the eMMC with `1007`. **The STM32's flash is not touched by this** —
   it is a separate device on a separate bus, and it keeps whatever was last
   written to it, which is our image.
2. first boot. `stm32h7-program.service` runs at `sysinit.target`, before
   anything of ours could run, with no hold present.
3. the version read fails ten times, the comparison mismatches, and the
   vendor binary is written over our coprocessor image.

So the recovery image erases the one thing a reflash would otherwise have
left intact. `x8state restore` cannot prevent it, because the overwrite
happens on a boot that precedes any restore.

**This is derived from reading the script, and is NOT verified against the
archive.** Confirming it means extracting the 750 MB image and looking for
`usr/lib/systemd/system/stm32h7-program.service.d/`, which is the check
`docs/bringup_sop.md` already specifies for our own builds. Until that is run,
treat it as the predicted behavior and not as an observation.

### The vendor's version convention is a string at a fixed offset

```sh
dd if=STM32H747AII6_CM7.bin of=/tmp/version bs=1 count=40 skip=$((0x40000))
strings /tmp/version | head -n1
```

A text version lives at offset `0x40000` — 256 KB — in the coprocessor image,
and the first string in the 40 bytes there is the whole of it. The bundled
binary:

```
272208 bytes  /usr/lib/firmware/arduino/stm32h7-fw/STM32H747AII6_CM7.bin
md5 d6993523e8ed875ca8e763d3b963c111
```

This is a hook rather than a curiosity. An image of ours carrying a version
string at that offset would be flashed **by** the vendor's service rather than
over by it, which is a different relationship with the vendor path than
holding the service off forever.

### A second slot is geometrically available, which it would not have been

| | size |
|---|---|
| bank 1 at `0x08000000`, the Cortex-M7's | 1 MB |
| vendor coprocessor image | 272,208 bytes |
| an older vendor image kept in `backup/` | 461,220 bytes |
| our Zephyr Cortex-M7 image | 28,384 bytes |

Our image uses under 3% of its bank. Bank sizes are from
`docs/HARDWARE_FROM_MANUAL.md`; the file sizes are measured here. So the
two-slot arrangement discussed in `docs/OTA.md` is not blocked by flash
capacity — what it needs is something on the coprocessor to choose between the
slots, which is a decision about the Zephyr image rather than about space.

---

## 2026-11-28 — what is listening on this board, and the second web server nobody installed

Addresses are placeholders on the same terms as the entries below: Internet
Protocol version 4 (IPv4) in documentation space (`192.0.2.0/24`, reserved by
Request for Comments 5737) and version 6 (IPv6) in `2001:db8::/32`, reserved
by Request for Comments 3849. The real prefixes are on the bench and in no
file here.

Taken against image `Linux-microPlatform Base (no ostree) 4.0.22`, kernel
`6.1.24-lmp-xeno4`, with `x8status.service` active and `NRestarts=0`.

### The question, and why the obvious answer was incomplete

Asked whether there was now a web server on the board. The expected answer was
the one we installed. The board has **two**, and the second has been running
since boot.

`ss` is absent from this image, so the kernel's own table is the source. Every
listening socket, with the bind address decoded rather than guessed:

```
port   bind address      scope
5355   0.0.0.0           every interface      (multicast name resolution)
5355   [::]              every interface
22     [::]              every interface      (secure shell)
8080   0.0.0.0           every interface      (ours: tools/statusd.py)
41299  127.0.0.1         loopback only        (containerd)
```

### There is no HTTP server program on this image at all

```
httpd        ABSENT
nginx        ABSENT
apache2      ABSENT
lighttpd     ABSENT
thttpd       ABSENT
darkhttpd    ABSENT
socat        ABSENT
ncat         ABSENT
busybox      /usr/bin/busybox
python3      /usr/bin/python3
```

`busybox` is present and its httpd is not running. The whole web stack on this
board is Python 3.10 and the raw-socket loop in `tools/statusd.py`, which is
the consequence of the trimmed standard library recorded in the entry below —
`http.server` cannot be imported here because `html` is missing.

```
x8status.service   active, enabled, NRestarts=0
  MainPID          5389
  cmdline          /usr/bin/python3 /usr/local/lib/x8status/statusd.py --port 8080 --bind 0.0.0.0
  exe              /usr/bin/python3.10
  Uid/Gid          65534 / 65534
```

### The second server: containerd, port 41299, loopback only

Identified by mapping the socket inode in `/proc/net/tcp` to the process
holding that file descriptor, rather than by assuming which daemon it was:

```
inode=5999
pid=411 exe=/usr/bin/containerd
```

It speaks HTTP. Asked for `/` over the loopback address:

```
HTTP/1.0 404 Not Found
Content-Type: text/plain; charset=utf-8
```

Bound to `127.0.0.1` and to nothing else, so it is not reachable from the
network — confirmed by connecting to it from a host on the same subnet and
being unable to reach it at all.

**This matters for the update decision in `docs/OTA.md`.** That document
recommends containers as the near-term path, and Docker and containerd are
already running on this board with containerd already answering HTTP locally.
The container runtime is not something that would have to be added.

### A defect in my own checking: `strtonum` again, and it reported nothing

The first attempt at a per-port owner listing used `awk`'s `strtonum` to
convert the hexadecimal port. That is a GNU awk extension and this image's awk
does not have it, so the command **exited 0 and printed nothing**, which reads
as "no listeners at all". The ports came out of the inode mapping instead, and
the decoding was moved off the board.

This is the same shape as the `ss -ltn 2>/dev/null` check earlier in this
file that reported port 8080 free on a board where `ss` does not exist. A
tool absent from a trimmed image produces an empty success, and an empty
success reads as a clean result.

### Connection errors were not usable as evidence, and the bind address was

Probing from a host, ports 80, 443, 8000 and 41299 all reported
`WinError 10049 - the requested address is not valid in its context`. That is
not a refusal. `getaddrinfo` returns both address families for this board, and
the error reported is the one from the last candidate tried, which hid
whatever the first attempt returned.

So the absence of a server on those ports rests on the kernel's listen table
and the decoded bind addresses. A connection error that does not distinguish
*reached and refused* from *never reached* settles nothing, which is the same
lesson as the four false negatives recorded further down this file.

The distinction, once the probe reported each case separately:

| result | what it proves |
|---|---|
| a reset (`10061`) | the host was reached and nothing was listening on that port |
| a timeout | nothing either way |
| a banner or a response line | the port is open and what is behind it |

### The two daemons bind differently, and one of them answers on a global address

Both interfaces hold a globally-scoped IPv6 address, assigned dynamically with
a `/128` prefix length and a default route learned from a router
advertisement:

```
3: eth0    inet6 2001:db8:0:1::1009/128 scope global dynamic noprefixroute
             valid_lft 74832sec preferred_lft 74832sec
4: wlan0   inet6 2001:db8:0:1::100b/128 scope global dynamic noprefixroute
             valid_lft 63836sec preferred_lft 63836sec

default via fe80::<router> dev eth0  proto ra metric 100
default via fe80::<router> dev wlan0 proto ra metric 600
```

The same route-metric ordering as IPv4, so the failover reasoning in the entry
below holds for both families.

Each port tried over each family, explicitly rather than through name
resolution:

```
port 22    IPv6  109 ms   OPEN: SSH-2.0-OpenSSH_8.9
port 22    IPv4  111 ms   OPEN: SSH-2.0-OpenSSH_8.9
port 8080  IPv6  2078 ms  refused with a reset: reached, nothing listening
port 8080  IPv4  1471 ms  OPEN: HTTP/1.1 200 OK
```

**The secure shell daemon binds `[::]` and the status page binds `0.0.0.0`.**
So the status page is reachable only over IPv4, and the secure shell answers
on an address that is not private. The asymmetry is not a decision anyone
took: `sshd` ships that way in the image and `statusd.py` was given
`--bind 0.0.0.0` by us.

**What was measured, and what was not.** Port 22 was reached over the global
address from a host on the same link, which proves the daemon answers there.
Whether that address is reachable from outside this network was **not** tested
and cannot be tested from inside it — it depends on the border router's
inbound policy, which this board cannot observe. The consequence is recorded
rather than resolved: this board still authenticates with the vendor's default
account, so if inbound connections to it are not filtered upstream, the
default credential is the only thing in the way.

### Response times, which are a property of how the page is built

```
/           3555 ms
/whoami      758 ms
```

Every load runs `ip`, `iw`, `nmcli` and `systemctl` fresh, and `/` runs more
of them than `/whoami` does. Nothing caches. A person loading the page by hand
will not notice; anything polling it will spend a second of processor time per
request on a board that is also meant to be aggregating samples.

---

## 2026-11-28 — a status page on the i.MX, in the whoami format, and what the image does not have

Addresses are placeholders on the same terms as the entries below. Hardware
addresses shown by the service at run time are read from the kernel and
appear in no file here.

### What it serves

`tools/statusd.py`, installed by `tools/x8status.service` as
`/usr/local/lib/x8status/statusd.py`. Two paths and nothing else:

| path | content |
|---|---|
| `/` | the page: board identity, interfaces, routes, services, toolchain, coprocessor, temperature |
| `/whoami` | the same facts as a conformant whoami report, `text/plain` |

**The grammar is not reimplemented.** `shared/whoami.py` is the vendored
reference emitter and parser, byte-identical to `whoami-spec/ref/python/`
(checked by hash), and the service calls `emit()` and `special()` rather than
formatting lines itself. `--selftest` emits the report and reads it back with
the same parser a consumer would use, then checks every label fits the
10-character field and every counted block's count matches the lines after it.

The service-list and toolchain answers are variable-length and the schema does
not define them, so they ride in counted blocks — `x8.services` and
`x8.toolchain` — which a reader skips by count whether or not it knows the tag.
`note.operator` carries three caveats, including that the appid is not yet
registered.

### The image has no compiler, no package manager and a trimmed standard library

This is the part worth keeping, because it bounds what can ever run here.

```
python3    /usr/bin/python3    Python 3.10.15
absent: python2, pip3, perl, gcc, g++, cc, clang, make, cmake, ld,
        node, ruby, lua, java, go, rustc
pkgmgr     none            opkg, rpm, dpkg, apk all absent
python3.pip module  no     python3.venv module  no
```

Present and useful: `bash` 5.1.16, `git` 2.35.7, `openssl` 3.0.15, `docker`
25.0.2-ce, `openocd` 0.11.0, `systemd` 250.

**Nothing can be compiled on the board and nothing can be installed on it.**
Not a toolchain is missing — every one is. So anything added to this board
arrives as an interpreted script against the standard library that is there,
inside a container, or built elsewhere and copied in.

And the standard library is **split**, so "python3 is installed" does not mean
a module is importable:

```
absent: html, socketserver, dataclasses, sqlite3
http.server  ABSENT - it imports html at module level, so it raises too
```

That cost a redesign rather than a workaround: the service uses raw sockets
and its own five-replacement escape, about forty lines, because there is no
way to add the missing modules. The benefit is that it has no standard-library
surface left to be missing.

`ss` is also absent, and `netstat` is present.

### Three defects in the first deployments, each of which reported something false

Recorded because all three had the same shape — a field that could not be read
became a confident claim — and because two were caught only by reading the
page against a privileged check.

- **Every network field read "not installed" while the page looked healthy.**
  `ip` and `iw` live in `/usr/sbin`, which is not on the unprivileged
  account's `PATH`. Hardware addresses were still correct, because those come
  from sysfs, so the page was plausible and wrong. Cured by resolving against
  a fixed directory list rather than an inherited `PATH`.
- **`ACTIVE, so this service reflashes the coprocessor on every boot`, while
  the hold was in force.** The check asked systemd for the effective
  `ExecStart` and treated the absence of the words "held by local policy" as
  proof of the opposite. The answer is now three-valued, each value needs its
  own evidence, and when systemd cannot answer the drop-in files are read
  instead and the weaker source is named in the output.
- **"0 running, 0 failed" for a board with 21 running services.** `systemctl
  list-units` failed with "Transport endpoint is not connected", the lenient
  command wrapper returned that error text as output, and nothing in it parsed
  as a unit. Command failure is now checked by exit status where output on
  standard error is not expected, and a count is never synthesized from a
  failed call.

**The cause of the third was the hardening, and the measurement settled it.**
`DynamicUser=yes` gives a transient account with no `passwd` entry, so the
D-Bus policy has nothing to match and unit enumeration is refused. Root and
`nobody` each list 22 units; a transient account lists none. The unit
therefore runs as `nobody` and the journal carries systemd's "Special user
nobody configured, this is not safe!" — accepted deliberately, for a
read-only service on a bench board, with a dedicated `sysusers.d` account
named as the better answer not taken.

### Multicast DNS: the board had two responders and they disagreed

`portenta-x8.local` resolved from the host **8 times in 10, every lookup
taking about 10.75 seconds**, with the answer alternating between address
families. The cause was on the board:

```
avahi-daemon: Server startup complete. Host name is portenta-x8.local
avahi-daemon: Host name conflict, retrying with portenta-x8-2
avahi-daemon: Server startup complete. Host name is portenta-x8-2.local
```

`systemd-resolved` was active with multicast resolution enabled and claimed
the name first; avahi started seven seconds later, lost the conflict and
renamed itself. Both then answered queries for this board under different
names.

Cured by giving multicast resolution one owner —
`/etc/systemd/resolved.conf.d/10-mdns-to-avahi.conf` setting
`MulticastDNS=no`, leaving link-local name resolution alone because it uses a
different port and does not conflict. Avahi keeps multicast resolution because
it also publishes service records, so the page is discoverable rather than
merely reachable; `systemd-resolved` answers name queries only.

Measured again afterward, same script, same host:

| | before | after |
|---|---|---|
| resolved | 8 of 10 | **10 of 10** |
| mean lookup | 10757 ms | **39 ms** |

**So the name is now a dependable handle and an address is not.** Both
interfaces hold leases, and a script pinned to one of them is correct until
the lease moves — a failure that already looked like the board being absent
once in this project.

The page advertises itself over multicast DNS as `_http._tcp` on port 8080
(`tools/x8status.avahi.service`), carrying the path to the machine-readable
report in a text record. Fetched from the host by name:
`http://portenta-x8.local:8080/` answers 200.

### An incidental finding the page surfaced on its first correct run

`ModemManager` is in a **failed** state. Expected on a board with no modem,
and invisible until something enumerated units and said so.

---

## 2026-11-28 — two paths on one subnet, made safe without weakening the fallback

Addresses are placeholders here on the same terms as the entry below:
documentation space (`192.0.2.0/24`, reserved by Request for Comments 5737)
stands in for the real subnet, and the network name and key appear nowhere.

### The requirement, which ruled out the first thing proposed

Stated by the owner: **if the Ethernet carrier drops and the board does not
reboot, the board has to stay reachable.** That is the whole reason wireless
is configured at all.

It killed the mitigation proposed one message earlier — setting the wireless
profile to `autoconnect no` so the two interfaces never shared a subnet. Under
that setting the fallback exists only while someone is already connected to
turn it on, which is the one condition under which it is not needed. So
`autoconnect` stays **yes** and the hazard gets fixed instead of avoided.

### The hazard, and the two settings that remove it

Both interfaces hold an address on the same segment:

```
eth0   192.0.2.87/22   default via 192.0.2.1  metric 100
wlan0  192.0.2.100/22  default via 192.0.2.1  metric 600
```

Linux defaults to `arp_ignore=0`, so an interface answers an address
resolution request for **any** address the host owns, including one configured
on a different interface. The router can then cache this board's Ethernet
address against its wireless hardware address or the reverse and send traffic
to an interface that is not expecting it. The session drops and no log on
either side names a cause.

Written to `/etc/sysctl.d/10-arp-dualhome.conf` so it survives a reboot, and
applied immediately rather than only at next boot:

```
net.ipv4.conf.all.arp_ignore = 1      # answer only for addresses on the
                                      # interface the request arrived on
net.ipv4.conf.all.arp_announce = 2    # source an announcement from the
                                      # sending interface's own addresses
```

The kernel takes `max(all, <interface>)` for both, so the per-interface values
still reading `0` does not mean the setting is inactive. **Neither setting
removes a route or an address**, which is what makes it compatible with the
requirement above — and is why the next section exists, because a claim that
availability is unchanged has to be demonstrated rather than reasoned.

### Proved by taking Ethernet away, not by reading the autoconnect field

A transient unit removed Ethernet for 150 seconds and put it back:

```
systemd-run --unit=ethfailover --collect \
  /bin/sh -c "nmcli device disconnect eth0; sleep 150; nmcli device connect eth0"
```

Two choices in that command were forced by earlier failures on this bench:

- **`systemd-run` rather than a backgrounded child.** The command that removes
  Ethernet also kills the secure-shell session carrying it, and a child of
  that session does not reliably outlive the closing channel — a backgrounded
  `reboot` already failed that way here. The restore has to be owned by init.
- **`nmcli device disconnect` rather than `ip link set eth0 down`.**
  NetworkManager manages this device and brings an administratively downed
  interface back within seconds, which would end the window before anything
  could be observed. A disconnect is what it understands as the path being
  gone, and it withdraws the address and the route the way a pulled cable does.

The disconnect is runtime state and does not survive a reboot, so a power
cycle returns Ethernet even if the unit never completes. That is the floor
under the test.

Read **over wireless** while Ethernet was absent:

| what had to be true | observed |
|---|---|
| no reboot, so this is failover and not a restart | `up 1 day 15:30` — the same boot before, during and after |
| Ethernet genuinely gone, not merely idle | `eth0:disconnected`, no address on the interface |
| the session arrived over wireless | `wlan0` still held its address and carried the connection |
| wireless took the default route unprompted | `default via 192.0.2.1 dev wlan0 proto dhcp metric 600`, alone |
| outbound traffic worked over it | 2 of 2 replies, 4.0 ms |
| Ethernet returned by itself | `Deactivated successfully` at the scheduled second; address and metric-100 route back |

Ethernet's route left with the interface and wireless carried on with nothing
reconfigured. **The requirement is met, and the metric is what orders them:**
the lower-metric route wins while it exists, so preference needs no policy and
failover needs no script.

### RETRACTED: an outage earlier the same session was blamed on this hazard

The board became unreachable on both addresses for a period before any of the
above was configured. That was attributed, in conversation, to address
resolution confusion as **the likely cause**. It was not the cause: the board
had restarted, which `uptime` settled at `0:01` the moment it answered again.
The owner's reading — that it had been physically bumped — was correct.

Two readings fit the evidence available at the time and the simpler one was
not the one named. The field that discriminates is `uptime`, and it was
unreadable precisely while the board was down, so the defensible position was
"this cannot be told apart from here" rather than a leading suspect. The
hazard above is real and worth fixing on its own merits; it did not cause
that outage.

### A worse failure in the same episode: absence concluded from weak checks

The board was declared absent on the strength of a ping, this host's address
resolution table and a port sweep of the whole subnet. One secure-shell
attempt to the service itself had already failed, and that was the only piece
of real evidence; the other three added nothing and the confidence came from
their number. This file already carries the entry that forbids exactly that —
"**four false negatives in one session**", whose rule is that a check which
cannot see something is not evidence the thing is gone, and that the protocol
with the service on it is the test.

The cure that was then applied, and which belongs here as the standing
procedure: **ask the board over a second transport rather than inferring from
a silent one.** `python tools/probe.py` with no `--host` tests the debug
bridge; the carrier's Ethernet switch, where all positions off is what enables
Ethernet on this board, is the documented cause of a board that boots and has
no network. Neither was consulted before the conclusion was announced.

### Two image properties found while diagnosing, both costly later if unknown

**The journal does not survive a reboot.** `journalctl --list-boots` reports a
single boot and `-b -1` is empty, so after any crash or power loss **there is
no post-mortem available at all**. For a board intended to run unattended this
is worth closing with persistent journaling before it costs a diagnosis.

**The clock starts at a fixed past date every boot and is corrected
afterwards.** So `wtmp` holds one "still running" record, `last` cannot
distinguish boots, and any timestamp written early in boot — the coprocessor
hold message among them — is hours away from the real time. No early-boot
timestamp can be trusted, and neither `last` nor the journal can count
restarts.

---

## 2026-11-25 — the wireless interface, brought up and proved to return by itself

**Addresses, the network name and the key are replaced by placeholders here.**
The bench network is written as "the bench network", hardware addresses as
`AA:BB:CC:11:22:33`, and addresses in documentation space (`192.0.2.0/24`,
reserved by Request for Comments 5737 for exactly this) stand in for the real
subnet. The key exists only in the board's own
`/etc/NetworkManager/system-connections/`, mode `600`, and in a file outside
every repository.

### Four questions, because "is the wireless up" has four separate answers

A board can pass the first three and fail the fourth, and from a ping the
results are identical. Before configuring anything:

| | before | after |
|---|---|---|
| radio present on its bus | yes — Broadcom `BCM43430/1`, secure digital input/output (SDIO) bus, a Murata Type-1DX combination module | unchanged |
| driver bound, radio firmware running | yes — `brcmfmac` + `cfg80211`, `phy0` registered, radio firmware `7.45.98.125` dated 2022-08-16 reported by the chip itself | unchanged |
| interface exists, administratively up | yes — `wlan0`, flags `<NO-CARRIER,BROADCAST,MULTICAST,UP>` | unchanged |
| associated, carrying an address | **no** — `state DOWN mode DORMANT`, `Not connected.`, no address | **yes** |

So nothing was broken. It was **unconfigured**: all three profile stores were
empty — `/etc/wpa_supplicant/`, `/var/lib/connman/`,
`/etc/NetworkManager/system-connections/` — while `wpa_supplicant` and
`NetworkManager` were both already active and waiting. `wlan0` was *managed*
rather than unmanaged, nothing was blocked in `rfkill`, and the target network
was visible on two access points.

### What was done, and why the route metric is explicit

One NetworkManager profile, `autoconnect yes`, and
`ipv4.route-metric 600 / ipv6.route-metric 600`.

NetworkManager's defaults already rank wired ahead of wireless, so the metric
only makes that deterministic rather than inherited. It matters because secure
shell reaches this board over Ethernet: if wireless ever took the default
route and the wireless path were faulty, the session would end mid-command and
the board would need a bench visit to recover.

```
# associated, after a cold boot and with nobody asking
GENERAL.STATE:100 (connected)
GENERAL.CONNECTION:x8-wifi
Connected to AA:BB:CC:11:22:33 (on wlan0)
        SSID: <the bench network>
        freq: 2442
        signal: -60 dBm
        rx bitrate: 65.0 MBit/s
        tx bitrate: 21.6 MBit/s

# Ethernet still owns the default route; wireless is the backup
default via 192.0.2.1 dev eth0   proto dhcp metric 100
default via 192.0.2.1 dev wlan0  proto dhcp metric 600

# the wireless path carries traffic, pinned to the interface so the test
# cannot be answered by Ethernet
ping -I wlan0 -c 3 192.0.2.1
3 packets transmitted, 3 received, 0% packet loss
rtt min/avg/max/mdev = 7.375/18.538/40.758/15.711 ms
```

### It returns unprompted, which is the only version of "up" that survives

Proved across a reboot rather than from the profile's `autoconnect` field,
because a stored setting is a claim and the journal is the evidence. Two
seconds from the device appearing to association:

```
# uptime:  00:43:01  up   0:00
00:42:48  manager: (wlan0): new 802.11 Wi-Fi device
00:42:49  policy: auto-activating connection 'x8-wifi'
00:42:50  Config: added 'ssid' value '<the bench network>'
# address re-acquired on the same lease, Ethernet still at metric 100
```

The Cortex-M7 hold survived this cold boot too —
`stm32h7: automatic reflash held by local policy`, no programming transcript.

### The board calls itself an NXP evaluation kit, and that is where a firmware error comes from

Every boot prints what looks like a missing file:

```
brcmfmac: brcmf_fw_alloc_request: using brcm/brcmfmac43430-sdio for chip BCM43430/1
brcmfmac mmc0:0001:1: Direct firmware load for
    brcm/brcmfmac43430-sdio.fsl,imx8mm-evk.bin failed with error -2
brcmfmac mmc0:0001:1: Falling back to sysfs fallback for: ...
brcmfmac: brcmf_c_preinit_dcmds: Firmware: BCM43430/1 wl0: Aug 16 2022 ...
```

`brcmfmac` builds an **optional** per-board filename by appending the device
tree root's first `compatible` string to the base name, tries it, and falls
back when it is absent. So `-2` is `ENOENT` on a file nothing is expected to
ship, and the fallback is the normal path rather than a repair.

The part worth reading is the name itself. The root `compatible` is:

```
# tr '\000' '\n' < /proc/device-tree/compatible
fsl,imx8mm-evk
fsl,imx8mm
# tr -d '\000' < /proc/device-tree/model
Arduino i.MX8MM Portenta X8 board
```

**The model string was changed and the root `compatible` was not.** Arduino's
device tree derives from NXP's i.MX 8M Mini evaluation kit and still claims to
*be* that kit. Any driver keying off the root `compatible` to pick per-board
data will therefore look for evaluation-kit data on this board — `brcmfmac` is
simply the one that logs it.

### CORRECTION: "running on generic parameters" was wrong

Stated in conversation before the files were read, and withdrawn here. The
*filename* is generic; the *contents* are this module's. The calibration data
that loaded carries module-specific values, not defaults:

```
# /lib/firmware/brcm/brcmfmac43430-sdio.txt
manfid=0x2d0          boardtype=0x0726      sromrev=11
vendid=0x14e4         boardrev=0x1202       boardflags=0x00404201
devid=0x43e2                                boardflags3=0x08000000
# 2.4 GHz, 20 MHz BW mode
```

So board-matched non-volatile random-access memory (NVRAM) is present and in
use; what is absent is only the per-board *override*, which nothing needs. The
radio is correctly provisioned.

All four files under `/lib/firmware/brcm/` carry the image's own build
timestamp, identical to `/bin/sh` and `/etc/os-release`, so they shipped with
the image rather than being added here.

### The regulatory database genuinely is broken, and costs nothing on this part

A separate fault, and this one is real:

```
cfg80211: Loaded X.509 cert 'sforshee: 00b28ddf47aef9cea7'
cfg80211: loaded regulatory.db is malformed or signature is missing/invalid
```

Both files are present — `regulatory.db` and its detached signature
`regulatory.db.p7s` — so this is a mismatch or a parse failure, not an absent
file. The consequence is a fallback to the world domain:

```
# iw reg get
country 00: DFS-UNSET
    (2402 - 2472 @ 40), (6, 20), (N/A)
    (2457 - 2482 @ 20), (6, 20), (N/A), AUTO-BW, PASSIVE-SCAN
    (5170 - 5250 @ 80), (6, 20), (N/A), AUTO-BW, PASSIVE-SCAN
```

**It costs nothing here, and the reason is the part rather than the fix.** This
module is 2.4 GHz only, and the channel in use sits inside `2402 - 2472`,
which the world domain leaves active. The 5 GHz rows are restricted to passive
scan and no interface can reach them anyway. A dual-band radio on this image
would lose active use of 5 GHz entirely, so the defect is recorded rather than
dismissed.

---

## 2026-11-25 — the frame layout, read from the driver instead of inferred: 248 is a SUBFRAME limit

Read from the driver source this image is built from, unpacked with
`bitbake -c unpack x8h7` and kept at **`tdir/x8h7-c0b3550/`** — untracked, see
`.gitignore` for why. Revision `c0b3550691d234c043b5cd69b36275154cb19a8f`,
`2024-08-01 Fix: update path to location of *.ko kernel modules.`, which is
what `x8h7.bb` pins.

**This entry exists because arithmetic was about to be written into a
constant.** The working figure was "248 payload plus a 4-byte header", and
248 + 4 is 252, not the 256 the histogram measures. The four unaccounted
bytes were a second header.

### The whole of it, from `x8h7.h`

```c
#define X8H7_BUF_SIZE   (256)
#define FIXED_PACKET_LEN  X8H7_BUF_SIZE
#define X8H7_PKT_SIZE   (X8H7_BUF_SIZE - 8)
```

Both structures are `__attribute__((packed, aligned(4)))` and both are four
bytes, so the `- 8` is **two headers**:

```c
typedef struct ... { uint16_t size; uint16_t checksum; } x8h7_pkthdr_t;
typedef struct ... { uint8_t peripheral; uint8_t opcode; uint16_t size; } x8h7_subpkt_t;
```

```
256 = 4 (packet header) + 4 (subframe header) + 248 (subframe payload)
```

### So the two numbers are different, and this is the correction

`hdr->size` counts `sizeof(x8h7_subpkt_t) + size` summed over subframes, from
the enqueue path — it **includes the subframe headers**:

```c
hdr->size += sizeof(x8h7_subpkt_t) + size;
hdr->checksum = hdr->size ^ 0x5555;
```

| | value | what it limits |
|---|---|---|
| `X8H7_PKT_SIZE` | **248** | one subframe's payload, enforced on receive |
| largest legal `hdr->size` | **252** | the packet header's size field, for one maximal subframe |
| wire transfer | **256** | `sizeof(pkthdr) + hdr->size`, constant |

**`X8H7_MAX_SUPERFRAME` is therefore 252, and the per-subframe payload cap is
248.** Setting the superframe cap to 248 would have cost four bytes per
exchange forever and been invisible, because nothing refuses a frame for
being too small.

### A defect in our own unapplied patch, found by this

`kernel/fix_x8h7_header_check.py` compares the superframe length against the
subframe limit:

```c
} else if (hdr->size > X8H7_PKT_SIZE) {      /* 248 */
```

A legal maximal frame carries `hdr->size == 252`, so the patch **would have
refused the largest valid frame** and the rejection counter would have blamed
the peer. Corrected to `X8H7_BUF_SIZE - sizeof(x8h7_pkthdr_t)` in the same
commit as this entry.

This is the third appearance of one confusion. `shared/x8h7.h` carries a
comment block titled "THE SIZE LIMITS DISAGREE, AND THIS FILE GOT IT WRONG"
describing it for the two-transfer revision, the patch reproduced it, and the
chat answer reproduced it again from the other direction. **The cure was
reading two lines of the driver, and the reason it took a day is that
`rm_work` had deleted them.** Hence keeping the tree.

### A latent buffer overrun in the vendor driver, 1 to 3 bytes

The enqueue admission test omits the packet header:

```c
if ((hdr->size + sizeof(x8h7_subpkt_t) + size) < X8H7_BUF_SIZE) {
  ptr += sizeof(x8h7_pkthdr_t) + hdr->size;      /* writes 4 bytes further on */
```

The test allows `hdr->size + size <= 251`; the bytes written end at
`4 + hdr->size + 4 + size`, so fitting a 256-byte buffer needs
`hdr->size + size <= 248`. The buffer is `devm_kzalloc(&spi->dev,
X8H7_BUF_SIZE, ...)`, so a write of 249, 250 or 251 bytes into an empty
transmit buffer runs 1, 2 or 3 bytes past the allocation. 252 and above are
correctly refused with `-ENOMEM`.

**Reachable, and bounded:** `x8h7_ui_write` clamps to `X8H7_UI_DATA_MAX`,
which is `1 * 1024` — four times the buffer that has to carry it — so the
byte pipe accepts the sizes that trigger it. `/dev/x8h7_ui` is
`crw------- root root`, which is what keeps this a defect rather than a
vulnerability.

**Not patched.** It is upstream code, the fix is theirs to make, and our own
side simply never declares more than 248. Recorded so that nobody later
"discovers" headroom between 248 and 251 and uses it.

### Also settled: where the 1020 came from

`X8H7_UI_DATA_MAX` is 1024 and sits in the same header family as a 256-byte
transport. The plan's note that the byte pipe takes "up to 1024 bytes per
write" was read off that constant and is true of the character device's
interface and false of what the link can carry in this revision.

---

## 2026-11-25 — reverted to vendor firmware, and the prediction that it would fix the link was wrong

Image `lmp-base` 4.0.22, kernel `6.1.24-lmp-xeno4` — the debug kernel is kept.
Only the Cortex-M7 and the update policy were returned to vendor defaults.

### Which firmware is "vendor default" turned out to be a decision

The board shipped with `0.0.2-next-0980463-20221013`. **The firmware this
image ships is not that one:**

```
# /usr/arduino/extra/STM32H747AII6_CM7.bin -> ../../../usr/lib/firmware/arduino/stm32h7-fw/STM32H747AII6_CM7.bin
size: 272208   md5: d6993523e8ed875ca8e763d3b963c111
version (offset 0x40000): 0.0.5-next-53df799-20250314:072359
vector table: 24080000 0800d771
```

March 2025 against the board's October 2022. **The shipped file was chosen,
because the service being restored compares the chip against that file and
reflashes on a mismatch** — so writing the 2022 readback would have been
reverted by the restored mechanism at the next boot. A local 461220-byte
readback of the 2022 firmware is kept under `backup/`, untracked.

Worth recording: flash at `0x08040000` still decoded to the 2022 version
string while the vector table at `0x08000000` was ours. Our 28384-byte image
never erased that far, so the old string sat there as a leftover. **Reading a
version out of flash would therefore have reported firmware that could not
run**, which is why the version that matters is the one the chip answers with
over the link.

### The hold was shadowed rather than deleted

The drop-in emptying `ExecStart` ships inside the image at
`/usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf`, which is
what the 2026-11-25 retraction established. A drop-in of the same name in
`/etc` takes precedence, so one was written there restoring the vendor
`ExecStart`. The image file is untouched and deleting the `/etc` copy puts the
hold back.

### A systemctl restart can never do this, and that is in the vendor script

The first attempt restarted the service and it failed without flashing:

```
sh[3674]: insmod: ERROR: could not insert module .../x8h7_drv.ko: File exists
sh[3675]: insmod: ERROR: could not insert module .../x8h7_h7.ko: File exists
stm32h7-program.service: Control process exited, code=exited, status=1/FAILURE
```

`ExecStartPre` runs `load_modules_pre.sh`, which uses `insmod` rather than
`modprobe`. Once the modules are loaded that exits 1, `ExecStartPre` fails and
systemd never reaches `ExecStart`. **The vendor flashing path only runs from a
cold boot.** So the revert was done by rebooting, which also proves the
restored mechanism works rather than flashing by hand beside it.

Also found: a backgrounded `nohup sh -c "sleep 2; reboot"` never fired, the
child not outliving the closing channel. `systemctl --no-block reboot` hands
the reboot to systemd and does. The probe polled for the board going **down**
before polling for it coming back, so the failed attempt reported "never went
down" instead of matching the still-running system and claiming success.

### The service did it, and the silicon confirms it

```
sh[388]: Firmware on H7 does not match firmware stored on X8. Performing Update.
sh[388]: Version(H7)=
sh[388]: Version(M8)=0.0.5-next-53df799-20250314:072359
sh[448]: Info : Padding image section 0 at 0x08042750 with 16 bytes (bank write end alignment)
sh[448]: Warn : Adding extra erase range, 0x08042760 .. 0x0805ffff
sh[448]: ** Programming Finished **
sh[448]: ** Verify Started **
sh[448]: ** Verified OK **
sh[448]: ** Resetting Target **
systemd[1]: Finished Program stm32h7 on Portenta-X8 boards.
```

`Version(H7)=` is empty because the chip's version is read over the link and
timed out ten times. An unresponsive coprocessor compares unequal to anything,
so the vendor script flashes — that is its behavior for this case, not a
special path invoked to force the issue.

Read back from the silicon afterward, which is the check that does not trust
the flashing tool:

```
0x08000000: 24080000 0800d771
```

Exactly the shipped file's vector table. **The Cortex-M7 is on vendor firmware
0.0.5 and the vendor update path is live again.**

### RETRACTED BEFORE IT WAS BELIEVED: 0.0.5 does not match our driver

**The prediction was that it would.** This kernel's driver is the fixed packet
length variant pinned at `portentax8-x8h7` `main`, the 2022 firmware spoke the
two-transfer protocol, and a 2025 firmware looked likely to be the matching
half of the driver change. It is not:

```
version    cat: /sys/kernel/x8h7_firmware/version: Connection timed out
chip_uid   cat: /sys/kernel/x8h7_firmware/chip_uid: Bad address
iio:device0  name=x8h7adc
    in_voltage0_raw            -110
    in_voltage1_raw            -110

transfers: 21   bytes: 5376
transfer_bytes_histo_256-511                       21
  47:          6          0          0          0  gpio-mxc   9 Edge          x8h7
```

Still one constant 256-byte transfer per exchange, so the driver is unchanged
and still the wrong variant. `-110` from both converter channels is
`ETIMEDOUT` formatted as a reading, which is its own defect in that driver —
a timeout presented as a measurement.

Two things did change and neither is the link working: `chip_uid` now returns
`Bad address` where it previously timed out, and the coprocessor's request line
has fired 6 times, so the vendor firmware is asking for exchanges. **The host
is not answering them in a form it understands.**

**So the variant mismatch is confirmed from the other direction.** It is not
specific to the 2022 firmware, and no vendor firmware this image ships will
talk to this kernel. The remaining step is the recipe: pin `x8h7` to a
revision whose driver does two transfers, rebuild the modules, and reflash.
Until then the board has vendor firmware and a silent bridge.

### What the board is now

| | |
|---|---|
| Cortex-M7 firmware | vendor `0.0.5-next-53df799-20250314:072359`, verified from the silicon |
| automatic reflash on mismatch | exercised once at boot, then **held again** — see below |
| Linux | our debug kernel `6.1.24-lmp-xeno4`, unchanged |
| the bridge link | silent — kernel driver is the other protocol variant |
| our own Cortex-M7 image | preserved, `md5 799b239e335f5ffcd64b8b48bc7c58d3` |

### The hold went back on, same day, and that is the resting state

Leaving the vendor update path live costs an erase cycle per reboot and makes
our own image unkeepable: the chip's version is read over a link this kernel
cannot speak, so the comparison sees an empty string and flashes every boot.

The shadow in `/etc` was deleted, which puts the shipped
`/usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf` back in
force. The image file was never edited, so no local policy file exists on the
board at all now. Proved across a cold boot rather than from the unit file:

```
# uptime:  21:27:21  up   0:00
# journalctl -u stm32h7-program.service -b
Starting Program stm32h7 on Portenta-X8 boards...
echo[382]: stm32h7: automatic reflash held by local policy
Finished Program stm32h7 on Portenta-X8 boards.

# no "Performing Update" or "Programming Started" anywhere in this boot's log
# DropInPaths=/usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf
# 0x08000000: 24080000 0800d771      <- vendor 0.0.5 still resident
```

**There is no intermediate configuration, and the board is always in one of
the two.** While the link is mismatched the vendor service reads an empty
version string, concludes a mismatch and reflashes on every boot — so whatever
is on the chip, it is the vendor image one restart later unless the hold is in
force. The single file in `/etc` decides which of the two states the board is
in, and nothing in between is reachable by configuration.

---

## 2026-11-25 — the link already uses direct memory access, and turning it off changes nothing

Read from the running system, image `lmp-base` 4.0.22 with kernel
`6.1.24-lmp-xeno4`, our own Cortex-M7 image resident.

**The proposition tested was that the i.MX side moves every byte with the
processor — programmed input/output (PIO) rather than direct memory access
(DMA) — and that this is why the throughput figures in this file are low.**
It does not. DMA is the default, it was already running, and disabling it
moves the timing by 0.26%.

### Three confirmations, each able to be wrong alone

The first two establish only that DMA is *possible*. The third observes the
running path, which is why it is the one that settles it.

**1. The controller node asks for channels.** Both properties are present on
the enhanced configurable serial peripheral interface (ECSPI) node:

```
# ls /sys/firmware/devicetree/base/soc@0/bus@30800000/spba-bus@30800000/spi@30840000/
clock-names  clocks  compatible  dma-names  dmas  interrupts  name  num-cs
phandle  pinctrl-0  pinctrl-names  reg  status  x8h7@0

# tr '\0' ' ' < .../spi@30840000/dma-names
rx tx
```

**2. The engine handed them out.** A request can be made and refused — if the
smart direct memory access (SDMA) module were absent the driver would fall
back to PIO silently, so the allocation is checked rather than assumed:

```
# cat /sys/kernel/debug/dmaengine/summary
dma3 (30bd0000.dma-controller): number of channels: 31
 dma3chan4    | 30840000.spi:tx
 dma3chan5    | 30840000.spi:rx
```

`CONFIG_IMX_SDMA=m`, so this also proves the module is loaded and bound.

**3. The ECSPI interrupt has never fired.** In PIO that interrupt *is* the
transfer engine — it is what refills the transmit queue and drains the receive
queue — so a zero there cannot coexist with processor-driven transfers. Line
24 is this controller; line 232 is the engine holding its channels:

```
# grep -E "30840000|30bd0000" /proc/interrupts
   24:          0          0          0          0     GICv3  65 Level         30840000.spi
  232:       1211          0          0          0     GICv3  34 Level         30bd0000.dma-controller
```

Zero across the whole uptime of the board, during which the controller
statistics report thousands of transfers.

### The driver has a runtime switch, so this did not need a flash

`spi-imx` exposes `use_dma` writable at `0644`, and the driver decides per
transfer, so the switch takes effect on the next write with no rebind, no
module reload and nothing to reboot:

```
# ls -l /sys/module/spi_imx/parameters/use_dma
-rw-r--r-- 1 root root 4096 Nov 25 19:49 /sys/module/spi_imx/parameters/use_dma
```

400 writes of 200 bytes through the generic byte pipe in each mode, modes
alternated so a drift in load over the run cannot land entirely on one of them
and be read as the difference between them:

```
=== control: the loop's own cost, same bytes to a regular file
  45370 us total, 113.4 us per write

=== DMA, pass 1   (use_dma reads back as Y)
  per write        : 218007.8 us
  ECSPI interrupts : +0
  DMA engine irqs  : +799

=== programmed I/O, pass 1   (use_dma reads back as N)
  per write        : 217446.7 us
  ECSPI interrupts : +400
  DMA engine irqs  : +0

=== DMA, pass 2   (use_dma reads back as Y)
  per write        : 217708.4 us
  ECSPI interrupts : +0
  DMA engine irqs  : +799

=== programmed I/O, pass 2   (use_dma reads back as N)
  per write        : 217805.2 us
  ECSPI interrupts : +400
  DMA engine irqs  : +0
```

**The interrupt counts are what make this an A/B rather than two runs of the
same thing.** 799 engine interrupts for 400 transfers is two per transfer, one
per channel; 400 ECSPI interrupts is one per transfer. Each mode is confirmed
to have engaged from a counter that only that mode can move, so the identical
timings are a result about DMA and not a switch that failed to take.

### Why it changes nothing, which this file already implied

256 bytes at the 16.67 MHz this image achieves is 123 us of clocked time. The
measured cost of an exchange is far larger than that, so the link does not
spend its time moving bytes and changing *how* they are moved cannot buy
anything. The cadence entry already carried the proof in a different form:
eight channel reads cost eight times one, which puts the cost on the exchange
rather than on the byte.

**The coordination argument is right about the other end.** A slave-mode DMA
needs its length before the transfer starts, and a serial-peripheral-interface
slave cannot know how many bytes the master will clock. The two-transfer
protocol manufactures that knowledge: the header announces the payload length
so the second transfer's DMA can be programmed. The fixed packet length
variant supplies it as a compile-time constant, so a circular DMA is set up
once and never reconfigured. **The variant this kernel runs is the one that
suits DMA; the variant the protocol document prefers pays setup on every
exchange.** The padding the fixed length wastes is what buys zero-setup
streaming, which is worth knowing before the 248-byte decision is taken.

### This is probably the 32-to-64-byte discontinuity, and the test is now cheap

`spi_imx_can_dma()` refuses DMA for a transfer shorter than the controller's
queue, and the ECSPI queue is 64 bytes deep. The jump recorded in the sweep —
105 us at 32 bytes to 282.5 us at 64 — sits exactly on that boundary, so
32-byte payloads were polled PIO and 64-byte payloads crossed into DMA and
became slower, paying setup for too few bytes to amortize it.

**Labeled a hypothesis.** Confirming it needs a sweep across that boundary,
and the fixed-packet-length driver on this image sends one constant 256-byte
transfer whatever the payload, so it cannot produce one. Once the two-transfer
driver is in place the test is a single write to `use_dma`: with DMA off the
64-byte point should lose its penalty.

### A finding this turned up that is NOT explained: a 218 ms write

The per-write cost above is not a DMA number, it is the whole write, and
218 ms is roughly 360 times the 607.5 us the vendor image took for the same
256-byte write. It is not the measuring harness: the control loop writes the
identical bytes through the identical shell to a regular file for 113.4 us.

So it is inside the driver, it is the same in both modes, and the likely
account is the protocol mismatch making every write wait out a timeout rather
than a second fault. **That is not recorded as a cause, because it has not
been measured as one.** It is a gap.

### A false negative in this probe's own gate

The first run of the A/B reported both modes refused. The parameter is a
boolean that accepts `1` and `0` and reports `Y` and `N`, and the readback was
compared against the digit that had been written, so a write that had
succeeded was rejected by the check meant to confirm it. Both spellings are
normalized before comparing now.

**The same shape as the four collected on 2026-11-25**: the gate was reporting
on its own comparison rather than on the system. Worth noting that this one
failed safe — it refused to print numbers rather than printing mislabeled
ones, which is the behavior the earlier four did not have.

---

## 2026-11-25 — which USB controller carries the debug bridge

Same image. The i.MX 8M Mini has two independent universal serial bus (USB)
controllers, and the reference manual, the schematic and the connector
silkscreen number them differently, so they are named here by register address
— which is what the kernel prints and what the device-tree node carries.

```
# dr_mode, from /sys/firmware/devicetree/base/soc@0/bus@32c00000/
usb@32e40000   status okay   dr_mode otg    disable-over-current
usb@32e50000   status okay   dr_mode host

# which driver instance landed where
ci_hdrc.0    driver=ci_hdrc   of_node=/soc@0/bus@32c00000/usb@32e40000   role gadget
ci_hdrc.1    driver=ci_hdrc   of_node=/soc@0/bus@32c00000/usb@32e50000   role host

# the device-side controller
/sys/class/udc/ci_hdrc.0   state "not attached"   function ""   current_speed UNKNOWN

# the host side enumerated its root hub and nothing else
/sys/bus/usb/devices/   1-0:1.0  usb1
```

**The debug bridge would come out of `ci_hdrc.0`, at `usb@32e40000`** — the
USB-C connector on the module, the only controller in device role. The route
is intact and unused: the controller is registered as a device controller,
`/sys/kernel/config/usb_gadget` is empty, and the daemon is absent:

```
# command -v adbd
(nothing)
# systemctl list-unit-files | grep -iE "adb|android"
(nothing)
```

This confirms from the hardware side what was previously established from the
image contents. Neither USB interrupt line has fired once:

```
  217:          0          0          0          0     GICv3  72 Level         32e40000.usb
  218:          0          0          0          0     GICv3  73 Level         32e50000.usb
```

**Consequence for the throughput question:** the bridge reaches Linux, not the
Cortex-M7, so its speed cannot move the figure that matters. The inter-chip
link is the only path to that core. The bridge was also not inside any timed
loop in this file — those ran on the board, which is why a 275 us round trip
is observable at all, a bridge command round trip being milliseconds.

---

## 2026-11-25 — our kernel runs the OTHER protocol variant, and that explains both sides

Read from the running system, image `lmp-base` 4.0.22 with kernel
`6.1.24-lmp-xeno4`. **Three statements in this file were measured on the
vendor image and do not hold on ours.** They are retracted here rather than
edited in place.

### The driver on this image does one transfer per exchange, not two

The controller counts transfers per size bucket, so one exchange against two
is directly observable:

```
before:  transfer_bytes_histo_256-511 = 17    transfers = 17
after one exchange:
         transfer_bytes_histo_256-511 = 18    transfers = 18
```

**One transfer, in the 256-511 bucket, and nothing in the 4-7 bucket at
all.** The packet dump agrees: `TX: len = 256` and `RX: len = 256`, a 4-byte
header followed by padding, every time.

The entry "two protocol variants exist" measured the opposite on the vendor
image - "every write produced **two** transfers - one in the 4-7 byte bucket,
one in the bucket matching the payload" - and concluded "this board runs the
two-transfer variant". That was true of the image it was taken on. **This
image runs the fixed-length variant**, which is the one the protocol document
explicitly rejects.

The recipe says why, and it was never a mystery once looked at:

```
SRC_URI = git://github.com/arduino/portentax8-x8h7.git;branch=main
SRCREV  = c0b3550691d234c043b5cd69b36275154cb19a8f
```

The same entry already recorded that the driver on that project's `main` does
one transfer of a constant size. Our build pins `main`. The vendor's shipped
image did not.

**`spi-fixed-length` is absent from this device tree and the driver uses a
constant length anyway**, so the inference that its absence selects the
two-transfer model does not hold for this revision. Whether this driver has a
device-tree switch at all is unresolved: `INHERIT += "rm_work"` removed the
fetched source after the build, and `bitbake -c unpack x8h7` restores it.

### What that does to this morning's diagnosis

The earlier entry today recorded a second defect, "only the first byte
survives", and called it a transmit reload fault. **The variant mismatch
accounts for it without a second fault.** Our coprocessor firmware arms a
4-byte header phase, expects chip-select to lift, and arms a payload phase
for the length the header declared. The host instead clocks 256 bytes inside
one chip-select assertion. So the first four bytes - the header phase - go out
correctly and are received correctly, and the remaining 252 are clocked out of
a peripheral with nothing armed behind it. After that the two sides are a
phase apart, which is when only the leading byte arrives.

That also makes the length rejection a symptom rather than the disease. 1020
is what a payload-phase design declares; the fixed-length host has 248 bytes
of usable buffer in a 256-byte frame and could never accept it.

### And it explains why the vendor firmware was silent on this kernel

`MEASURED_link.md`, taken this morning before our image was flashed, recorded
the vendor firmware 0.0.2 resident, healthy, idling in `wfi`, and the link
carrying nothing but `0xFF`. That firmware implements the two-transfer
protocol its own document describes. This kernel's driver does not speak it.

**So restoring the vendor firmware does not restore the bridge on this
kernel**, and the timeout from the firmware-version attribute is the measured
form of that. One caution: a variant mismatch predicts the coprocessor's
header bytes arriving and the rest being wrong, which is what OUR firmware
produced. The vendor firmware produced total silence instead. Both are
consistent with a mismatch and the second is not explained by it in detail,
so this is the best available account rather than a settled mechanism.

### The bus is configured for 20 MHz on this image, not 10

```
spi-max-frequency = 01 31 2d 00   = 20,000,000
```

The entry "the clock is half what was recorded" measured 10 MHz and corrected
every capacity figure in this file downward on the strength of it. **That was
the vendor image.** It also predicted this exactly: "An image with the
vendor's current overlay would clock the same silicon at 20 MHz and double all
of it. Record the clock beside any throughput number, or a later reading cannot
tell a faster link from a changed design."

The prediction is now the situation. The module clock is 50 MHz and divides
only by integers, so a request for 20 yields 16.67 MHz rather than 20. **Every
throughput and cadence number in this file was taken at 10 MHz on the other
image and none of them describe this one.** They are not corrected here,
because correcting them by arithmetic would replace measurements with
estimates; they need retaking.

### The overlay on this image is the newer one

The x8h7 node, read from the live tree:

```
compatible         "portenta,x8h7"
flow-ctrl-gpios    00 00 00 5b  00 00 00 0e  00 00 00 01
interrupt-parent   00 00 00 5b
interrupts         00 00 00 09  00 00 00 08
spi-max-frequency  01 31 2d 00
```

`flow-ctrl-gpios` is **present**, alongside `interrupts` and
`interrupt-parent`. The clock entry recorded "a search of this board's entire
live device tree finds no `flow-ctrl` property at all" and used that to
identify the image as the older overlay. True there; this image has both.

### A symbolic link defeated two probes in a row

`find /proc/device-tree -name "x8h7*"` returned nothing, twice, and was
reported here as "no x8h7 node in the live device tree" while the driver was
bound to that very node. `/proc/device-tree` is a symbolic link to
`/sys/firmware/devicetree/base`, and `find` treats a symbolic link as a leaf
unless given `-L`. The same command with `-L` lists six x8h7 nodes.

The binding was what gave it away, because it names the node outright:

```
spi2.0   driver: x8h7   of_node: .../spi@30840000/x8h7@0
```

**Ask the thing that is working what it is attached to**, rather than
searching the tree for where it ought to be.

---

## 2026-11-25 — our image is flashed, and the host refuses it on LENGTH

Taken against our Cortex-M7 image, 28384 bytes, md5
`799b239e335f5ffcd64b8b48bc7c58d3`, built from the sources that produced the
150-exchange run; and against kernel `6.1.24-lmp-xeno4`, whose `x8h7_drv`
carries the real packet dump at 376 bytes rather than the 24-byte stub.

**This answers the question three attempts from the coprocessor side could
not, and the answer retracts how the fault was described.** The standing
description was "the controller still rejects what it reads", with the
remaining unknown being "what the controller actually samples". It samples
our header correctly. It refuses the length that header declares.

### The flash, staged, with the silicon read before and after

```
local image: 28384 bytes  md5 799b239e335f5ffcd64b8b48bc7c58d3
             sp 240054c0  reset 08001bf9

=== 1. what is resident now
    sp 24080000  reset 08002ded
=== 2. push, then compare checksums across the link
    799b239e335f5ffcd64b8b48bc7c58d3  /home/fio/m7-ours.bin
    checksums agree
=== 3. program, verify, reset
    ** Programming Started **    ** Programming Finished **
    ** Verify Started **         ** Verified OK **
    ** Resetting Target **
=== 4. what is resident now, read from the silicon
    sp 240054c0  reset 08001bf9
    MATCHES the local file - our image is resident
```

**Step 4 is the step that counts.** "Verified OK" is a claim about the write.
The vector table read back over the debug interface is the claim that the
part holds this image, and the two differ whenever a verify reads back the
same wrong thing that was written.

**And the board was carrying the vendor's firmware when this session
started**, which the earlier entry today was taken against:

```
0x08040000: 30 2e 30 2e 32 2d 6e 65 78 74 2d 30 39 38 30 34 36 33 ...
            "0.0.2-next-0980463-20221013"
```

So `MEASURED_link.md`'s "the coprocessor sends nothing at all" describes the
VENDOR firmware idling in `wfi`, not ours. Two different silences, one file
each, and they were a reflash apart.

### What the driver dumped, with our image running

Three reads of the firmware-version attribute, which is the peripheral `0x09`
request. Transfers moved 14 to 17, so three exchanges happened. Long runs of
zero bytes are elided and marked; nothing else is altered.

```
[  533.408019] Send: Header size 4 0004, checksum 5551 OK
[  533.413647] x8h7_spi_trx: TX: len = 256, data = [ 04 00 51 55 09 10 00 ... ]
[  533.486464] x8h7_spi_trx: RX: len = 256, data = [ FC 03 A9 56 00 00 ... ]
[  533.559126] x8h7: header claims 1020 bytes, buffer holds 248, discarded (1 so far)
[  533.670333] x8h7_h7_pkt_get:ERROR:timeout expired
```

**`FC 03 A9 56` is our header, byte for byte.** Size `0x03FC` is 1020
little-endian; checksum `0x56A9` is 1020 exclusive-ored with `0x5555`. It is
the exact word this project read out of the coprocessor's transmit buffer in
memory on 2026-11-24 and recorded as `0x24000800: 56a903fc`.

So every statement made from the coprocessor side was true. The bytes were
right, the arming was on time, the engine never refused, and the header
reached the host intact. **The checksum was never the problem.** The host
rejects the frame because 1020 is larger than the 248 bytes its receive
buffer holds, and it says so in those words.

**The number was already in this repository and was read as the other side of
the same wall.** `MEASURED_link.md` records "the buffer is `X8H7_PKT_SIZE`,
which is 248 in this revision and not the 1024 recorded in the plan", and the
priming entry records our side refusing the controller's legitimate 1188 as
oversize. Both halves of the mismatch were measured, a day apart, and neither
was turned around to ask what our own 1020 looked like from the host.

### A second, separate defect: only the first byte survives

The two exchanges after the first received something different:

```
[  533.828296] x8h7_spi_trx: RX: len = 256, data = [ FC 00 00 00 ... FC 00 ... ]
[  533.900919] x8h7: header checksum 0000 does not match size 252 (expected 55A9), discarded (12 so far)
```

Size `0x00FC` is 252 and the checksum is zero, because only the leading `FC`
arrived and the rest of the header is zeros. The byte recurs at irregular
intervals through the 256-byte window rather than at a fixed stride.

**That is a transmit-reload fault, and it is not the length problem.** The
first exchange after a reset delivers all four header bytes; the ones after
it deliver one. Raising or lowering the declared length will not touch it,
and the two have to be fixed and measured separately or each will mask the
other's progress.

### What to change, and the decision it forces

The declared payload has to fit what the host will accept, which is 248
bytes. That reopens the design question the priming entry left open from the
other direction: declaring a constant maximum payload every exchange is what
keeps the payload phase a fixed size and the header parse out of the arming
window, and 248 is now the ceiling on that constant rather than 1024 or 2048.
Whether the superframe limit is 248, or 248 per exchange with a frame spanning
several, is the choice; this entry does not make it.

### Four false negatives in one session, and the recorded cure for one

Finding the board cost more than reading it, every time for the same reason:
a check that cannot see something reported that the thing was absent.

- **An empty `adb devices` was read as "no board".** `tools/probe.py` has
  carried the cure in its header since it was written: a board can boot
  perfectly and present no device over the universal serial bus at all,
  measured here across every cable, connector and role combination, so that
  list is not evidence about the board. The route is secure shell.
- **A disconnected wired adapter on the host was offered as evidence.** The
  board reaches the network through the switch, not through this host's port.
- **A ping that failed while port 22 answered.** Reachability was reported
  from the ping. The protocol with the service on it is the test.
- **A port scan that withheld the handshake lines got silence from every
  port.** Where a board sits behind a bridge chip that line is wired to
  reset; where the port is native to the device it is the host saying it is
  listening, and two stacks on this bench gate output on it. Withholding it
  silences exactly the devices that have no bridge to protect.

The board was found by asking the name service for it, which took one query.

---

## 2026-11-24 — the recovery path, proved by using it

The claim the whole staging plan rests on: a bad Cortex-M7 image can be
replaced from Linux, with no probe, no cable and no jumper. Tested by doing
it, in two steps, on the stock firmware before anything of ours went near it.

### Step 1 — read and verify. Nothing written.

```
Info : imx_gpio GPIO JTAG/SWD bitbang driver
Info : imx_gpio mmap: pagesize: 4096, regionsize: 131072
Info : clock speed 1805 kHz
Info : SWD DPIDR 0x6ba02477
Info : stm32h7x.cpu0: external reset detected
target halted due to debug-request, current mode: Thread
xPSR: 0x01000000 pc: 0x08002dec msp: 0x24080000
Info : Device: STM32H74x/75x
Info : STM32H7 flash has dual banks
Info : Bank (0) size is 1024 kb, base address is 0x08000000
verified 461248 bytes from file ... in 0.465493s (967.657 KiB/s)
```

Serial wire debug, bit-banged over the application processor's own
general-purpose input/output lines, reaches the coprocessor and reads its
flash at about 970 kilobytes per second. The flash contents matched the image
on disk exactly.

### Step 2 — a real erase and write of the same image

```
** Programming Started **
Warn : Adding extra erase range, 0x080709c0 .. 0x0807ffff
** Programming Finished **
** Verify Started **
** Verified OK **
** Resetting Target **
```

### What survived it

|  | before | after step 1 | after step 2 |
|---|---|---|---|
| bridge firmware version | readable | readable | readable |
| analog channel 0 | 5541 | 5605 | 5548 |
| analog channel 1 | 6402 | 6513 | 6250 |
| controller area network interfaces | — | 2 | `can0 can1` |
| real-time clocks | — | — | `rtc0 rtc1` |
| Linux uptime | 7209 s | 7209 s | 7252 s |

The analog values move every read, so those are live rather than cached. The
Linux uptime climbing without resetting is the part that matters: the
coprocessor was halted, erased, rewritten and restarted while the operating
system that did it kept running.

**What this costs, so nobody is surprised later.** Any flash access over this
path halts the coprocessor, which takes the bridged analog, general-purpose
input/output, controller-area-network and clock devices down with it until the
reset. On this board that is a few seconds of interruption. On a board where
the coprocessor is driving something, it would not be acceptable, and the
reset at the end is what brings it back - a command that fails before reaching
it leaves the coprocessor halted and those devices absent until it is run
again.

### A correction: the two firmware paths are the same file

A note taken from the vendor's documentation said the path its flashing
script reads differs from the path its instructions tell you to copy an image
to, and that an image copied as documented would be ignored. On this image
that is wrong:

```
/usr/arduino/extra/STM32H747AII6_CM7.bin
    -> ../../../usr/lib/firmware/arduino/stm32h7-fw/STM32H747AII6_CM7.bin
    (461220 bytes)
```

It is a symbolic link into the documented directory, so both paths reach one
file and the documented procedure works. The 66 bytes an ordinary listing
reports for it are the length of the link text.

---

## 2026-11-24 — identity answers, and refuses correctly

Run on a simulated Cortex-M using the same compiler the firmware uses. Granted
and refused, side by side, because the refusal is the half that is easy to get
wrong and impossible to check by reading.

```
REPORT-BEGIN asked-for major 1          REFUSAL-BEGIN asked-for major 99
schema     1.0005                       schema     1.0005
speaks     1                            speaks     1
appid      portenta-x8-m4 fw 0.1.0      REFUSAL-END
project    Portenta X8 bring-up
board      arduino_portenta_x8
built      Nov 23 2026 22:16:06
uptime     0d 00:00:00
attest     none
link       x8h7 byte pipe, framed
REPORT-END
```

**Nine lines granted, two refused.** Asked for a major it does not speak, the
device emits the frozen preamble and stops. A caller then knows which schema
and which majors it is talking to, instead of hitting a parse failure or a
timeout — and the specification calls emitting the body anyway the violation,
not a kindness.

The `unit` field is absent, which is correct and deliberate: the registry
records this as a one-board project, and a report carrying `unit 1` would
disagree with the registry about what this project is.

### A bug this found that the selftest did not

`whoami_app_render` filled the buffer and returned a length without
terminating it. Defensible on paper. In practice anything handed a character
buffer is eventually printed with `%s` — and when a short refusal was rendered
into a buffer still holding the previous, longer report, the leftover bytes
printed too. **It looked exactly like a device leaking a body it had just
refused to send.**

Every existing assertion missed it because they all cleared the buffer first,
which real callers do not. Fixed by always terminating, and covered by new
cases that deliberately fill the buffer with junk and require
`strlen(buf) == returned length` — plus one requiring a refusal to be strictly
shorter than a granted report, since equal lengths would mean a body went out.

**The lesson is the general one: printing the real output found what counting
assertions did not.** The test was green through the whole bug.

---

## 2026-11-24 — the link cadence, measured: 2380 exchanges per second

`python tools/linkbench.py` — the measurement that decides where the
reduction boundary goes. Each sample is one bridged-converter read, which the
vendor's protocol document states is polled rather than cached, so one sysfs
read is one request and one response across the link.

```
single channel, 2000 samples over 0.84 s
  round trip   min    275.2 us   p50    302.5 us   p90    646.7 us
               p99   1546.3 us   max   2220.2 us   mean    403.0 us
  CADENCE      2380 round trips per second sustained

all 8 channels in sequence, 200 sweeps over 0.73 s
  per sweep    min   2369.8 us   p50   3042.4 us   max  18385.2 us
  per channel     380.3 us  (p50 sweep / 8)
  CADENCE      2200 channel reads per second sustained

before:  die 62.0 C   throttle cpufreq=0 devfreq=0
after:   die 61.0 C   throttle cpufreq=0 devfreq=0
die temperature over the run: min 59.0 C  max 61.0 C
did not throttle at any sample point, so the timing is the link's
```

**The part was not throttling**, and the temperature fell slightly during the
run, so this is the link being measured and not the thermal situation wearing
its clothes.

### What it settles

**Per-exchange fixed cost is roughly 275 microseconds.** That is the floor for
a few bytes of payload, so it is overhead — driver, scheduling, bus setup and
coprocessor turnaround — not wire time. Eight channels costing eight times one
channel confirms the cost is per *exchange* and not per byte.

**Derived, not measured:** 1024 bytes at the device tree's 20 megahertz is
about 410 microseconds of wire time, so a full-payload exchange should cost
roughly 275 + 410 = 685 microseconds, giving on the order of **1.4 to 1.5
megabytes per second** of usable bulk transfer. Clearly labeled as arithmetic;
it needs its own measurement with real payloads.

**The decisive finding: batching is mandatory, and bandwidth is not the
problem.**

| Load | As blocks of 1024 bytes | Per sample |
|---|---|---|
| 4 channels at 4 kSPS, 4 bytes each = 64 kB/s | ~63 exchanges/s — **about 4% of capacity** | 4000 exchanges/s — **impossible** |
| same at the converter's top rate = 512 kB/s | ~500 exchanges/s — **feasible** | far beyond reach |

> **Revised twice on 2026-11-24, and the second time by measurement.** The
> percentages assumed a 20 MHz bus, which this board does not have: its device
> tree says 10 MHz. The corrected arithmetic is in "the clock is half what was
> recorded" below. The 64 kB/s row survives at about 7% instead of 4%; the
> top-rate row moved to about 55% — and then the frequency sweep below
> measured it at about 100%, which is the figure to use.

The ceiling is **2380 exchanges per second**. A design sending one exchange
per sample set needs 4000 per second at only 4 kSPS and cannot have them. The
same data in blocks costs about 4% of the link.

So the earlier worry was aimed at the wrong thing. **Raw sample blocks can
cross to Linux** — at the modest rate for a few percent of capacity, at the
top rate for roughly a third — which means the math split is a free choice
rather than something the transport forces. What the transport does force is
blocking: never one exchange per sample.

### The distribution is multi-modal, which the percentiles hid

A later run with a histogram added. Same cadence (2457 exchanges per second),
same thermal result (61 to 63 degrees Celsius, no throttling at any sample).

```
  round trip   min    277.7 us   p50    303.9 us   p90    640.2 us
               p99    898.2 us   max   2528.3 us   mean    390.4 us
               sd     165.3 us   jitter p99-p50 594.3 us   max-min 2250.6 us

  distribution (bulk to p99, then an explicit overflow row):
    276.2 -   399.1 us | ####################################################  1600  80.0%
    399.1 -   522.0 us |                                                         13   0.7%
    522.0 -   645.0 us | ######                                                 200  10.0%
    645.0 -   767.9 us | ###                                                    102   5.1%
    767.9 -   890.8 us |                                                          2   0.1%
    890.8 -  1013.7 us |                                                          5   0.2%
   1013.7 -  1136.6 us |                                                          3   0.1%
   1259.5 -  1382.4 us |                                                          4   0.2%
   1505.3 -  1628.2 us | #                                                       26   1.3%
   1874.0 -  1996.9 us |                                                         11   0.6%
   2119.8 -  2242.7 us |                                                         11   0.6%
   2242.7 +          us | #                                                       20   1.0%   <- beyond p99
```

**Three populations, not one spread.** 80% of exchanges land in a tight peak
around 300 microseconds. A second, clearly separated cluster of about 15% sits
at 520 to 770 microseconds — **roughly double the first** — and then a thin
tail of about 2% scattered out past 2.2 milliseconds.

**The second mode is a missed poll, and the arithmetic agrees.** The link is
master-polled, so a request arriving just after a poll waits for the next one.
If the first mode is the poll interval, the second mode should be two
intervals, and it is: about 300 and about 600 microseconds, against a measured
cadence of 2457 per second, or 407 microseconds mean. So that 15% is not
jitter in any useful sense — it is one extra poll cycle, and it is bounded.

**Why this mattered enough to add the histogram.** A median of 304 and a 99th
percentile of 898 is equally consistent with a broad smear, where no exchange
is predictable, and with what is actually happening — a dependable peak plus a
quantized penalty. Those demand different designs. The real shape is the
friendlier of the two: individual exchanges are mostly predictable, the common
failure is one extra poll rather than an arbitrary delay, and only the sparse
tail is genuinely unbounded.

**What to budget.** Assume about 300 microseconds and be wrong a fifth of the
time. Budget 650 for a typical worst case, and have buffering that survives
2.5 milliseconds without losing data.

### The long tail, which any design has to absorb

The median is 302 microseconds and the 99th percentile is 1546 — **five times
worse** — with a single-channel maximum of 2220 and an eight-channel sweep
reaching 18385 microseconds. That jitter is real and it is not rare enough to
ignore.

A block-based protocol behind a depth-one overwriting queue absorbs this
without noticing. A per-sample protocol, or any filter with memory sitting
downstream of the link, would not: it would see its own time constant change
whenever the tail hit. Which is the reason the design already computes
anything stateful where the data is produced and sends only results across.

---

## 2026-11-24 — the board enumerated, both transports work, and one field settles it

The board appeared on universal serial bus (USB) as `2341:0061` after a long
hunt, and the bring-up probe now works over **both** routes.

```
COM<n>   USB Serial Device    2341:0061  ser=<unit serial>
adb devices:  <unit serial>   device  transport_id:1

USB\VID_2341&PID_0061\<serial>          USB Composite Device
USB\VID_2341&PID_0061&MI_00\...         USB Serial Device (COM<n>)
USB\VID_2341&PID_0061&MI_02\...         ADB Interface
```

The gadget presents three interfaces: a composite parent, the serial function,
and the debug-bridge interface. Both the serial port and the bridge appear
together, because they are two functions of one gadget — so if one is missing
the other will be too, and seeing neither says nothing about which is at fault.

### The one field that tells you whether a host has enumerated the board

This is the useful artifact from a long diagnosis, because almost everything
else looks identical whether a host is attached or not:

| Field | No host | Host attached |
|---|---|---|
| `/sys/class/udc/*/state` | `suspended` | **`configured`** |
| `/sys/class/udc/*/current_speed` | `UNKNOWN` | **`high-speed`** |
| `/sys/class/typec/port0/data_role` | `[device]` | `[device]` |
| `/sys/class/typec/port0-partner` | present | present |
| `/sys/kernel/config/usb_gadget/g1/UDC` | bound | bound |
| `adbd` process | running | running |

**Read `udc/*/state`. Nothing else discriminates.**

### RETRACTED: the Type-C partner node is not evidence of a host

An earlier reading in this session treated an empty `port0-partner` role
attribute, and then the node's presence, as showing whether anything was
attached. **Both readings were wrong.**

The partner node exists whether or not a host has enumerated the board, and
this driver leaves its `data_role` and `power_role` attributes empty either
way. So the field moved while the conclusion drawn from it did not, which is
the worst kind of indicator.

Left here rather than deleted, because the reasoning that produced it — "the
Type-C layer must know what is attached, so ask it" — is sound and will
recur. The answer is that on this driver it does not report that usefully, and
the device-controller state does.

### Both probe transports proved against hardware

```
python tools/probe.py                      -> over the debug bridge, exit 0
python tools/probe.py --host <address>     -> over secure shell, exit 0
```

Each produced a complete capture. Worth having both: the bridge is the
vendor's documented route, and secure shell over Ethernet is what carried this
project for the hours when USB would not appear at all.

---

## 2026-11-24 — the board answered, and the i.MX Cortex-M4 question is settled

Reached over secure shell on Ethernet, after setting the carrier's Ethernet
switch to all positions off. **Universal serial bus (USB) is still dead** and
remains unexplained — the board has never once presented a USB device — but it
no longer blocks anything.

`python tools/probe.py --host <address>`

Addresses and the board's unique hostname suffix are redacted here on purpose;
they identify a specific unit and a specific network.

### Why the obvious hostname never resolved

```
Linux portenta-x8-<16 hex digits> 5.10.93-lmp-standard #1 SMP PREEMPT aarch64
DEFAULT_HOSTNAME="portenta-x8"
```

The *default* is `portenta-x8`, but the running hostname has a per-unit suffix
appended. Every attempt at `portenta-x8.local` was therefore always going to
fail, and that was a dead end rather than evidence about the network.

### Image and processor

```
ID=lmp-xwayland       VERSION=4.0.3-674-88       IMAGE_VERSION=674
LMP_MACHINE=portenta-x8   LMP_FACTORY=arduino   LMP_FACTORY_TAG=devel
4 x aarch64, fp asimd aes pmull sha1 sha2 crc32
Mem: 1.9Gi total, 1.1Gi free
```

### The bridge firmware is from 2022

```
$ cat /sys/kernel/x8h7_firmware/version
0.0.2-next-0980463-20221013
$ cat /sys/kernel/x8h7_firmware/chip_uid
ABSENT
```

October 2022. Worth noting before any conclusion is drawn about vendor firmware
behavior, because that is not a current build. The unique-identifier entry does
not exist in this version at all, so the vendor flashing script's version
comparison is the only sysfs field to rely on.

### Every bridge kernel module is loaded, and the byte pipe exists

```
x8h7_drv   16384  8 x8h7_ui,x8h7_h7,x8h7_can,x8h7_gpio,x8h7_rtc,x8h7_pwm,x8h7_adc,x8h7_uart
industrialio 65536 1 x8h7_adc

crw-rw---- 1 root dialout 204, 5 /dev/ttyX0
crw------- 1 root root    235, 0 /dev/x8h7_h7
crw------- 1 root root    511, 0 /dev/x8h7_ui
```

**`/dev/x8h7_ui` is present**, which is the channel this project's whole design
rides on. `/dev/ttyX0` is at major 204 minor 5 exactly as predicted from the
driver source.

**One design consequence, and it is not cosmetic: the byte pipe is
`crw------- root root`.** The host client will need either privilege or a rule
granting a group access to it. Better found now than when a client fails with
a permission error that reads like a missing device.

The bridged analog-to-digital converter is live as an industrial
input/output device (`iio:device0 -> x8h7adc`), and the bridge's
general-purpose input/output appears as `gpiochip160` — matching the base
address in the vendor device tree.

**The debug lines are already exported:** `gpio8`, `gpio10` and `gpio15` —
which are the data, reset and clock lines the vendor's flashing script
bit-bangs. So that path has been set up on this unit rather than merely being
theoretically available.

### The i.MX Cortex-M4: the kernel is ready, the device tree is not

This was the open question, and it has a precise answer rather than a yes or
no.

```
$ ls /sys/class/remoteproc/
(directory exists and is EMPTY)

$ zcat /proc/config.gz | grep -iE 'REMOTEPROC|RPMSG|MAILBOX'
CONFIG_REMOTEPROC=y
CONFIG_IMX_REMOTEPROC=y
CONFIG_RPMSG=y
CONFIG_RPMSG_VIRTIO=y
CONFIG_RPMSG_NS=y
CONFIG_HAVE_IMX_RPMSG=y
CONFIG_MAILBOX=y
CONFIG_IMX_RPMSG_PINGPONG=m
CONFIG_IMX_RPMSG_TTY=m

$ dmesg | grep -i rpmsg
[    0.272904] imx rpmsg driver is registered.

$ ls /proc/device-tree/reserved-memory/
linux,cma   optee_core@be000000   optee_shm@bfe00000
```

So: **remote-processor and remote-processor-messaging support is compiled in
and the driver registers at boot.** What is missing is the device-tree side —
there is no Cortex-M4 node and no memory carve-out for it, only the
trusted-execution and contiguous-allocator regions. With nothing described,
no remote-processor instance is created, which is why the directory is empty.

This **upgrades** the earlier reading. `HARDWARE_FROM_MANUAL.md` established
only that the core is absent from the vendor's device-tree layer, and left open
whether the shipped kernel could drive it. It can. The gap is a device-tree
node plus a reserved-memory region — and two example clients ship as loadable
modules — rather than a kernel rebuild.

That does not make it free, and it stays out of scope here. But it changes the
question from "is this even possible on the shipped image" to "is a
device-tree overlay worth the effort", which is a different and much more
answerable one.

### Die temperature: 62 degrees Celsius at idle, and that is the finding

```
thermal_zone0  type=cpu-thermal  temp=62000      (millidegrees)
cpu-thermal  trip_point_0_temp=75000  type=passive
cpu-thermal  trip_point_1_temp=95000  type=critical
cooling_device0  type=thermal-devfreq-0  cur=0  max=1
cooling_device1  type=thermal-cpufreq-0  cur=0  max=1
cpu0..3  cur=1200000/1600000  min=1200000  max=1600000  gov=ondemand
available frequencies: 1200000 1600000
load average: 0.09, 0.10, 0.04     up 7 min
```

**62 degrees Celsius at idle**, seven minutes from boot, load 0.09, nothing
throttling. Not in danger — but only 13 degrees of headroom before the kernel
starts reducing frequency, reached while doing nothing.

**No fan and no heatsink on this unit.** There are no hardware-monitor entries
and no fan cooling device. The only two cooling devices are frequency
reducers, which is the kernel stating that its sole response to heat is to
slow down. The carrier has a fan connector and this image carries the
pulse-width-modulation fan driver as a loadable module, so a fan is supported
and simply absent.

**Why this is a design input rather than trivia.** The tenant planned for this
platform streams continuously, which is sustained load rather than bursts. A
part already at 62 degrees idle will reach the passive trip under that load
and drop to the lower frequency step. The symptom would be the link cadence
sagging — which looks exactly like a transport problem, and would send
somebody hunting the polling rate before suspecting temperature.

So the link measurement that decides the reduction boundary **must record die
temperature and the throttling state alongside the throughput number**, or it
will measure a thermally limited machine and call it a protocol limit.

To watch rather than spot-check:

```sh
watch -n2 'cat /sys/class/thermal/thermal_zone0/temp \
                /sys/class/thermal/cooling_device1/cur_state'
```

A non-zero second value is throttling.

### The platform runs containers, and that changes where our code should live

```
$ docker ps
  x8-provisioning | hub.foundries.io/arduino/arduino-iot-cloud-provisioning | Up
  x8-devel        | hub.foundries.io/arduino/arduino-ootb-python-devel      | Up
  x8-webapp       | hub.foundries.io/arduino/arduino-ootb-webapp            | Up

Docker version 20.10.14-ce
m4-proxy.service  ExecStart=/usr/bin/m4_proxy        <- NATIVE, not a container
```

Three containers out of the box, including the web interface that answers on
port 80. The coprocessor bridge daemon is a native binary, not containerized.

The socket is root-only from the ordinary account, and `sudo` wants a
password — so container inspection is not something a plain login can do.

### The development container has the standard library the base image lacks

This is the platform's answer to the trimmed base image, and it is worth
knowing before anyone tries to add packages to the root filesystem — which
cannot be done anyway, since `/usr` is mounted read-only and there is no
package manager and no pip.

| | base image | `x8-devel` container |
|---|---|---|
| Python | 3.10.4 | 3.9 |
| `statistics` | **absent** | present |
| pip | **absent** | 22.0.4 |
| numpy | absent | absent, but installable |

**So the idiom is: do not modify the base image, work in a container.**

### What a container can and cannot see, which is a design constraint

Checked from inside `x8-devel`:

```
/sys/bus/iio/devices/iio:device0      visible
/sys/class/thermal/thermal_zone0      visible, read 64000
/dev/x8h7_ui                          NOT VISIBLE
```

Sysfs comes through, so the bridged converter and the thermal zones are
readable from a container with no special arrangement. **The byte pipe does
not**, because character devices are not passed in by default.

**Why this matters for this project.** The design has a Linux-side aggregator
talking to the coprocessor over that byte pipe, and this platform's deployment
model is a container. So the two have to be reconciled deliberately:

- the device must be passed into the container explicitly, and
- it is `crw------- root root`, so the container needs privilege or the device
  needs a rule granting a group access.

Neither is hard. Both are the kind of thing discovered at the worst moment if
not written down now — a container that starts cleanly and then cannot open
its only channel, reporting a permission error that reads like a missing
device.

### Services and the flashing path

```
m4-proxy.service              active  running
m4-led-forwarder.service      active  exited
stm32h7-program.service       active  exited
monitor-m4-elf-file.service   inactive dead
```

`/usr/arduino/extra/` holds the whole flashing kit: `program.sh`,
`program-h7.sh`, `openocd_script-imx_gpio.cfg`, `reset.sh`,
`load_modules_pre.sh`, `load_modules_post.sh`, `unload_modules.sh`, and
`STM32H747AII6_CM7.bin`.

**The image filename names the AI package**, independently confirming the
112-pin part from a third source.

---

## 2026-11-23 — the carrier's boot-select switch has two positions, both off

Read off the hardware. Worth recording because the carrier's datasheet
describes this switch only as "all positions ON" or "all positions OFF" and
never says how many positions there are.

```
BOOT SEL (SW1):  position 1 = OFF
                 position 2 = OFF
```

All off is NORMAL operation mode, which is the setting this project wants, and
it agrees with the board booting its operating system — two independent
observations of the same thing.

Still unread on this carrier: the Ethernet center-tap switch (SW3), which is
the one that decides whether this board has a network at all.

---

## 2026-11-23 — the board definition builds, and the launch check is satisfied

Zephyr 4.5.99, software development kit 1.0.1. **Host-side build results
only — no hardware was involved in anything below.** The board has never been
reachable from this machine; see the open questions at the end.

Both targets configure, compile and link:

```
-- Board: arduino_portenta_x8, qualifiers: stm32h747xx/m4
Memory region         Used Size  Region Size  %age Used
           FLASH:       16144 B         1 MB      1.54%
             RAM:        5632 B       288 KB      1.91%
     SRAM_D2_AXI:           0 B       288 KB      0.00%

-- Board: arduino_portenta_x8, qualifiers: stm32h747xx/m7
           FLASH:       17168 B         1 MB      1.64%
             RAM:        5632 B       512 KB      1.07%
```

### The Cortex-M4 image satisfies the Cortex-M7's launch check

This is the thing worth proving, because failing it produces no symptom at
all. Read out of the linked binary rather than inferred from the build:

```
$ od -A n -t x4 -N 8 build/m4/zephyr/zephyr.bin
 100015c0 08100a25

initial stack pointer : 0x100015C0
reset vector          : 0x08100A25
top byte of SP        : 0x10

M7 check  (sp & 0xFF000000) == 0x10000000  ->  PASS
```

The stack pointer is in the D2 memory seen over AXI, and the reset vector is
in flash bank 2 with the Thumb bit set. Both are what the vendor firmware
requires.

### The guard was proved to fire, not assumed to work

`app/src/main.c` carries a build assertion that turns this silent runtime
failure into a loud compile-time one. A control nobody has seen fire has not
been tested, so the mistake was planted deliberately — an overlay pointing
`zephyr,sram` at `&sram1`, the 0x30000000 alias — and the build refused:

```
error: static assertion failed: "This Cortex-M4 image would be SILENTLY
IGNORED by the Cortex-M7. Its stack must live in the D2 memory seen over AXI
at 0x10000000, not the same memory seen over AHB at 0x30000000. ..."
```

No binary was produced. The overlay was thrown away; it was never part of the
tree.

Both directions therefore shown: the correct configuration builds and
satisfies the check, and the plausible wrong one is refused by name.

---

## 2026-11-23 — repository created, nothing measured yet

Scaffolding only: license boundary, abbreviations glossary and its gate,
documentation skeleton, and the read-only bring-up probe. No hardware has been
touched.

The probe is deliberately read-only. It is run before anything else so that the
board's stock state is on record before this project changes any of it — there
is exactly one chance to capture what the board looked like before, and it is
before.

---

## TBD — not measured, and therefore not known

**Nothing in this section may be cited as evidence.** It exists so that an
unmeasured thing is visible as unmeasured rather than quietly absent. Each row
names what has to be connected or run, and the number that settles it.

### Board identity and stock state

- *Needs:* a Portenta X8 reachable over the Android Debug Bridge.
- *Run:* `python tools/probe.py`
- *Settles:* stock firmware version string, chip unique identifier, kernel
  version, operating-system image version. Everything later is stamped against
  these, so they are captured first.

### Is the i.MX Cortex-M4 reachable on the shipped image?

- *Needs:* the same.
- *Run:* the remote-processor section of `tools/bringup.sh`.
- *Settles:* whether `/sys/class/remoteproc/` exists and is populated, whether
  the kernel carries remote-processor and RPMsg support, and whether a
  reserved-memory carve-out is present in the live device tree.
- *Why it matters:* `HARDWARE_FROM_MANUAL.md` establishes only that the core is
  absent from Arduino's device-tree layer. "Absent from the vendor layer" and
  "unavailable on the image" are different claims and only the board can tell
  them apart. **A negative result is a result** and gets written up here.

### How fast is the inter-chip link, really?

- *Needs:* an echo sketch on the STM32's Cortex-M4 and the board reachable from
  the host.
- *Run:* `python tools/linkbench.py` — not yet written.
- *Settles:* round-trip latency distribution and sustained bytes per second at
  payload sizes up to 1024, which is the per-subframe ceiling.
- *The two targets that matter:* can it sustain roughly 64 kB/s, which is four
  channels at 4 kSPS and four bytes per sample; and can it sustain the
  converter's top rate, roughly 512 kB/s.
- *Superseded 2026-11-24:* the 2.5 MB/s in the next line is wrong — the bus is
  clocked at 10 MHz on this board, so the ceiling is about 1.25 MB/s. The
  reasoning about round trips is unaffected.
- *Why it matters:* the arithmetic ceiling of about 2.5 MB/s is not the binding
  constraint. The link is polled and capped at 1024 bytes per subframe, so
  64 kB/s needs about 64 round trips per second and the top rate needs about
  512. **This measurement decides where the reduction boundary goes** — how
  much the M7 must reduce before anything crosses to Linux — and that decision
  is deliberately not being guessed.

### Does the recovery path actually work?

- *Needs:* the board, and a copy of its own stock STM32 image read back first.
- *Run:* read back the image, then the vendor flashing script, then confirm the
  board returns.
- *Settles:* that a bad Cortex-M7 image is recoverable from Linux with no probe
  and no cable.
- *Why it matters:* this is the property the whole staging plan rests on. **A
  recovery path that has never been run is not a recovery path**, and the time
  to find that out is while the board is still running stock firmware, not
  after the first fork is flashed.

### Which pins can the converter actually use?

- *Needs:* the Portenta Mid Carrier pinout and the STM32H747 AI-package pin
  list.
- *Settles:* SPI, chip select, data-ready and clock pins that exist on the
  112-pin package *and* reach the carrier.
- *Why it matters:* the smaller package has no ports J or K. Pin assignments
  copied from documentation for the 168-pin part will name pins that do not
  exist, and that failure appears at bring-up rather than at compile time.

### Is the core supply configuration right? Settle this before the first Cortex-M7 flash

- *Needs:* the board schematic, or a measurement of the core supply rail.
- *Settles:* whether `power-supply` in the board device tree should stay
  `"ldo"` or become `"smps-ldo"` as on the nearest sibling board.
- *Why it matters more than the other open questions:* Zephyr's own binding
  warns that a value not matching the hardware **deadlocks the part during
  boot and prevents debugging or re-programming**. The conservative value was
  chosen deliberately — see the comment in
  `boards/arduino/portenta_x8/arduino_portenta_x8-common.dtsi` — but
  conservative is not the same as confirmed.
- *Recovery if it is wrong:* better here than on most boards. The application
  processor drives this part's boot-mode pin and its debug lines, so
  system-memory boot and re-flashing are reachable from Linux with no probe.
- *Only affects the Cortex-M7.* The Cortex-M4 does not configure the supply.

### What clock is the Cortex-M4 actually running at?

- *Needs:* the board, or the vendor firmware's clock configuration.
- *Settles:* whether `clock-frequency` on the Cortex-M4 target should be the
  240 MHz currently declared.
- *Why it matters:* nothing fails outright if this is wrong. Every delay,
  timeout and baud rate is simply wrong by the same ratio, which is a far
  worse way to find out.

### Are the console pins reachable on this carrier?

- *Needs:* the carrier pinout.
- *Settles:* whether `usart1` on PA9/PA10 comes out anywhere. It is declared
  but **disabled**, and no console is configured — otherwise whoever adds a
  print to find out why something is not working sees nothing, concludes that
  code never ran, and goes looking in the flash write and the launch check
  while the code was executing the whole time.
- *Note:* the sibling board's console pins cannot be copied — its "UART0" uses
  PI9, and port I does not exist on this package.

### Converter board

- *Needs:* a second ADS131M04 board built up. Three exist; one is populated and
  in use elsewhere.
- *Why it is listed here:* it is off the critical path on purpose. The link
  measurement and the protocol work run against a synthetic source behind the
  acquisition seam, so this build proceeds in parallel rather than blocking.

---

## 2026-11-24 — the clock is half what was recorded, and the request line is level-triggered

Both facts were read off the running board's own device tree while looking for
something else: which pin the coprocessor uses to ask for an exchange. Neither
was observed on hardware before today, and one of them contradicts a figure
this repository had been reasoning from since the plan was written.

### The bus is clocked at 10 MHz

```
# /proc/device-tree/soc@0/bus@30800000/spi@30840000/x8h7@0/spi-max-frequency
00989680          = 10,000,000
```

Four bytes, one big-endian cell, exactly 10 MHz. The plan and
`HARDWARE_FROM_MANUAL.md` recorded 20 MHz from the device tree with the Linux
driver asking for 25, both taken from the vendor's repository rather than from
this unit.

**Both of those were chased down the same day.** 20 MHz is real and sits on the
same property of the same node, in `meta-partner-arduino`'s
`ov_som_x8h7.dts`. 25 MHz has no source anywhere: the driver holds no clock
literal and simply reads the device tree property, so it cannot ask for more
than the tree gives it.

**This board is not running that overlay, and the giveaway is not the number.**
The overlay declares `flow-ctrl-gpios`; a search of this board's entire live
device tree finds no `flow-ctrl` property at all, and the live node carries
`interrupts`/`interrupt-parent` instead. Different node, not a different
setting. Image is `lmp-factory-image` 4.0.3-674-88.

**Which makes every figure below a property of this image.** An image with the
vendor's current overlay would clock the same silicon at 20 MHz and double all
of it. Record the clock beside any throughput number, or a later reading
cannot tell a faster link from a changed design.

**Read it carefully the first time.** The first read piped the value through
`tr -d "\0"` to strip padding and printed `98 96 80` — three bytes, because
that filter had eaten the leading zero of a four-byte cell. The number
happened to be unchanged by the damage. A value one byte shorter than it
should be is the kind of thing to confirm rather than accept, so it was read
again as a 4-byte cell and unpacked explicitly.

### What that does to the capacity figures

| | recorded before | corrected |
|---|---|---|
| Bus clock | 20 MHz | **10 MHz** |
| Raw wire ceiling | 2.5 MB/s | **1.25 MB/s** |
| Clocking time for a 1024-byte payload | 410 us | **819 us** |
| Fixed cost per exchange, measured | 275 us | 275 us |
| Achievable rate at full payload | — | **about 910 exchanges/s, about 930 kB/s** |

The 2380 exchanges per second measured earlier came from bridged-converter
reads, which carry a few bytes each. That figure is a measurement of the
**fixed cost** and it stands. It does not describe a link carrying full
payloads: at 1024 bytes the clocking alone is three times the fixed cost, so
the rate falls to about 910 per second.

**Two conclusions survive and one does not.**

Survives: **blocking is mandatory.** One exchange per sample set needs 4000
per second at only 4 kSPS, which was never available and is further out of
reach now.

Survives: **raw sample blocks can still cross to Linux.** Four channels at
4 kSPS is about 63 exchanges per second, roughly 7% of capacity rather than
the 4% recorded. The math split stays a free choice at that rate.

Does not survive: **the top rate is not comfortable.** 512 kB/s in full blocks
is about 500 exchanges per second — roughly **55% of capacity**, not the
"roughly a third" recorded earlier. And what binds there is the clock rather
than the cadence, which is the opposite of the conclusion drawn from the
cadence measurement alone. A design streaming at the converter's top rate over
this link has about half the capacity spare, not two thirds, and should expect
the reduction boundary to earn its place.

### The request line is level-triggered and active low

The question was which pin the coprocessor raises to ask for an exchange. The
answer on the host side, resolved through the device tree rather than assumed:

```
# .../spi@30840000/x8h7@0/
interrupt-parent:  0000006a        -> gpio@30200000, which is GPIO1
interrupts:        00000009 00000008
```

Pin **9** on GPIO1, and flag **8**, which is `IRQ_TYPE_LEVEL_LOW`.

> **Superseded 2026-11-24, later the same day.** The kernel overrides that
> flag: the driver asks for `IRQF_TRIGGER_FALLING` and `/proc/interrupts`
> reports the interrupt as `Edge`. The line must be **pulsed**, not held. See
> "two protocol variants exist" at the end of this file. Everything below
> about active-low and about the line being load-bearing still holds; only
> level-versus-edge was wrong.

**This settles a contradiction in favor of the file that was right.**
`HARDWARE_FROM_MANUAL.md` recorded the line as active low. The vendor's own
README says the coprocessor requests a transfer "by setting IRQ to 1", which
reads as active high. The board's device tree is the authority over both, and
it says level-triggered, active low.

**Level rather than edge is a constraint on the firmware, not a detail.** A
level-triggered request persists until it is withdrawn, so the coprocessor
must **hold** the line low until the exchange happens and release it
afterwards. A design that pulses it — which is what an edge-triggered line
would want — can have the request arrive while the host is not looking and
then be gone, leaving data queued on one side and a host that was never told.

**Still unknown: which STM32 pin drives it.** The host side is now exact; the
coprocessor side is a board trace that neither the protocol document nor the
device tree names, and a web search did not find it. It is recorded as unknown
rather than guessed, and `m7/src/x8h7_bus.c` treats the request line as an
optional device-tree property that is absent until somebody confirms it.

**Which costs less than it looks**, because the host polls. The measurement
above is the host initiating thousands of exchanges per second on its own, so
a coprocessor that never asks for one still gets them. The request line lowers
latency when the host backs off; it is not what makes the link work.

---

## 2026-11-24 — the frequency sweep, and the two things it overturned

Prompted by a good objection: 20 MHz may be a **nominal** figure rather than a
rate, so read the clock and time the bus instead of trusting a device-tree
ceiling. Both turned out to be right, and the sweep overturned a conclusion
and a claim that were already written down here.

Root is needed for all of this. The vendor's documented default login works;
no credential is recorded in this repository.

### The requested rate is not achievable, which settles the objection

```
# /sys/kernel/debug/clk/clk_summary
        ecspi3                 1  1  0   50000000
        ecspi3_root_clk        2  2  0   50000000
```

The module clock is **50 MHz**, and the controller divides it. So the serial
clock can only be 50/n: 50, 25, 16.67, 12.5, **10**, 8.33, 7.14, 6.25 and so
on.

**20 MHz is not on that list.** A device tree asking for 20 would get 16.67,
because the driver picks the largest achievable rate at or below what was
asked. A tree asking for 10 gets exactly 10, since 50/5 lands on it. So the
vendor's 20 MHz is a ceiling that the hardware rounds down from, and this
board's 10 MHz is a figure the hardware can actually produce.

### The idle link is silent — 1.26 exchanges per second

```
/proc/uptime                                        36206.69
/sys/class/spi_master/spi2/statistics/transfers        45674
```

**1.26 transfers per second**, averaged over ten hours of uptime.

This repository has been saying the host polls roughly 2400 times a second
unprompted. It does not. That figure was measured while the link was being
driven hard with bridged converter reads, so it describes a busy link; the
host exchanges when it has work and otherwise leaves the bus alone.

**That changes the status of the request line from optimization to
requirement.** A coprocessor with data and no way to ask would wait most of a
second for an exchange that happens for some other reason, or indefinitely if
nothing else needs the bus. The line is now wired - see below.

### The sweep itself

`tools/clocksweep_board.py`, 400 writes at each payload size through the
generic byte pipe, reading the kernel's own controller statistics rather than
guessing from wall time.

**Every write produces exactly two transfers**, which the size histogram
confirms rather than assumes: one bucket hit in 4-7 bytes, one in the bucket
matching the payload. That is the protocol's header-then-payload pair, and it
is also why the first fit attempted here was wrong - averaging a 4-byte
transfer with a 1020-byte one halves the byte count and averages the times,
which flattens the slope. Per **write**:

| payload | us per write | bytes per write | useful MB/s |
|---|---|---|---|
| 4 | 80.0 | 12 | 0.050 |
| 32 | 105.0 | 40 | 0.305 |
| 64 | 282.5 | 72 | 0.227 |
| 256 | 607.5 | 264 | 0.421 |
| 512 | 1152.5 | 520 | 0.444 |
| 1016 | 1982.5 | 1024 | **0.512** |

Fitting the large sizes, where clocking dominates:

```
64 -> 1016    1.786 us per byte
256 -> 1016   1.809 us per byte
512 -> 1016   1.647 us per byte
```

So **about 1.79 us per byte, or 4.5 Mbit/s effective**, with a fixed cost near
40 us per transfer - 80 us per write, since there are two.

There is a discontinuity between 32 and 64 bytes that this does not explain:
105 us jumps to 282 us for twice the bytes. Something changes in the driver's
handling across that boundary. It is recorded rather than explained.

**Updated 2026-11-25 — there is now a candidate, and it is still a candidate.**
The controller driver refuses direct memory access for a transfer shorter than
the controller's 64-byte queue, so 64 bytes is where the sweep crossed from
polled transfers into that path and paid its setup cost for too few bytes to
amortize. The boundary matches exactly. Confirming it needs a sweep this
image's driver cannot produce; see the entry at the top of this file for the
one-line test that settles it once the two-transfer driver is back.

### What the effective rate does to the two targets

These replace the earlier arithmetic, which was derived from a clock rather
than measured:

| Load | Blocks of 1016 bytes | Share of the link |
|---|---|---|
| 4 channels at 4 kSPS, 4 bytes each = 64 kB/s | 63 per second | **12.5%** |
| the converter's top rate = 512 kB/s | 504 per second | **about 100%** |

The second row is the finding. A full-payload write carries 1016 useful bytes
in 1982.5 us, which is **0.512 MB/s** - and the converter's top rate is
512 kB/s. The link delivers almost exactly that and nothing more.

**So the reduction boundary stops being a free choice at the top rate.** This
file previously said raw sample blocks could cross "at the top rate for
roughly a third" of capacity, then corrected that to 55% when the clock was
found to be 10 MHz rather than 20. Measured, it is all of it. At the modest
rate the choice is still free at 12.5%; at the top rate the Cortex-M7 must
reduce, because there is no headroom to stream raw samples and nothing left
over for anything else on the bus.

### What could not be settled, and why

**Whether the serial clock is 10 MHz at 45% duty or 4.17 MHz continuous.**
1.79 us per byte is equally consistent with both: 8 bits at 10 MHz is 0.8 us
of clocking, so a 10 MHz clock would be idle 55% of the time between bytes,
and 50/12 = 4.17 MHz would be continuous. Timing cannot separate a clock from
its duty cycle.

The dividers would say, and they are unreadable:

```
CONFIG_STRICT_DEVMEM=y        # /dev/mem refuses device registers
busybox devmem: applet not found
```

`tools/ecspi_divider_board.py` is kept because it is correct and will work on
a kernel without that restriction. Its header documents the CONREG layout and
the divider arithmetic.

**The inference, stated as inference:** 10 MHz with gaps is much more likely.
The driver asks for the device tree's rate, 50/5 lands exactly on 10 MHz, and
nothing would lead a driver to pick n=12 for a 10 MHz request. Inter-byte gaps
are also the known behavior of this controller when each word is its own
burst. None of that is a measurement.

**A scope is not available.** The serial clock is a net between two ball-grid
packages with no test point, so there is nowhere to put a probe.

### So the instrument was built into the firmware instead

And it answers a question the Linux-side sweep could not have, which only
became clear once the scope was ruled out. **The 1.79 microseconds per byte was
measured around a `write()` call**, so it contains the driver, the bridge
daemon and the scheduler along with the bus. The coprocessor sees only the
bus: a peripheral-mode transfer begins when the controller starts clocking and
ends when the last bit lands. Measuring there subtracts the whole host
software stack by construction.

Which means the two outcomes say different things, and one of them would
retract a conclusion made above:

| measured on the coprocessor | what it means |
|---|---|
| about 0.8 us/byte | the wire is near-continuous at 10 MHz, most of the 1.79 was host software, and **the saturation finding above is pessimistic** - the link has roughly twice the headroom |
| about 1.8 us/byte | the cost is genuinely on the bus, and the saturation finding stands |

**What was built.** A `wire` verb, 0x12, on the Cortex-M7. The bus layer reads
the debug watchpoint unit's cycle counter around every transfer and
accumulates counts, bytes and cycles per size bucket. This core runs from the
internal oscillator at 64 MHz, so a cycle is 15.6 nanoseconds and a byte at
10 MHz is about 51 cycles - coarse enough to be cheap, fine enough to separate
0.8 from 1.8.

**Buckets rather than an average, for the reason the first sweep taught.** A
single size gives a mean and no way to split it into a fixed cost and a
per-byte cost. The verb therefore emits raw counts and lets the host fit the
line, which also lets a host discard a bucket with too few samples.

**Idle waits are counted separately, not averaged in.** This side blocks until
the controller arrives, and at idle that is most of a second. One such wait
would swamp thousands of real measurements, so anything over a millisecond is
tallied as `idle_skipped` and excluded.

**`tools/wirefit.py` does the fit, and it is already tested** - which matters,
because the firmware cannot run yet. Its selftest synthesizes replies for a
*chosen* fixed cost and per-byte cost and requires the tool to recover them,
so the analysis is trustworthy before the data exists. 11 checks, 5 of them
refusals the tool must make, and it was proved by planting two defects: a fit
forced through the origin was caught on the fixed cost alone, and a true
through-origin fit was caught on all three recovery cases.

So the question is deferred to first run with the instrument already in place,
rather than left open.

### Incidentally, the board's Python has no `mmap` either

The first version of the divider reader used it. The trimmed standard library
that was missing `statistics` is missing `mmap` too; it was rewritten to use
positioned reads, which need only `os`. Worth expecting for any future tool
meant to run on the board.

---

## 2026-11-24 — the first flash of our own Cortex-M7 image. It does not run yet.

Flashed, verified, and it does not work. Two real defects came out of it, one
of them in the method used to check, and the recovery path was exercised twice
more - once on an image that was genuinely dead rather than a reflash of a
working one.

**The headline: the image is written and verified and does not service the
link.** Nothing in this section claims otherwise.

### What went onto the board

```
size      31712 bytes
sp        0x24005300      D1 AXI SRAM, correct for this core
reset     0x08001D05      bank 1 at 0x08000000, correct
md5       matched byte for byte after the push
```

```
** Programming Started **
** Programming Finished **
** Verify Started **
** Verified OK **
** Resetting Target **
```

### Before and after, so the cost is on the record

| | before | after our image |
|---|---|---|
| Linux uptime | 37706 s | 37745 s - **never restarted** |
| firmware version | `0.0.2-next-0980463-20221013` | `Connection timed out` |
| converter channel 0 | 5837, then 5813 | `-110` |
| `can0 can1` | present | still listed, not answering |
| `/dev/x8h7_ui` | present | present |
| controller errors | 0 | 0 |

The bridged devices went exactly as predicted. Linux did not notice.

### Defect 1 — this image force-booted the other core into erased flash

Zephyr sets `CONFIG_STM32H7_BOOT_M4_AT_INIT` to `y` by default whenever
dual-core support is on, and nothing here had said otherwise. So this image
called the force-boot instruction during initialization and started the
Cortex-M4 unconditionally.

Bank 2 was empty. Read over serial wire debug:

```
0x08100000: ffffffff ffffffff ffffffff ffffffff
```

The first word of an Arm vector table is the initial stack pointer. The
Cortex-M4 started with a stack pointer of `0xFFFFFFFF` and faulted on its
first push. This core then double-faulted:

```
Error: stm32h7x.cpu0 -- clearing lockup after double fault
```

**The vendor's firmware does not do this, and this repository already knew
why.** The plan describes the vendor's launch check - test the first word of
bank 2 and start the other core only if the top byte is `0x10` - and calls it
"a trap that is now understood". This image took over that firmware's job and
dropped the single check it had.

Fixed with `CONFIG_STM32H7_BOOT_M4_AT_INIT=n` and a long comment saying why.
**That removed the double fault**, which is how the diagnosis was confirmed
rather than assumed.

### Defect 2 — the method used to check was reading a freshly reset chip

This one produced confident readings of the wrong thing, and they were acted
on: the diagnosis moved to "the bus thread never ran" on the strength of them.

The plan was sound: read the firmware's own counters out of memory over serial
wire debug, since there is no console. The counters all read zero, which was
taken as "the bus thread never ran".

**They read zero because attaching resets the core.** The debugger's `init`
resets the target - it says so in its own output, `external reset detected` -
so every reading was taken microseconds after a restart, from memory that had
just been cleared. Zero meant "just reset", not "never ran".

Caught by stepping instead of halting:

```
pc 0x08001cf8   __start, first instruction
pc 0x08001cfa   msr MSP
pc 0x08001cfe   bl soc_reset_hook
pc 0x080059ba   inside soc_reset_hook
pc 0x08001d02   returned
```

The core executes correctly. It had been "at the reset vector" in every
earlier reading because the reading itself put it there.

**This is the false-clean shape again, in a third costume.** A dead hook never
ran; a word list ran and reported on its own contents; this check ran,
succeeded, and reported on a chip state it had created. The general form: when
a measurement disturbs what it measures, the reading describes the disturbance.

### What is still wrong, and it is not diagnosed

After the first fix the core no longer double-faults. It also does not work:

- Run it, wait two seconds, and it **cannot be halted** - the halt request
  times out. No fault registers are set, no exception is active
  (`ICSR = 0`, `CFSR = 0`, `IPSR = 0`).
- Nothing services the link, which is what actually matters.

### A hazard worth knowing before anybody repeats this

> **Wrong, corrected 2026-11-24 — see "settled from source" at the end of
> this file.** `x8h7_ui_write` cannot block; it enqueues, sends, and returns
> `len`. What blocked was `x8h7_ui_read` waiting on a reply that never came,
> and it is interruptible. The paragraph below describes the symptom
> correctly and names the wrong call.

**A write to the byte pipe against a dead coprocessor blocks uninterruptibly.**
`timeout` cannot kill it and neither can a signal - the process sits in the
driver waiting for an exchange that will never happen, and it takes the
calling shell with it. Three diagnostic attempts returned nothing at all for
this reason.

It releases when the coprocessor answers again. After the vendor image was
restored the stuck process count was zero without anything being killed.

So: **do not touch `/dev/x8h7_ui` to test a coprocessor image until something
else has shown that image is alive.**

### Two things that were nearly "fixed" and were already right

**The power supply.** The Portenta H7 - same silicon, same module family -
uses `power-supply = "smps-ldo"` with a 1V8 output, while this board file says
`"ldo"`, copied from the Giga. That looked like the bug: configure the wrong
supply on an STM32H7 and the core voltage can collapse, which matches an
unhaltable core precisely.

Measured instead of assumed, from the firmware that works:

```
PWR_CR1  0xF000C000
PWR_CSR1 0x00006000
PWR_CR3  0x00000042      LDOEN set, SDEN CLEAR
PWR_D3CR 0x00006000
```

`PWR_CR3` reset value on this part is `0x46`; this reads `0x42`, so the
vendor's firmware has **cleared** the switched-mode enable and runs on the
low-dropout regulator alone. `"ldo"` was correct. A plausible fix, inferred
from a sibling board, would have changed a right answer into a wrong one.

**The serial clock configuration.** `.frequency = 0` in the peripheral-mode
configuration looked like a divide-by-zero waiting to happen, and the driver
does contain `config->frequency / 2U`. It is guarded by
`if (config->frequency >= 2U)`, and that function is for a different part
family anyway.

### The recovery path, exercised twice more and on a real failure

The earlier proof rewrote the vendor image over itself, which tests the
mechanism but not the situation. This time the coprocessor was genuinely dead
- no bridge, no converter, a wedged kernel driver - and one command brought it
back, twice:

```
openocd -f /usr/arduino/extra/openocd_script-imx_gpio.cfg \
  -c "program /usr/arduino/extra/STM32H747AII6_CM7.bin verify reset exit 0x8000000"
```

Restored state, read back each time: firmware version present, converter
channel live on fresh values (6160 then 6028), `can0 can1`, three real-time
clocks, no stuck processes. **Linux ran continuously through all of it** -
uptime 37706 s at the start, 38900 s at the end, with four full reflashes in
between and no restart.

**And a reboot would have done it too, which was not planned for and is worth
keeping.** `stm32h7-program.service` runs `program-h7.sh` at boot, which
compares a version string in the coprocessor against the one in the vendor
image on disk and reflashes when they differ. Our image carries no such
string, so any reboot restores the vendor firmware by itself. That is a free
safety net and the reason this was never a one-way door.

> **No longer true, measured 2026-11-25.** The image now on the board carries
> the hold from `kernel/hold_m7_firmware.py`, read from the running system:
> `/usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf` sets
> `ExecStart=` and replaces it with an echo. The service is enabled and
> active and the module-loading steps still run, so the only thing removed is
> the reflash. **Our coprocessor image therefore survives a reboot, and the
> automatic restore described above does not happen.** The two are the same
> switch seen from opposite sides: the hold is what makes our image persist
> and what takes the free rollback away. Recovery is now the explicit openocd
> command against the vendor binary, which is on the board as a symbolic link
> from `/usr/arduino/extra/` into `/usr/lib/firmware/arduino/stm32h7-fw/`.
> Observed from the unit configuration rather than across an actual restart;
> the cheap confirmation is to look for that echo line in the journal after
> the next boot.

### Where the next session starts

The remaining failure is undiagnosed, and the next step should isolate rather
than guess. The most exotic thing in the image is the inter-core channel:
`CONFIG_IPC_SERVICE_ICMSG_SHMEM_ACCESS_SYNC` is on, its workqueue runs at
cooperative priority `-1`, and the peer it synchronizes with does not exist
because the other core is now deliberately not started. A cooperative thread
that never yields would starve every other thread, including the one serving
the bus.

So: **build with the inter-core channel disabled and flash once.** If the link
answers, the channel's startup is the cause and the fix belongs there. If it
does not, the bus driver itself is next, and it has never been exercised.

Do that before anything else, and check it over the link rather than with the
debugger - the debugger resets what it looks at.

---

## 2026-11-24 — three defects fixed, and then a wall the driver puts up

Continued from the first flash. Three real defects in this project's own code
and configuration, each found by measurement and each fixed. The link still
does not carry a frame, and the reason is now understood and is not a defect
here - it is a limitation of the serial peripheral interface driver this
firmware is built on.

### Defect 3 — the serial peripheral interface never initialized

The symptom was that nothing happened: no transfer, no error, no sign of the
bus. The cause was found by reading the device's own stored initialization
result out of memory, which is worth knowing how to do:

```
build/.../devicetree_generated.h   spi@40003c00 -> ORD 97
nm zephyr.elf                      __devstate_dts_ord_97 -> 0x2400017e
mdb 0x2400017e 2                   86 00
```

`init_res = 0x86 = 134`, `initialized = 0`. **134 is `ENOTSUP` in this
toolchain's numbering, not Linux's** - Linux stops at 133, and picolibc puts
`ENOTSUP` at 134. Chasing it as a Linux errno leads nowhere.

The cause is a consequence of a deliberate choice made much earlier. This
board's Cortex-M7 runs from the internal oscillator with **no phase-locked
loop**, recorded at the time as the lowest-risk option because the crystal is
unverified. But the silicon's own device tree gives the interface two clock
entries, and the second - the kernel clock - defaults to the first loop:

```
clocks = <&rcc STM32_CLOCK(APB1, 15)>,
         <&rcc STM32_SRC_PLL1_Q SPI123_SEL(0)>;
```

With two entries the driver asks the clock controller to select that source at
initialization. The controller checks it against the loops actually running,
finds none, and refuses. The device never becomes ready, so
`x8h7_bus_start()` returned early and **never created the bus thread** -
confirmed by reading the thread control block and finding it still zeroed
while the acquisition thread beside it was populated.

Fixed by pointing the kernel clock at `per_ck`, which can be fed from the
internal oscillator and needs no loop:

```
&perck  { clocks = <&rcc STM32_SRC_HSI_KER CKPER_SEL(0)>; status = "okay"; };
&spi3   { clocks = <&rcc STM32_CLOCK(APB1, 15)>,
                   <&rcc STM32_SRC_CKPER SPI123_SEL(4)>; };
```

**Enabling the loop would also have worked and is what every other board for
this part does.** It was not taken because the crystal is still unverified and
that would add a second unknown to a link that had never worked once.

### Defect 4 — a frequency of zero cannot be satisfied

With the clock fixed the thread appeared and every transfer failed instantly.

The configuration said `.frequency = 0`, with a comment explaining that the
application processor owns the clock. That is true, and it still breaks: the
driver searches the prescaler table for the first divider at or below the
requested frequency, nothing is at or below zero, the search runs off the end,
and it returns `-EINVAL`:

```c
for (br = 0; br < ARRAY_SIZE(scaler); ++br) {
        uint32_t clk = clock >> (br + shift);
        if (clk <= config->frequency) { break; }
}
if (br >= ARRAY_SIZE(scaler)) { return -EINVAL; }
```

The prescaler is then ignored, because a peripheral takes its clock from the
controller. It still has to be computable. Set to the rate the bus actually
runs at, so the number does not mislead a later reader.

### Defect 5 — the error path was a busy loop, and it hid the failure

This one is the most embarrassing and the most instructive.

The loop did `continue` on a failed transfer with no delay. With every
transfer failing instantly, that became a spin at the bus thread's own
priority, which **starved the acquisition thread completely**: 329 blocks in
three seconds before, and **zero** after. The link was broken either way; the
busy loop took the rest of the firmware down with it and made one defect look
like total failure.

Now it counts the refusal and sleeps a millisecond. After the fix the
acquisition thread was back to 249 blocks in three seconds and the refusal
count was **1** rather than unbounded - which is how both fixes were confirmed
in the same reading.

### The wall: a software-armed peripheral cannot stay in step

With all three fixed, the thread blocks in the driver exactly as intended, the
controller clocks transfers, and **no transfer ever completes**. The
peripheral's own registers say why:

```
CR1  0x00000001   enabled
CR2  0x00000004   TSIZE = 4, the four header bytes this side armed
CFG2 0x00000000   slave, mode 0, full duplex, most significant bit first
SR   0x00010002   CTSIZE = 1, TXP set, OVR clear, UDR clear, EOT clear
```

`CTSIZE` counts down the bytes remaining. **Four were armed and one remains**,
so three arrived and this side is waiting for a fourth that will never come.
No overrun and no underrun: nothing was dropped on the floor, the count is
simply out of step.

**Why it cannot catch up.** The controller sends an exchange as two
back-to-back transfers, four header bytes then the payload, microseconds
apart. An interrupt-driven peripheral is armed by software: the thread returns
from one transfer, parses it, computes the next length and calls the driver
again. The controller does not wait. Once a byte is missed at the start, every
later transfer supplies bytes that belong to the one after it, and the offset
is permanent.

**And the obvious fix is refused.** Direct memory access keeps the peripheral
armed by hardware, which is why the vendor's firmware uses it both ways. It
was wired here - request lines 61 and 62, read from the vendor's own hardware
header - and `spi_stm32.c` rejects the combination on every transfer:

```c
LOG_ERR("SPI DMA is only supported for full-duplex controller mode");
return -ENOTSUP;
```

So enabling it turned a link that did not work into one that could not. It was
taken back out, and the overlay records why so nobody adds it again.

### What is left, and it is a real decision rather than a bug hunt

Three ways past this, and none of them is "try harder with the current API":

- **Drive the peripheral directly**, bypassing the serial peripheral interface
  API, with the direct memory access engine armed continuously. Most control,
  most work, and it is the shape the vendor's firmware already has.
- **Extend the upstream driver** to support direct memory access in peripheral
  mode. Helps everyone, and is a patch to somebody else's tree on their
  schedule.
- **Change the framing so one transfer is one exchange**, if the controller
  side can be made to send a single fixed-size transfer. That is a Linux-side
  change, so it belongs with the image build rather than here.

### Corrections to the earlier entry

**The master was not hammering the bus.** An earlier reading said transfers
jumped from 53,314 to 533,180 and concluded the controller was retrying
furiously. That was two values printed on one line - 53,318 transfers and 0
errors - run together by a `tail`. The controller did **four** transfers.
Nothing was hammering anything.

**And "the write blocks uninterruptibly" was too strong.** The process sits in
`S` state, interruptible, and a signal does reach it. What is true is that it
does not return while the coprocessor is silent, and that three attempts to
read its output through the debug bridge produced nothing - which was the
bridge session dying, not the board.

### The recovery path, now used five times

Including twice on genuinely dead images. **Linux ran continuously through all
of it**: uptime 37,706 s at the first flash and 41,467 s at the last restore,
with eight reflashes in between and no restart. Converter channel live on
fresh values each time (6306 then 5904 on the last check), both controller-area
network interfaces, three real-time clocks.

---

## 2026-11-24 — two protocol variants exist, and the request line is edge-triggered

Prompted by a question worth more than the answer: does this link work the way
the newer Arduino boards do, where the bus is a data stream and an interrupt
asks for a transaction - and which side actually moves the data? Reading the
master's code to answer it turned up a second protocol variant and a real
defect in this project's firmware.

### There are two different x8h7 protocols, and this board runs the older one

The driver on `portentax8-x8h7` main does **one** transfer per exchange, of a
constant size:

```c
t.len    = len;                       /* caller passes FIXED_PACKET_LEN */
spi_message_init(&m);
spi_message_add_tail(&t, &m);
ret = spi_sync(spi, &m);
```

One `spi_message`, one `spi_transfer`, no `cs_change`, no header-then-payload
split. The received header is read out of the buffer *after* the transfer, so
it cannot affect a length already clocked.

The protocol document describes the opposite, and says so deliberately:

> this superframe is sent in two dinstinct SPI transfers: the header and the
> effective payload

> The only other available solution would have been to use a fixed packet
> length: this was discarded by us.

**So the document rejects the design the current driver uses.** They are two
generations of the same protocol, and a reader who takes the document as a
description of whatever driver they have in front of them will be wrong about
the most basic question.

**This board runs the two-transfer variant**, which is settled twice over:

- `spi-fixed-length` is absent from the live device tree, so nothing selects a
  constant length.
- The sweep in this file already measured it. Every write produced **two**
  transfers - one in the 4-7 byte bucket, one in the bucket matching the
  payload - and the second bucket moved with payload size. A fixed-length
  protocol would have put every transfer in one bucket.

So the two-transfer model this firmware implements is the right one for this
image. Which also means it will be the wrong one on a newer image, and the
only honest way to tell is to look at the transfer-size histogram.

### The document also confirms the re-arming window is real

> which should have configured their dmas BEFORE the 2nd CS falling edge

That is the vendor stating the constraint outright: the coprocessor must have
direct memory access armed for the payload before chip-select falls the second
time. Chip-select is therefore released between the two transfers, and the
window to re-arm is one inter-transfer gap.

It also settles the question the previous entry left open. `CTSIZE = 1` out of
`TSIZE = 4` is a coprocessor that armed late and caught three of four bytes.
The vendor requires direct memory access precisely so that cannot happen, and
Zephyr's serial peripheral interface driver refuses direct memory access in
peripheral mode. **That is not a bug to find; it is the shape of the problem.**

### Defect 6 — the request line was held when it must be pulsed, and inverted

Two bugs on one line, and the first hid the second.

This firmware held the line asserted while bytes were queued, on the strength
of the host device tree:

```
interrupts = <9 8>        flag 8 = IRQ_TYPE_LEVEL_LOW
```

**The kernel does not use that.** The driver requests the interrupt with
`IRQF_TRIGGER_FALLING`, which overrides the device tree, and the running
system says so:

```
$ grep x8h7 /proc/interrupts
78:      11454          0          0          0  gpio-mxc   9  Edge      x8h7
```

`Edge`. Holding the line low produces exactly **one** interrupt - the first
assertion - and every request after it is silent, because there is no new
falling edge.

And the polarity was backwards too. The pin is declared `GPIO_ACTIVE_LOW`, so
Zephyr's logical 1 asserts and drives the pin low; the code asserted by
writing 0, which released it. Together the two bugs meant the line went high
at boot and never moved again. Nothing looked obviously broken because the
host also starts an exchange whenever something is queued - which is how this
survived three flashes without being noticed.

Fixed by pulsing: release, settle a microsecond, drive low. The earlier
comment in that file had the reasoning exactly inverted - it warned that
pulsing "lets a request land while the host is not looking", which is the
hazard for a level line and the opposite of what an edge line needs.

**11454 interrupts under the vendor's firmware** is the measure of how much
work that line does.

### The general lesson, and it is this project's recurring one

**A device tree is a request; `/proc/interrupts` is what happened.** The
earlier entry in this file called the level-low reading "confirmed on this
board" because it came from the board's own device tree rather than from a
datasheet. That was the right instinct applied to the wrong artifact: the tree
is still a description of intent, and a driver is free to override it. The
authority for a configured trigger is the configured interrupt.

Same shape as the clock, two entries above: the tree said 20 MHz, the hardware
could not produce it, and only reading the running system settled it.

### What this does not fix

The link still does not carry a frame, for the reason in the previous entry.
The request line matters for latency and for the idle case; the current
failure is in the exchange itself.

---

## 2026-11-24 — settled from source, after too many flashes

Stopped flashing and read the code instead, after a fair observation that a
flash cycle is not a debugging tool. Roughly eight firmware flashes and five
restores went into the preceding entries, and **at least two were guesses
refutable for free**:

- The direct-memory-access attempt. Added on a theory, flashed, and only then
  was `spi_stm32.c` read - which says plainly that it supports direct memory
  access for controller mode only. The answer was in the source before the
  erase cycle was spent.
- The single fixed-size transfer. Flashed without first establishing whether
  an armed slave transfer can span two chip-select assertions, which is a
  question about the part, not about this board.

What follows cost nothing and settles more than the flashes did.

### Correction: the write never blocked. The READ did.

This matters because a whole diagnosis was built on it. The previous entries
say a write to the byte pipe "blocks uninterruptibly" against a dead
coprocessor. The driver this board runs says otherwise - `x8h7_ui_write` is
three lines and cannot block:

```c
x8h7_pkt_enq(X8H7_UI_PERIPH, X8H7_UI_OC_DATA, len, data);
x8h7_pkt_send();

return len;
```

It enqueues, sends synchronously inside a mutex, and always returns `len`.

**The blocking was in `x8h7_ui_read`**, which waits for a reply that never
arrived:

```c
wait_event_interruptible(wq, priv->rx_len != 0);
```

And the relay's `O_NONBLOCK` bought nothing, because that wait does not
consult the flag. So every "the write is blocked" reading in this file was a
read waiting on a response, and the exchange itself may well have been
happening. The right test writes and then checks the coprocessor's counters,
rather than treating a hung reader as evidence about the writer.

### What the master actually does, from the driver this board runs

The earlier entry read `portentax8-x8h7` main, which is the one-transfer
fixed-length variant this board does **not** run. The right source is the
commit the protocol document itself links to, and it confirms the
two-transfer variant:

- **Two separate `spi_sync` calls**, two messages, one transfer each: a
  header-sized one, then `spidev->x8h7_txb + sizeof(x8h7_pkthdr_t)`. Chip
  select is therefore released between them, since the Linux serial
  peripheral interface core deasserts at the end of each message and
  `cs_change` is never set.
- **`len = max(hdr->size, spidev->x8h7_txl)`** - the payload phase is the
  larger of the two sides' declared lengths, as documented.
- **A failed checksum skips the payload phase entirely:**

```c
if ((hdr->size != 0) && ((hdr->size ^ 0x5555) != hdr->checksum)) {
  DBG_ERROR("Out of sync %x %x\n", hdr->size, hdr->checksum);
  mutex_unlock(&spidev->buf_lock);
  return -1;
}
```

- A zero length also skips it, issuing another header-sized transfer instead.
- `IRQF_TRIGGER_FALLING | IRQF_ONESHOT`, confirming the edge finding.
- `X8H7_PKT_SIZE` is 1024.

### Why the single fixed-size transfer cannot work, whatever the part does

The idea was sound on its face: the payload phase is `max(ours, theirs)`, so a
coprocessor that always declares the maximum forces a constant total, and one
armed transfer could cover both phases with no re-arming window to lose.

**It has a failure mode it can never recover from, and the driver quote above
is why.** A single long armed transfer has no notion of phase. It shifts bytes
out of one buffer continuously. So if the coprocessor's position within that
buffer ever diverges from the controller's phase boundaries - one missed
startup exchange is enough - then on the next header phase it transmits bytes
4 to 7 of its buffer instead of bytes 0 to 3. The controller reads those as a
header, the checksum fails, **it skips the payload phase**, and the
coprocessor is left waiting for bytes that will never be sent. There is no
subsequent event that realigns it. One slip is permanent.

Per-phase arming does not have this property: every phase starts at a known
buffer offset, so a bad exchange costs one exchange.

**So the re-arming window is not avoidable.** The vendor says as much -
"should have configured their dmas BEFORE the 2nd CS falling edge" - and the
`CTSIZE = 1` of `TSIZE = 4` measured earlier is what missing that window looks
like.

### Which means the stock driver cannot express this protocol

To re-arm reliably inside an inter-phase gap, the coprocessor has to know when
a phase ended - that is, see the chip-select edge. Checked, and the answer is
flat:

- `include/zephyr/drivers/spi.h` has no chip-select or slave-select callback
  of any kind for peripheral mode.
- `spi_stm32.c` touches the suspend flag only on the controller path
  (`LL_SPI_IsActiveMasterTransfer`), and never exposes a slave-select edge.

So a peripheral-mode transfer in this API is framed by its own byte count and
nothing else. There is no hook at which to re-arm, and no bounded wait - the
peripheral path passes `K_FOREVER` by design, because a peripheral cannot know
when a controller will arrive.

### What that leaves, stated as a design rather than a bug

A dedicated slave path in this repository, driven by the slave-select edge
rather than by transfer completion:

- Watch the slave-select pin as an interrupt, so each phase boundary is an
  event rather than something inferred.
- Re-arm from that handler in register writes, not through a driver call that
  takes a mutex and reconfigures the peripheral.
- Keep declaring the maximum payload, which survives from the refuted design
  and is worth keeping: it makes the payload length constant, so re-arming
  never waits on a header parse.
- Treat any phase that does not match expectation as a resynchronization
  point, and start the next exchange from a known offset.

That is a real piece of work and it is the honest remaining scope. It is not a
defect hunt.

### Check at next flash

Nothing below needs its own flash. Batched, for whenever the next image goes
on:

- The edge-triggered, correctly-polarised request line, already committed and
  never yet exercised against hardware.
- Per-phase arming with the maximum always declared.
- Whether an armed transfer survives a chip-select release at all - still
  unmeasured, and now only a curiosity rather than a design input.
- The wire-timing verb, which has never had a completed exchange to measure.

---

## 2026-11-24 — the slave-select edge transport runs, and the arming window is met

First flash of the edge-driven transport, batched with the edge-triggered
request line and the phase state machine. **The design works.** The link still
does not carry data, and the remaining fault is in one specific place rather
than anywhere.

### The arming window is met. That was the whole question.

Nine seconds of the link being driven hard, read from the coprocessor's own
counters while it ran:

```
exchanges      35
resyncs        35
short_header    0      <- the one that matters
short_payload  35
overruns        1
arm_failures    0
acq blocks    649      (~8 s at 12 ms, so nothing starved)
```

**`short_header` is zero across thirty-five exchanges.** Every header phase
delivered all four of its bytes. The previous transport could not manage one:
it armed through the serial peripheral interface API and the hardware reported
`TSIZE 4, CTSIZE 1` - three bytes caught, armed too late, waiting forever.
Arming from the slave-select interrupt in register writes closes that window.

**`arm_failures` is zero**, so every direct memory access reload and start
succeeded on the interrupt path.

And the peripheral is configured as intended, read back from its registers:

```
CR1  0x00000201   enabled, transfer started
CR2  0x00000004   armed for a 4-byte header phase
CFG1 0x0007C007   8-bit, both DMA requests enabled
CFG2 0x00000000   slave, mode 0, full duplex, most significant bit first
```

### The request line works too

The host's interrupt count moved 11460 -> 11461 when the coprocessor asked for
an exchange. Edge-triggered and correctly polarised, after being held and
inverted in the previous version.

### What is still wrong, and it is narrow

All thirty-five exchanges had a **short payload phase**. The controller's own
code says what that means: a header whose checksum it rejects makes it skip
the payload phase and send another header instead, which is exactly what a
short payload phase looks like from this side.

So the controller is not accepting the header this side sends.

**The header is built correctly.** Read out of the transmit buffer in memory:

```
0x24000800: 56a903fc        bytes fc 03 a9 56
```

1020 little-endian, then 1020 XOR 0x5555 - precisely what the protocol wants.
So the bytes are right and the problem is getting them onto the wire.

### The hypothesis, labeled as one

`arm_phase()` starts the transmit engine and then enables the peripheral. A
peripheral's engine cannot write the transmit register until the peripheral is
enabled, because the request comes from the peripheral - so the first byte is
not in the shift register at the moment the peripheral is enabled. If the
controller's chip-select falls immediately after, the first clocked byte is
whatever was already there and this side's bytes arrive shifted by one.

A one-byte shift would have the controller read `03 a9 56` plus a stray byte -
size 0xA903, checksum almost certainly wrong - and reject it. That matches all
thirty-five observations, and it matches `short_header` being zero: this side
receives its four bytes correctly, while the controller receives garbage.

**It is not proven.** The underrun flag was clear, which argues against the
transmit path being starved, and that disagreement is not resolved. The next
step is to fill the transmit register before the peripheral is enabled rather
than after, and the reason to believe it is an argument rather than a
measurement.

### Check at next flash

- Prime the transmit path before enabling the peripheral in `arm_phase()`.
- Nothing else. One change, one flash, and the counters above already
  distinguish the outcomes: `short_payload` should collapse toward zero and
  `superframes` in the bus stats should start moving.

### Two process notes worth more than the code

**A self-matching guard, for the third time in this project.** A cleanup line
`pkill -f "x8relay|linkprobe|openocd"` matched the command line of the shell
running it and killed the session before it could launch anything - so a
probe appeared to run and silently produced nothing, twice. The same shape as
the credential check that contained the literal it searched for and the
writing gate that flagged itself. Bracket the pattern, or do not grep for a
string your own process is carrying.

**The debugger's `echo` takes one argument.** Several arguments abort the whole
command chain, so every dump after it is silently missing. That cost one
confusing empty result, and it is the second time a special character in that
command has done it.

---

## 2026-11-24 — the priming fix: hypothesis not confirmed, two real things found

Flashed the transmit priming - peripheral enabled first, first byte written by
hand into the transmit register, engine carrying the rest, transfer released
last. **It did not fix what it was aimed at**, and it found something else.

### The hypothesis was wrong, or at least insufficient

```
                 before priming    after priming
exchanges                   35              150
short_header                 0                0
short_payload               35              149
overruns                     1                1
arm_failures                 0                0
```

A short payload phase is what the controller produces when it rejects the
header it read from this side, so **it is still rejecting**. 149 of 150. The
one-byte-shift explanation predicted this would collapse, and it did not.

It is recorded as refuted rather than quietly dropped. The clear underrun flag
argued against that explanation at the time and was noted as unresolved; that
doubt was the right instinct.

### What did change, and it is not nothing

**Exchanges went from 35 to 150 in the same nine-second window under identical
traffic** - four times the throughput, with arming still perfect and no engine
failures. Something about the ordering genuinely improved, even though the
controller still will not take the header.

### The receive path is proven good

Read out of the receive buffer in memory after the run:

```
0x24000000: 51f104a4        bytes a4 04 f1 51
```

Size 0x04A4 = 1188, checksum 0x51F1. By hand, 0x04A4 XOR 0x5555 = 0x51F1 -
**a valid header, correctly received and correctly parsed.** So MOSI, the
engine, the buffers and the parser are all working. The remaining fault is
confined to what this side puts on MISO.

### A real bug, found because the board declared something I had ruled out

`bus_stats.oversize` counted **21** rejections. This side caps a superframe at
1024 bytes, and the controller legitimately asked for 1188.

**The cap conflated two different limits.** `X8H7_PKT_SIZE` is 1024 and the
Linux driver uses it as `if (p.size > X8H7_PKT_SIZE)` - on `p.size`, which is
a **subframe's** size. It is the largest single subframe, not the largest
superframe. The superframe limit is the document's 2048, which this file had
recorded and then overruled on the strength of a check it had misread.

The board settled it: with three hundred reads queued, the controller's
outgoing total reached 1188 and then 1192 - both valid, both checksummed, both
refused here as oversize.

**And raising the cap is not a one-line change**, which is why it is recorded
rather than done in a hurry. Declaring the maximum payload every exchange is
what makes the payload phase a constant size and keeps the header parse out of
the arming window. At 2044 bytes that constant becomes about 3.7 milliseconds
of wire time per exchange at the measured per-byte cost - which would dominate
everything. The constant-length trick and a 2048-byte cap pull in opposite
directions, and picking between them is a design decision.

### Where this leaves the diagnosis

Everything on this side is now accounted for:

- the bytes in the transmit buffer are correct - `0x56a903fc`, read from memory
- the arming is on time - `short_header` zero across 185 exchanges over two runs
- the engine never refuses - `arm_failures` zero
- the receive path parses real headers from the controller

And the controller still rejects what it reads. **The only remaining unknown
is what the controller actually samples**, which nothing on this side can
observe.

So the next step is not another guess at the transmit path. It is the
controller's own packet dump: `pkt_dump` and `x8h7_dbg_set` exist in the
loaded driver - they are in `/proc/kallsyms` - but there is no runtime control
surface for them. Only a `bufsiz` module parameter, nothing in sysfs or
debugfs, no dynamic-debug entries, and the "Out of sync" error is compiled
out. All fifteen of the module's symbols are functions, so the private struct
holding its receive buffer is not addressable by name either, which rules out
reading it through `/proc/kcore`.

**Rebuilding that module with debug enabled is the instrument**, and it folds
into the image build already chosen for other reasons. That is now an earned
conclusion rather than a preference: three separate attempts at inferring the
controller's view from this side have each been consistent with more than one
explanation.

---

## 2026-12-01 — the status page after the reflash, and an IPv6 claim that was wrong

Addresses here are placeholders on the same terms as the entries above:
documentation space stands in for the real subnet, version 4 in `192.0.2.0/24`
and version 6 in `2001:db8::/32`.

### The page was not broken, it was absent

Reported from the bench: `http://portenta-x8.local:8080/` served nothing. The
first guess was the vendor's container stack, and it was wrong in a way worth
recording, because the evidence looked like a stopped service:

```
docker images     (empty)
docker ps -a      (empty - not even a stopped container)
/var/sota/        No such file or directory
aktualizr-lite    Failed to get unit file state: No such file or directory
ID=lmp-base       NAME="Linux-microPlatform Base (no ostree)"
```

The container runtime is **active** on this image with an empty library, which
is what made it look like the right thread to pull. It is not: the page on
8080 is this project's own `tools/statusd.py`, and the factory app machinery
that would serve a vendor page is not built into `lmp-base` at all. Nothing
was lost from the image; what was lost was our four files, destroyed with the
eMMC and never reinstalled.

Reinstalled to `/usr/local/lib/x8status/` and `/etc/systemd/system/`, with the
service record in `/etc/avahi/services/`. The selftest passes on this image's
interpreter before the service was enabled, which is the check that the code
runs here rather than that it was copied here:

```
# cache: 14 case(s), 0 failure(s)
# report is 68 lines, 4161 bytes
# reference parser: schema 1.0005, speaks [1], 25 field(s), 3 block(s)
# RESULT pass
```

### The resolver fix was applied and did nothing, which is worth saying

`/etc/systemd/resolved.conf.d/10-mdns-to-avahi.conf` was written back on the
strength of the earlier entry about two responders disagreeing. Sockets bound
to port 5353, counted before and after:

```
before   00000000:14E9 uid 980        (one socket, the responder)
after    00000000:14E9 uid 980        (one socket, the responder)
```

One owner already, so the condition that fix cures was not present on this
image - its multicast responder is off by default. The file is kept and is now
tracked, because the condition can return; the point here is that applying it
changed nothing measurable and claiming it as the cure would have been wrong.

### The claim that was wrong: an IPv6 address nothing could reach

The earlier entry recorded the slow-by-name path as cured by stopping the
responder advertising IPv6, on the stated grounds that the address it offered
was unreachable from here. **That premise does not hold.** Each family tried
explicitly against port 8080, by name:

```
IPv6   2001:db8::1008    27 ms   HTTP/1.1 200 OK
IPv4   192.0.2.80        10 ms   HTTP/1.1 200 OK
```

Resolution offers the IPv6 address **first**. So the stall was never
unreachability - it was a listener that answered one family while the
responder advertised two. A client took the advertised address, found nothing
bound to that port, waited, and retried over the other family.

`tools/statusd.py` created its socket as `AF_INET` with a hardcoded family and
took `--bind 0.0.0.0` from its unit, so it could not have answered the
address being advertised for it. One `AF_INET6` socket with `IPV6_V6ONLY`
cleared carries both families, and IPv4 callers arrive in the `::ffff:0:0/96`
form. Fetching `/whoami` by name, five runs:

```
                       before    after
by name    min           -        69 ms
by name    mean       4170 ms     95 ms
by name    max           -       132 ms
by address mean          90 ms   153 ms
```

The name is now as quick as the address, which matters because the name is the
handle this board is meant to be reached by - both of its addresses come from
a lease, and a script pinned to one of them has already read as the board
being absent once in this project.

**Two ways to remove that mismatch, and they are not equivalent.** Stopping
the advertisement keeps one family; answering both opens a listener on every
address the board holds. The first was chosen before and the second is in
place now, so the consequence below is the one that follows from it.

### What answering both families exposes, measured rather than assumed

```
eth0   inet6 2001:db8::1008/128   scope global dynamic

iptables   -P INPUT ACCEPT
ip6tables  -P INPUT ACCEPT

sshd_config:  no ListenAddress, no AddressFamily   -> binds every address
accounts with a usable password:  one, the vendor default
```

So the board holds a globally scoped address, filters no inbound traffic
itself, and its shell daemon answers on that address authenticating an account
whose password has never been changed. **That is not a consequence of the page
and predates it** - the daemon ships configured that way and the entry above
about port 22 already noted it answers on an address that is not private. The
page adds a read-only listener to a surface the shell daemon opened far wider.

**What was not measured, and cannot be from here:** whether anything outside
this network reaches either port. That depends on the border router's inbound
policy, which this board cannot observe. Consumer equipment commonly drops
unsolicited inbound connections of this kind, and that is an assumption about
hardware not visible from the board rather than a reading - so it is recorded
as the open question it is. The cheap close is the account password; the
narrower ones are an address family in the daemon's configuration, or a host
filter.

### Three files are tracked now that were not

`10-mdns-to-avahi.conf` and `10-arp-dualhome.conf` existed only as prose in
this file. They had been applied by hand, the eMMC was rewritten, and the
cures had to be reconstructed from a measurement write-up rather than copied
from a file. `tools/x8state.py` knew their paths, modes and reasons and could
capture them from a board that had them - which is no use when the only
capture was taken after the board was already fresh:

```
restore would write:
  SKIP   arp       it was not on the board when captured
  SKIP   mdns      it was not on the board when captured
  WRITE  ifpin     /etc/avahi/avahi-daemon.conf   (the stock file, not the configured one)
  SKIP   ...       12 of 14 items absent
  REMOVE no-hold-shadow                            (would strip the coprocessor hold)
```

**A capture bundle is evidence about the board it was taken from.** Taken from
a board that has already been wiped, it records absence faithfully and
restores nothing - and restoring this one would also have removed the
coprocessor reflash hold. The tracked file is what survives a wipe; the bundle
is what survives a configuration change.

---

## 2026-12-01 — the link does not come back by itself after a reboot, and not every time either

### The question, and why it was worth asking rather than assuming

The entry above recorded the coprocessor needing its reset line pulsed after
the application processor reboots, and the bench reading of that was that the
pulse had only ever been a convenience for instrumenting. Both readings were
testable, so `tools/x8h7-resync` was installed and one reboot was taken.

`/usr/local/sbin` does not exist on this image, so the install failed cleanly
on the first attempt and nothing was written - worth noting because the
directory is in the unit's `ExecStart` and a reader will assume it is there.

### Exercised while healthy first, which is the half that could do harm

A reset takes every bridged peripheral down with it, so the script reads the
version attribute before touching anything:

```
x8h7-resync: link already up, firmware 0.0.5-next-53df799-20250314:072359; no reset needed
```

### Then a real boot, and the link was dead

```
Starting Reset the coprocessor if the inter-chip link is not answering...
x8h7-resync[435]: attempt 1: reset, link still silent
x8h7-resync[435]: attempt 2: reset, link up, firmware 0.0.5-next-53df799-20250314:072359
x8h7-resync.service: Deactivated successfully.

Result=success   ExecMainStatus=0
```

So it is a real gap and not scaffolding: with a correct driver loaded and the
system otherwise healthy, the version attribute did not answer until the reset
line was pulsed. **And one pulse was not enough.** That has now happened on
two separate boots - the script's limit of three exists because of the first
one, and this is the second - so a limit of two would have had no margin on
either boot there is evidence from.

### But it is intermittent, which corrects what was written yesterday

The earlier entry said the part comes up out of step *after the application
processor reboots*, which reads as every reboot. Two boots of the same system
say otherwise:

| boot | link on arrival | resets needed |
|---|---|---|
| 02:36 | answering - the version attribute read at 02:52 with nothing pulsed | 0 |
| 03:15 | silent | 2 |

The coprocessor sits on its own reset line, so a reboot of the application
processor leaves whatever state it was in untouched; whether that state is in
step appears to depend on what the link was doing when the reset landed, which
nothing here observes. **So a procedure that resets on every boot and a
procedure that never resets are both wrong**, and the conditional unit is the
only one of the three that matches what was measured.

Nothing on the board can detect the condition without using the link that is
broken, but *silence* is detectable even when *desync* is not - reading the
attribute and timing out is the test, which is why test-then-repair works here
despite the earlier note that it could not.

### The reflash hold is in the image, not in a drop-in

Worth recording because the absence looks like a missing hold:

```
/etc/systemd/system/stm32h7-program.service.d/   No such file or directory

systemctl show -p ExecStart stm32h7-program.service
  argv[]=/bin/echo stm32h7: automatic reflash held by local policy
```

The hold is baked into the unit the image ships, by `kernel/hold_m7_firmware.py`
at build time, so the drop-in that would shadow it is correctly absent and
`tools/x8state.py` is right to treat that path as one that must NOT exist. The
status page reports the hold by reading the effective `ExecStart` rather than
by looking for the drop-in, which is what makes it agree with the board.

---

## 2026-12-01 — the tool that exists to survive a reflash could not have, two ways

Found by using it rather than by reading it, which is the only reason either
of these surfaced. Both were in `tools/x8state.py`, and both reported success.

### One: the elevation prompt was inside every captured file

A fresh capture was taken and every file came out **exactly ten bytes longer
than its source**. `Password: ` is ten characters:

```
$ head -c 40 <bundle>/files/etc__systemd__resolved.conf.d__10-mdns-to-avahi.conf | od -c
0000000   P   a   s   s   w   o   r   d   :       #       G   i   v   e
0000020       m   u   l   t   i   c   a   s   t       n   a   m   e

$ board facts recorded in the bundle
  "hostname": "Password: portenta-x8"
  "kernel":   "Password: 6.1.24-lmp-xeno4"
```

The command channel ran `sudo -S sh -c '...' 2>&1`. Merging the error stream
is deliberate, because the caller wants the message when a file is missing -
and sudo writes its prompt to that same stream, so the prompt landed at the
front of the content.

**What it would have cost.** A unit file beginning `Password: [Unit]` does not
parse, and a shell script beginning `Password: #!/bin/sh` does not execute.
Restoring a bundle onto a fresh board would have written thirteen files in
that state, and the one item the bundle is the only possible source for -
the responder's own configuration file, which is a vendor file we edit rather
than a file we ship - is among them.

**And the integrity check could not have caught it.** `verify` compares each
file against a hash recorded at capture, and that hash was computed over the
corrupted bytes, so it reports the bundle intact and is right to. The check is
faithful to what was captured and says nothing about whether what was captured
is what was on the board. Every bundle taken before this date is therefore
unusable, the date is the only way to tell, and they are called out in the
tool's own header rather than left to be discovered during a recovery.

Fixed with `-p ''`, which silences the prompt without hiding the error text.
Capture now also **refuses outright** and writes no bundle if it ever sees
content starting that way again. After the fix, every size matches its source:
`statusd` 61551, `whoami` 11678, `resync` 3793, `mdns` 1805.

### Two: restore skipped the files the repository could have supplied

The bundle taken on 2026-11-30, before the carve, recorded twelve of fourteen
items as absent, because it was taken from a board that had just been written
from an image. `plan` on it:

```
  SKIP   statusd   it was not on the board when captured
  SKIP   resync    it was not on the board when captured
  ...    12 of 14 absent, 1 item writable
```

Ten of those twelve are files this repository holds. The record carried a
pointer to the repository copy **only when the file had been present**, and
the skip was decided on presence alone - so for the one situation the tool
exists for, a wiped board, it skipped everything it could have rebuilt.

Three things were wrong and all three were needed:

| | |
|---|---|
| capture dropped the repository pointer on the absent path | it is kept now, and the capture line says where the bytes will come from |
| `plan`, `restore` and the follow-up command list each decided skippability themselves, and disagreed | one `restorable()` predicate, five cases in the selftest |
| eight items had a repository copy recorded but were not marked as sourced from it | marked, because the repository is the source of truth for a unit or a script we wrote |

`plan` on a capture taken after the fix writes **13 of 14**. The one skip is
the wireless profile, which is correct: it holds a key, so it is deliberately
not in the repository and restore refuses without `X8_WIFI_PSK`.

A selftest case now asserts that every item declaring a repository copy points
at a file that is actually in the repository. A pointer to something nobody
committed turns restore into a refusal at the moment it is needed.

### What this says about the method, and it is the same lesson twice

Both defects produced a success report. The first made a corrupt bundle that
verified clean; the second made a plan that read as "there was nothing to
restore" rather than as "this tool declined to use what it had". Neither is
visible from reading the code, and both appeared on the first real use after a
reflash - which is the first time the tool had ever been asked to do the thing
it was written for. **A recovery path that has never been exercised is not a
recovery path**, which this project already wrote down about the coprocessor
reflash and had not applied to its own configuration bundle.

---

## 2026-12-01 — the check field's software half, and what actually caps the frame

### What had been confirmed about the check field, and what had not

The bench recollection was that hardware and software had been shown to
produce the same value, with the field then deferred because it only widened
the payload by two bytes while the work was about payload size. The second
half of that is exactly right and is why deferring it cost nothing. The first
half is not what the record says, and the distinction matters because the
field is about to be switched on.

What **was** confirmed, on 2026-11-29:

- both build configurations compile, proved by building each
- from the silicon vendor's own driver, that **the transfer size counts data
  frames only and is never adjusted for the check field**, so the engines stay
  programmed for the payload and never see those two bytes

That second item is the one that was blocking, because it decides whether the
field perturbs the transfer size and therefore the exchange-size coupling. It
does not, and that is a real result.

What was **not** done is any comparison of a hardware value against a software
one. The equivalence was argued from first principles - a bit-serial register,
most significant bit first, with polynomial 0x1021 and an all-ones start, is
CRC-16/CCITT-FALSE - and only the software half had ever been checked against
anything.

### The arrangement that makes the two agree without comparing them

Pinning each half to the variant's **published** check value is stronger than
comparing them to each other, because two implementations that agree with each
other and disagree with the standard pass every end-to-end test. So:

| | |
|---|---|
| the coprocessor's peripheral | 16-bit width, polynomial 0x1021, all-ones initial pattern on both directions, most-significant-bit-first, 8-bit data frames - which is the variant by the peripheral's own definition |
| the coprocessor's software | `shared/linkframe_selftest.c:76` asserts `linkf_crc16("123456789", 9) == 0x29B1`, and `tests/linkframe/vectors.txt` carries `CRC-CHECK 29b1` |
| the application processor | driver patch 0009 asserts the same value at probe and **refuses to attach** if it disagrees |

Three implementations, one published value, no pair of them ever compared
against each other.

**A fourth copy was written and deliberately not kept.** A host program that
held both software implementations side by side confirmed the arithmetic -
0x29B1 over the vector, the two agreeing on 1024 bytes of real data, one
flipped bit at offset 512 changing the result, and the byte-swapped value
printed so that failure mode is recognizable in a log. It served its purpose
before the patch was committed and was then discarded: a third copy of the
function in the tree is a thing that drifts, and the checks above already run
inside the code that matters.

### Driver patch 0009

The software half, because this processor's controller has no register for it
and the coprocessor's does. Written against `SRCREV c0b3550`, applies on top of
0001-0008, and **compiled** - `do_patch` and `do_compile` both succeeded in
the warm build tree, with the result confirmed from the binary rather than
from the log:

```
x8h7_drv.ko   32128 bytes   ELF 64-bit LSB relocatable, ARM aarch64
  present  crc_enable             present  CCITT-FALSE
  present  crc_checked            present  refusing to attach
  present  crc_errors             present  123456789
X8H7_BUF_SIZE (1024)   X8H7_CRC_BYTES (2)   X8H7_XFER_MAX (1026)
```

Three choices in it worth recording:

- **It is off by default and read-only at 0444.** The field selects a wire
  format rather than a diagnostic: with it on the transfer is two bytes longer.
  A write while the link carried traffic would change the length this end
  clocks without changing the length the coprocessor arms for, which is a
  one-sided 0008 reached through a sysfs write. So it is set at load time,
  `insmod x8h7_drv.ko crc_enable=1`, and **this patch alone changes nothing on
  the wire** - unlike 0008, it is safe to carry unapplied.
- **The payload cap does not move.** The two bytes sit outside the frame the
  header describes, so `X8H7_PKT_SIZE` is unchanged and the buffer simply has
  two bytes of extra room. That follows from the transfer-size confirmation
  above.
- **A bad field discards the exchange and counts it; it does not retry.** Retry
  belongs to whoever asked for the data, and the request-reply matching from
  patch 0002 is what lets a caller see its reply never arrived. A retry here
  would hide the error rate, which is the one thing the field is being switched
  on to measure.

### `crc_errors` is what the clock step needs, and the order follows from that

This link is clocked at 16.67 MHz where the vendor's own tree runs it at
**10**, so the rate is already 1.67 times what the silicon ships at here, and
the next rate the divider can produce is 25 - two and a half times the
vendor's. There is nothing between them: achievable rates are 50/n, so 50/2 is
25 and 50/3 is 16.67. A published report describes corruption above about
22.8 MHz on this family in slave mode with memory access, in the
slave-transmit direction, which is the one this processor reads.

So the clock step is **binary and lands above a reported threshold**, and a
throughput figure without an error count beside it cannot tell a faster link
from a corrupt one - both move the same number of bytes per second. Hence the
order: the field first, the clock second and settled, then frame sizes, so
every table is taken at the final rate rather than redone after it.

### What caps the frame, which is NOT the 16-bit fields

The protocol's `size` and the coprocessor's transfer size are both 16-bit, so
the arithmetic ceiling is a 65535-byte exchange. Taking the framing off it:

```
  transfer on the wire        65537    exchange + 2, the field being outside it
  exchange                    65535    both 16-bit fields
  payload region              65531    less the 4-byte superframe header
  one maximal subframe's data 65527    less the 4-byte subframe header
  application payload         65519    less 8 for the extended-length frame
```

**But the vendor's own parse path puts a buffer of that size on the kernel
stack**, and that is the real ceiling. `pkt_parse` declares `x8h7_pkt_t p;` as
a local, and that type contains `data[X8H7_PKT_SIZE]`, so the stack frame grows
with the exchange. Read from the running kernel:

```
CONFIG_FRAME_WARN=2048      CONFIG_VMAP_STACK=y      CONFIG_ARM64_4K_PAGES=y
```

4 KB pages put the kernel stack at 16 KB, and virtually-mapped stacks mean an
overflow hits a guard page and **panics** rather than quietly corrupting
whatever is next to it.

| exchange | stack frame | what happens |
|---|---|---|
| 1024 | ~1 KB | builds clean, no warning - confirmed, the compile log has none |
| 2048 | ~2 KB | first size over `CONFIG_FRAME_WARN`, so the build warns |
| 4096 | ~4 KB | a quarter of the stack, on a path that is not the only frame on it |
| 16384 | ~16 KB | the whole stack: a guard-page panic |
| 65535 | ~64 KB | four times the stack |

**So 64 KB needs that buffer moved off the stack before anything else** - a
per-device buffer allocated once beside the existing two, which is small and
well understood and is the natural patch 0010. Two further costs arrive with
it: the driver's two buffers become order-5 allocations that can fail under
fragmentation, and the coprocessor holds four of them, double-buffered in a
non-cached region, which is about 262 KB of its memory.

### And the gain is gone long before the ceiling

Modeled on the measured 216 us per transfer plus wire time, with the payload
region as the usable figure:

```
exchange     at 16.67 MHz    at 25 MHz   % of the 25 MHz wire   one exchange
     256      741 kB/s        844 kB/s          27%               0.3 ms
    1024     1440 kB/s       1874 kB/s          60%               0.5 ms
    2048     1703 kB/s       2344 kB/s          75%               0.9 ms
    4096     1875 kB/s       2679 kB/s          86%               1.5 ms
   16384     2027 kB/s       3000 kB/s          96%               5.5 ms
   65535     2069 kB/s       3093 kB/s          99%              21.2 ms
  ceiling    2083 kB/s       3125 kB/s
```

Above about 16 KB there is roughly 3% left to collect, and the cost of
collecting it is latency that grows linearly - 21 ms for one exchange at the
ceiling, which every bridged peripheral read would also pay. That is the
argument for size negotiation rather than for one large frame: streaming takes
the big exchange, peripheral reads keep a small one.

**The table is a model, not a measurement.** It assumes the 216 us does not
grow with the frame, which holds for descriptor setup and does not for the
cache maintenance inside the mapping. It is here to choose which sizes are
worth measuring, and 16384 is the largest that is - with the stack buffer
moved first.

---

## 2026-12-01 — moving one buffer off the stack was not enough, and the real coupling is the packet type

### The prediction, and it was wrong

Stated before testing: moving the parsed packet off the kernel stack removes
the exchange size's dependence on the stack, so patch 0010 makes any exchange
size legal. **It does not.** Measured by building at 16384 in both directions,
which is the only reason this surfaced before a frame-size step was taken on
the strength of it.

```
A  exchange 16384, packet held on the device (0010 applied)
     x8h7_drv.c:376   frame 8208 bytes   larger than 2048
     x8h7_h7.c:373    frame 16416 bytes  larger than 2048
     x8h7_uart.c:625  frame 16416 bytes  larger than 2048

B  exchange 16384, the same packet put back on the stack
     additionally     frame 16400 bytes in pkt_parse itself
```

**What 0010 does is real and confirmed**: the roughly 16400-byte frame in
`pkt_parse` is present in B and gone in A, so the patch removes exactly what
it targets. What was wrong is the claim that this was the only such frame.

### The root cause is the type, not the one local

`x8h7_pkt_t` carries `data[X8H7_PKT_SIZE]`, and `X8H7_PKT_SIZE` is derived from
the exchange size. That type is then used across the whole driver family, as
stack locals AND as members of per-device structures:

| | |
|---|---|
| `x8h7_h7.c:298` | `x8h7_pkt_t pkt;` a stack local in an ioctl path |
| `x8h7_uart.c:604` | `uint8_t txb[X8H7_PKT_SIZE];` a stack local in the transmit path |
| `x8h7_h7.c:56`, `x8h7_uart.c:129`, `x8h7_gpio.c:59`, `x8h7_rtc.c:38` | `x8h7_pkt_t rx_pkt;` as a structure member - resident memory per device rather than stack, and 16 KB each at this size |
| `x8h7_drv.c` `pkt_dump` | a hex-string buffer that scales with the exchange; present only in a debug build, and this project's build enables debug for the packet dump |

So the exchange size is wired into stack frames and resident memory in six
modules. **A bridged peripheral's subframe does not need to be exchange-sized**
- an analog reading, a pin state, a controller-area-network frame are all
small. The vendor tied them together because at 256 bytes it was free.

### And a second cap nobody had named

```
x8h7_ui.c:27   #define X8H7_UI_DATA_MAX    (1 * 1024)
x8h7_h7.c:31   #define X8H7_H7_DATA_MAX    (4096)
```

The byte pipe has its **own** limit, independent of the exchange size, and our
streaming traffic goes through the byte pipe. So raising the exchange to 16384
would carry our own payloads no further than 1 KB until that constant moves
as well. A frame-size increase taken without it would have measured a larger
exchange carrying the same payload and reported the per-transfer cost as
unimproved.

### What shrinks the problem, and it is already decided

Our coprocessor firmware serves only `0x09` and `0x0A`. The modules holding
most of the sites above - serial, pin, clock, controller-area-network, analog,
pulse - have nothing to talk to under it and need not be loaded at all, which
is step 8 of the staging and is already authorized. That leaves three that
matter: `x8h7_drv` (fixed by 0010, except the dump buffer), `x8h7_h7` for the
version attribute, and `x8h7_ui` for the byte pipe.

So the practical remainder is `x8h7_h7.c:298`'s stack local, the dump buffer,
and the byte pipe's own cap.

### The patch this points to, as 0011

**Decouple the per-peripheral packet from the exchange.** Size `x8h7_pkt_t` by
a subframe limit of its own rather than by `X8H7_PKT_SIZE`, and raise the byte
pipe's constant separately to whatever streaming wants. Then the exchange size
becomes a bandwidth lever with no stack or structure consequence anywhere, and
the one place that needs a large buffer is the one place that reads it.

That is a better shape than moving six objects off six stacks, and it is the
thing to write before any frame-size table is taken.

### The method note, which is the reusable part

The prediction was stated, the falsifier was named - a frame-size warning at
16384 with the patch applied - and the test was run in both directions before
anything was built on the claim. The B case is what makes A meaningful: without
it, "no warning" would have been consistent with the warning being disabled.
Here A still warned, which is the opposite of the intended result and was worth
an hour rather than a frame-size step taken on a false ceiling.

---

## 2026-12-01 — where the coprocessor firmware can still be built, and both check-field binaries

### The Windows software development kit is gone, and two places still point at it

`west build` on the Windows side fails before compiling anything:

```
-- Board: arduino_portenta_x8, qualifiers: stm32h747xx/m7
CMake Error at .../FindZephyr-sdk.cmake:86 (find_package):
  Could not find a package configuration file provided by "Zephyr-sdk"
```

The board definition resolves, so that part of the tree is fine. What is
missing is the kit, and **two stale references claim it is present**:

```
CMake user package registry   HKCU\...\Kitware\CMake\Packages\Zephyr-sdk
                              -> <home>/zephyr-sdk-1.0.1/cmake
build/m7/CMakeCache.txt       CMAKE_C_COMPILER
                              -> <home>/zephyr-sdk-1.0.1/gnu/...
```

Neither path exists, and a search of the user profile found no
`arm-zephyr-eabi-gcc.exe` at all. So a reader who trusts either one concludes
the toolchain is installed. The committed `build/m7/zephyr/zephyr.bin` is from
**2026-11-24**, which predates the single-phase and 1024 work, so it is not
the image that passed the gate and must not be flashed as though it were.

### It builds in the other distro, against the same source

The kit and a configured build directory are in the `Ubuntu-22.04` distro, the
same one that holds the image build:

| | |
|---|---|
| kit | `~/zephyr-sdk-1.0.1`, with `gnu/arm-zephyr-eabi` |
| Zephyr | `~/zephyrproject`, version 4.5.0 (the Windows tree is 4.5.99) |
| configured build | `~/x8build/m7sdk`, toolchain variant `zephyr`, from 2026-11-29 |
| the source it builds | `/mnt/c/.../PortentaX8_BringUp/m7` |

**It compiles the Windows repository directly over `/mnt/c`**, which is the
property that matters: the source is the tree being edited, so there is no
copy to go stale - and equally no copy protecting the tree from a build
script, which is why the one below restores what it changes.

### `west build` cannot run there, and the reason is a Python version

```
File ".../west_commands/build.py", line 571, in _sanity_check_source_dir
  srcrel = pathlib.Path(self.source_dir).relative_to(pathlib.Path.cwd(), walk_up=True)
TypeError: PurePath.relative_to() got an unexpected keyword argument 'walk_up'
```

`walk_up` arrived in Python 3.12 and that distro runs 3.10. It is raised by a
sanity check on the source directory, before any compiling, and only because
the source is on another root so the relative path has to walk upward.

**The build directory is already configured**, so the generator can be driven
straight past it: `ninja -C ~/x8build/m7sdk`. Board, source, toolchain and
flags all come from its cache. Nothing about the build needs west.

### Both check-field binaries, built and kept

```
m7-1024-crcoff.bin   28720 bytes   e24782c1c34d00d4ac5afd0ec54bd207
m7-1024-crcon.bin    28800 bytes   909a52e962f382d23b302f5b7fbf99e5
```

Zero warnings each. The off binary is **byte-identical in size to the
2026-11-29 build**, which is the expected result for an unchanged source and
is worth having checked rather than assumed. The on binary is 80 bytes larger
and the polynomial 0x1021 appears twice in its text, so the setting reached
the image rather than merely the header. Both answer `portenta-x8-m7 0.1.0`.

**The tracked source stays at `X8H7_CHECK_FIELD_NONE`.** The firmware's own
note says the field flips in the same change that enables the driver patch
computing it, because the length on the wire moves with it. Patch 0009 exists
now but defaults the field off at load time, so the pairing is made when the
board is set up rather than when the source is committed. The flip was applied
in place, built, and reverted; the tree was confirmed clean afterwards.

### What this leaves for the bench, and the order it has to run in

The board is currently on **vendor firmware at 256 with a driver from the
image that predates patch 0008**, which is why the link works. Getting to a
checked 1024-byte exchange is three changes, and they are taken one at a time
because a dead link gives the same symptom whatever caused it:

| | change | proves |
|---|---|---|
| A | our firmware at 256, driver unchanged | whose firmware is running - `0x09` answers `portenta-x8-m7 0.1.0` instead of the vendor's version |
| B | both sides to 1024 | the frame raise alone, with patch 0007's four intervals re-read |
| C | the check field on both sides | a clean frame passes and a corrupted one is counted |

The way back from each is the vendor's own flashing script on the board, which
needs no Linux downtime and has been exercised. **The bridged peripherals stop
answering at step A** and that is expected rather than a fault: this firmware
serves `0x09` and `0x0A` only.

---

## 2026-12-01 — step A: our firmware is on the coprocessor and answering

### The signing key, and what it is actually for

The project's image-signing keypair did not exist on this machine, so a flash
through `tools/m7load.py` was impossible until it did. It was generated into a
location outside both the repository and any session directory; the public
half is committed as `tools/update_pubkey.h`, and `.gitignore` already
excluded the private half by name and by extension.

**The signature here is a wrong-file interlock, not a security control**, and
the tool says so itself: *"The realistic failure is not an attacker. It is a
stale argument naming the wrong file, which is one shell history entry away at
any time."* The hash covers `image || magic` with a magic per core, so an
image built for one core and offered for the other is refused on its magic,
and editing that magic to retarget it breaks the signature instead.

**That failure is live in this repository rather than hypothetical:**

```
build/m4/zephyr/zephyr.bin   24040 bytes
build/m7/zephyr/zephyr.bin   28384 bytes
```

Two binaries in sibling directories, one character apart in the path.

**Proved in both directions before being relied on**, because a control never
seen to fire has not been tested:

```
m4 image offered for m7   REFUSED: this image is signed for the m4 core and
                          was offered for m7 ...            exit status 2
m7 image offered for m4   REFUSED: ... signed for the m7 core
                          and was offered for m4 ...        exit status 2
m7 image offered for m7   VERDICT valid                     exit status 0
```

The exit statuses were read separately, because the first attempt read them
through a pipe and reported `tail`'s status rather than the tool's - which
would have recorded a refusal as a success.

### The flash, in the four separate verbs

```
install-revert   x8m7revert 755 and x8m7confirm.service, enabled
stage            signature valid; 28704 bytes,
                 sha256 a4747ea487adb32ff031d3f9016fa633260d3b08850cd1b90d90c266c8032565
                 hash matches after the copy to the board
flash            ** Programming Finished **  ** Verified OK **
gate             PASS - whoami answered: appid 'portenta-x8-m7 fw 0.1.0'
confirm          confirmed; this image is now the revert target for the next
```

**The decisive reading, from the board:**

```
/sys/kernel/x8h7_firmware/version -> portenta-x8-m7 0.1.0
```

That attribute is peripheral `0x09` answered over the inter-chip link. An hour
earlier it read `0.0.5-next-53df799-20250314:072359`. A successful write
proves an image was stored; a version that changed proves one is executing.

### The expected consequence, which is evidence rather than a fault

```
/sys/bus/iio/devices/iio:device0/in_voltage0_raw -> -110
```

`-110` is `ETIMEDOUT` reported as a value. Our firmware serves `0x09` and
`0x0A` only, so the bridged analog, pulse, controller-area-network, clock and
serial devices have nothing answering them. **The channel erroring is how the
swap is confirmed from the other side**, and a reader who takes it as a fault
will revert a working flash.

### One variable, and that was the point

The board was on vendor firmware at 256 with a driver predating patch 0008,
also at 256. Our firmware was built at 256 for this step so that **whose
firmware is running** was the only thing that changed. Flashing the 1024 build
against that driver would have changed the exchange size at the same moment,
and a dead link looks identical whichever caused it - an ambiguity this
project has already spent a day on.

### Two things checked that turned out to be nothing

**The status page reported the old version for one read.** `m7fw` is behind a
30-second cache, and the first fetch after the flash was served from a value
computed before it finished. Three fetches 35 seconds apart all read
`portenta-x8-m7 0.1.0`. Worth knowing: for up to half a minute after a
coprocessor flash, that page reports the previous firmware.

**A defect was nearly recorded against `install-revert`.** The unit runs
`/usr/local/sbin/x8m7revert` and a check for it came back absent - but the
check globbed `x8m7confirm*`, which is the unit's name and not the script's.
The script is installed, 755, and the unit loads and is enabled. The safety
net was intact throughout the flash. **The pattern worth keeping: a negative
result from a search is a claim about the search.**

### Carried forward

`tools/x8state.py` now covers both revert files, which `install-revert` asks
for in its own output. It generates them from strings it holds rather than
from tracked files, so a capture is the only copy in this repository - and
`m7load.py install-revert` is the faster way back than a restore.

Still to run, one variable each: **B** both sides to 1024 with the 0008-0011
modules and one reboot, then patch 0007's four intervals re-read; **C** the
check field on both sides, proved by a clean frame passing and a corrupted one
being counted. Both binaries are already built and the driver patches are
already compiled.

---

## 2026-12-01 — step B: 1024 on both sides, and the projection was wrong

### The order, which was the part that could have gone badly

The driver went first and the firmware second, because `x8m7confirm.service`
reverts a coprocessor image whenever `/var/lib/x8m7/pending.json` exists at
boot. Flashing the firmware and then rebooting to pick up the driver would
have rebooted with a pending record and **reverted the flash**, leaving both
sides mismatched again and the cause invisible. So: modules installed, reboot,
then stage and flash and gate and confirm with no reboot in between.

The nine modules were replaced together, not just the core one. Patch 0011
changes what `X8H7_PKT_SIZE` evaluates to and every module in the family
compiles against it, so one left behind would disagree with the others about
the structure they pass each other. The originals are kept on the board in
`extra.pre0011`.

### Phase 1, and the dead link was the point

```
/sys/module/x8h7_drv/parameters/  ->  crc_checked crc_enable crc_errors ...
crc_enable=N   crc_checked=0
/sys/kernel/x8h7_firmware/version: Connection timed out
```

The three new parameters are patch 0009's, so their presence is what proves
the patched driver loaded rather than the old one. The timeout is the driver
at 1024 against firmware still at 256, which is the state this step is
deliberately passing through.

**And `x8h7-resync` behaved correctly in a case it cannot fix.** It reset the
coprocessor three times, reported the link still silent each time, and exited
zero rather than failing the unit:

```
attempt 1: reset, link still silent
attempt 2: reset, link still silent
attempt 3: reset, link still silent
```

A size mismatch is not a desynchronized transfer and no reset repairs it. The
script tried, said so, and left the system up - which is what its own comment
says it is for.

### Phase 2

```
stage     signature valid, 28720 bytes,
          sha256 e76210d15481c437312b1e8c1e609773a7d0ab03fdc7252dd32a72953aba6ce5
flash     ** Verified OK **
gate      PASS - whoami answered: appid 'portenta-x8-m7 fw 0.1.0'
confirm   confirmed; now the revert target for the next image
```

**A 1024-byte superframe crosses and a reply returns.** That is the frame
raise working, on both sides, for the first time.

### The four intervals at 1024, and what they say

Two runs, 200 reads and 100 reads of the version attribute, counters read
either side of each window rather than since boot:

```
interval              count   mean us      count   mean us
transfer                600    1121.5        300    1123.9
turnaround              400      94.9        200     193.9
thread wakeup           400      20.4          -         -
pre-transfer            400       0.7        200       1.1

transfers per read     3.00               3.00
```

**The per-transfer cost grows with the frame, and the projection assumed it
would not.** At 16.67 MHz a 1024-byte transfer is 491.5 us of clocked time.
The measured transfer is about **1122 us**, so roughly **630 us of overhead**
where the 256-byte measurement gave 216.

| | 256 bytes | 1024 bytes |
|---|---|---|
| wire | 122.9 us | 491.5 us |
| measured transfer | ~339 us | ~1122 us |
| overhead | 216 us | **630 us** |
| wire as a fraction of the transfer | 36% | 44% |
| bytes a second through the engine | 755 kB/s | **913 kB/s** |

So the frame raise bought about **21%**, where the table in this file
projected 732 to 1436 kB/s - a figure it overshot by more than half. **The
table's own caveat named this exact mechanism**: it assumed the 216 us does
not grow with the frame, "which is true of descriptor setup and false of the
cache maintenance inside the mapping." The measurement says the cache
maintenance dominates.

### A provisional model, with its limits stated

Two points fit a line of about **0.54 us of overhead per byte** on top of the
216 us fixed cost. Added to 0.48 us per byte of wire at 16.67 MHz, that is
roughly 1.02 us per byte all in, which asymptotes near **980 kB/s** rather
than the wire's 2083:

```
                 overhead    wire    total    kB/s
  1024 bytes       630 us   492 us  1122 us    913     measured
  4096 bytes      2290 us  1966 us  4256 us    961     model only
 16384 bytes      8925 us  7865 us 16790 us    976     model only
```

**Two points cannot distinguish a line from several other shapes**, so this is
a reason to measure a third rather than a result to plan from. 512 or 2048
would settle it, and both are now one flash each. But the direction is not in
doubt and it changes the plan's arithmetic: **frame size beyond 1024 is worth
much less than the earlier table claimed**, and the clock becomes the larger
of the two remaining levers rather than the smaller - a faster clock cuts the
0.48 us per byte of wire and leaves the 0.54 us of overhead alone, which is
about 19% at 25 MHz.

### Two numbers not to misread

**Three transfers per read, where 256 bytes gave two.** Counted, not inferred,
and the same in both runs. Why a third transfer appears at the larger size is
not established and is worth one look before any further size change, because
a spurious transfer is 1122 us of pure cost.

**The 10.35 ms round trip from the wall clock is not link latency.** Each read
in that loop spawns a process, and that is charged to the figure. The transfer
mean above is taken inside the kernel by patch 0007 and is the number to
compare against the 256-byte era; the wall-clock figure is only there to show
the window was long enough for the counters to be meaningful.

---

## 2026-12-01 — step C: the check field works as an instrument and fails as a check

### The warm measurement first, because it was raised before this

Asked at the bench: the first read is always slow, so a mean from a cold
window carries setup the link would not pay sustained. Tested with 100 reads
discarded and a 500-read window, and the **floor** reported beside the mean -
`t_trx_min` is monotonic since boot, so after a long run it is the fastest
transfer the hardware has ever managed:

```
warmed mean          1122.9 us      cold runs gave 1121.5 and 1123.9
floor                1059.6 us      and it did move down during the window
ceiling              1653.1 us
wire at 16.67 MHz     491.5 us
overhead at the mean   631.4 us
overhead at the FLOOR  568.1 us
engine rate            911.9 kB/s mean, 966.4 kB/s at the floor
```

**The effect is real and small.** Warming moved the best case from 1078 to
1059.6 us, about 5%, and left the mean unchanged. But the fastest transfer the
part has ever done still carries **568 us of overhead over the wire time**, so
the cost is structural rather than setup, and the projection's 216 us remains
wrong by a factor of 2.6 even read as generously as the data allows.

### The negative direction, which is the half that passed

Driver with the check field on, firmware still without it - the state the
ordering has to pass through anyway - and the instrument fired on every
exchange:

```
crc_enable  Y
before   crc_checked=9    crc_errors=9
after    crc_checked=47   crc_errors=47      30 reads driven in between
```

**`crc_checked` equals `crc_errors` exactly**, which is the signature of a
wire-format disagreement rather than sporadic corruption: the firmware appends
nothing, so the two bytes the driver reads are never a valid check value. A
check field that fired on some frames and not others would have meant
something else entirely. So the counting, the refusal and the reporting all
work, which is what step C set out to establish about the instrument.

### The positive direction, which failed

With the check field built into the firmware as well, the gate did not pass:

```
gate: FAIL
  the coprocessor did not answer whoami: no reply to verb 0x01 within 2.0s
  (crc_errors=0, resyncs=0)
```

Transfers were completing - `t_trx_n` climbing - and **every one was refused by
the host's check**. Three resets of the coprocessor changed nothing, so this
is not the intermittent desynchronization `x8h7-resync` exists for.

The values, from the message patch 0009 logs for exactly this purpose, over 70
exchanges and identical every time:

```
exchange check field 0E73 does not match 3223 computed over 1024 bytes
```

Three things that narrow it:

- **The coprocessor reports no error of its own.** So the check value this end
  appends is accepted there, and the failure is in the
  coprocessor-to-host direction alone.
- **It is not a byte order swap.** 0x3223 byte-swapped is 0x2332, not 0x0E73.
  That was the first hypothesis and it is eliminated.
- **Both values are constant across all 70 exchanges**, which is consistent
  with identical frames and therefore discriminates nothing on its own. Worth
  stating so it is not read as evidence.

### What this says, and the gap it lands in

The host computes CRC-16/CCITT-FALSE over all 1024 exchange bytes. The
coprocessor's peripheral is configured with a 16-bit width, polynomial
0x1021 and an all-ones initial pattern on both directions. Those agree on
paper, and the software half is pinned to the published check value at probe,
so the arithmetic on this side is not in question.

**So the difference is in what the hardware actually does, and that is the one
thing never read out of the reference manual.** `HARDWARE_FROM_MANUAL.md` has
no entry for the serial peripheral's check unit at all - its only mention of a
check field is that the vendor protocol has none. The specific question flagged
before any of this was tried and still unanswered: with 8-bit data frames and
a 16-bit check field, what span does the peripheral compute over and how does
it transfer the result.

Candidates, none of them tested:

- **the initial pattern not taking**, leaving the register at all zeros
- **a different span** - the payload without the four-byte header, or the
  exchange including the two check bytes themselves
- **the register resetting per transfer rather than per exchange**

### The next step is a read, not another flash

The cheapest discriminating move needs no flash at all: turn the per-transfer
dump on, capture one received exchange, and recompute the check value over it
under each candidate - a different initial pattern, a different span. Whichever
yields 0x0E73 names the difference. The dump is runtime switchable from patch
0005 and its buffer was bounded in patch 0011, so it is safe to use at this
exchange size.

Reading the peripheral's own registers over the debug port - polynomial, size,
initial patterns, enable - is the other read available, and it answers what the
part has rather than what the configuring calls intended.

**Flashing a changed firmware to see what happens is the move not to make
here.** Each attempt costs an erase cycle and a trial, and there are at least
three candidates; the captured bytes settle it arithmetically instead.

### The board was left working, and the loader did its job

`revert --yes-flash` put the previous image back, and the failed image's digest
was recorded so `stage` refuses it again - which is the narrower substitute for
rollback protection the loader documents instead of a version field, seen
working for the first time.

The driver parameter was flipped to its off form rather than removed, so the
mechanism and its reasoning stay in the tree. Final state: 1024 on both sides,
check field off on both, `crc_errors` 0, the coprocessor answering
`portenta-x8-m7 0.1.0`.

---

## 2026-12-01 — sweeping the check value instead of guessing at it

Suggested at the bench, and it is the better method: dump the bytes and
compute over a range of variants to find out whether the assumptions and the
hardware agree, rather than change one parameter and reflash to see. It needs
no erase cycles and it answers "which of all of them" instead of "is it this
one". `tools/crcsweep.py` is that sweep, and its engine is proved against the
published check values of twelve named variants before being trusted.

### The bytes turned out not to need capturing

With the per-transfer dump on for a single read, the received exchange is a
**valid zero-length superframe**:

```
RX: len = 1024, data = [ 00 00 55 55 00 00 00 ... ]
     size 0x0000, checksum 0x5555, and 0x0000 ^ 0x5555 = 0x5555, so the
     header is well formed and declares no payload
```

So the 1024 bytes are reconstructible exactly: four header bytes and 1020
zeros, the buffer having been cleared before the exchange. **Checked rather
than assumed** - CRC-16/CCITT-FALSE over that reconstruction gives `0x3223`,
which is precisely what the driver recorded computing during the check-field
run. The bytes are therefore the right bytes, and no capture under the
check-field firmware was needed.

### The sweep, and it found nothing

14 polynomials, 7 initial values, input and output reflection, two final
XORs, over 12 spans - the whole exchange, the payload after the header, the
exchange plus the check bytes both ways round, and prefixes and suffixes at
five boundaries. **9408 combinations, one match**, and that match is in a
configuration the peripheral cannot be in (polynomial 0xA001, initial 0xC6C6,
both reflections, over exactly the first 248 bytes) against about **0.29
false matches expected by chance** on a 16-bit target. So it is chance.

Directly computed and eliminated as well:

```
target                                      0E73
CCITT over the received exchange            3223   what the driver computed
CCITT over the TRANSMITTED exchange         4393   the other CRC register
CCITT over the 4-byte header alone          7FDA
CCITT over 1020 zeros without the header    630C
CCITT over 1024 zeros                       B76F
received exchange with 0E 73 appended       1A0D   not a zero residue
received exchange with 73 0E appended       CB32   nor reversed
```

The byte-swap hypothesis was already eliminated: 0x3223 reversed is 0x2332.

**So `0x0E73` is not a standard 16-bit CRC of this exchange under any
parameterization or span tried, is not the other direction's register, and is
not a residue arrangement.** Those two bytes were produced by something that
is not a cyclic check over the data.

### What that leaves, and the firmware ordering is not it

The configuration order was the next suspicion and it is correct: the check
registers are written at lines 786-790 of `m7/src/x8h7_slave.c`, after
`LL_SPI_Disable` at 764, so they are set while the peripheral is disabled
rather than being silently refused.

**What remains is the combination never read out of the reference manual**: a
16-bit check width over 8-bit data frames. `HARDWARE_FROM_MANUAL.md` still has
no entry for that unit, and the question has now been flagged three times and
answered none. If that combination is not supported, the two bytes clocked
after the payload are whatever the transmit path held, which fits a value that
is constant across 70 exchanges and unrelated to their contents.

**The next move is still a read.** Either the manual section, or the
peripheral's own `CFG1` read back over the debug port to see whether the check
width actually holds 16 after configuration or was clamped - which needs the
check-field firmware on the part, so it is one deliberate flash for a
measurement rather than for a guess.

### And a dump artifact worth knowing

The exchange captured above **timed out** - `x8h7_h7_pkt_get: ERROR: timeout
expired` - and the reply was empty. That is the dump's own cost, not a fault:
every exchange prints about three kilobytes to the kernel log, which is slow
enough to miss the two-second verb deadline. With the dump off again, three
consecutive version reads answered `portenta-x8-m7 0.1.0` and `crc_errors`
stayed at zero.

It also means the reconstructed bytes come from a failing exchange - which is
the same shape as every exchange during the check-field run, where the gate
failed and nothing answered. The two are consistent, and that is why the
computed value matched.

**A dump-on run should be expected to break the verb timeout**, which is a
second reason the per-transfer dump defaults off and a sharper statement than
the earlier note that the link "wedged" after one.

---

## 2026-12-01 — the check value belongs inside the exchange, not after it

Raised at the bench: with a 1024-byte packet, 1022 is header and data and the
last two are the check value. That is a different arrangement from the one
built, and it is the one to adopt - though it is not the current defect.

### As a diagnosis it is eliminated

If the firmware had placed a check value at `[1022:1024]` of the exchange,
those two bytes would have been non-zero, and the driver's computation over
all 1024 bytes would not have matched a reconstruction of header plus 1020
zeros. It matched exactly:

```
driver computed over all 1024 bytes      3223
CCITT-FALSE over header + 1020 zeros     3223
bytes [1022:1024] as captured            00 00
```

So nothing was written there. And a value could not have been hiding as a
zero, because the check over the first 1022 bytes is `0x4EEE` rather than
`0x0000`. `0x0E73` is not the check over the first 1022 bytes either.

**The sweep had a hole that this found.** Its prefix boundaries were 248, 252,
256, 1020 and 1024 - **1022 was missing**, which is precisely the span this
arrangement implies. Added, along with 1016, and the sweep re-run: 12544
combinations over 16 spans, still one match, still the same configuration the
peripheral cannot be in, against about 0.38 expected by chance. A sweep is
evidence about the spans it tried, and this one had not tried the right one.

### As a design it keeps the exchange size one number

The arrangement in place has the coprocessor arm its transfer for 1024 data
frames and the peripheral append two more, so **1026 bytes cross the wire for
a 1024-byte exchange**. The alternative arms 1022 and lets the hardware append
two, so exactly **1024 cross** and two bytes of payload are given up instead.

| | built | proposed |
|---|---|---|
| on the wire | 1026 | **1024** |
| data frames armed | 1024 | 1022 |
| payload region | 1020 | 1018 |
| what "the exchange size" means | 1024 to a buffer, 1026 to the wire | one number everywhere |

**That last row is the argument.** One number meaning two things is the defect
patch 0011 had just finished splitting apart elsewhere in this driver, where
`X8H7_PKT_SIZE` was serving as both a wire bound and a memory bound. Carrying
the same ambiguity in the exchange size invites the same class of mistake -
and it already has one concrete cost: every length check and buffer size in
patch 0009 had to be written as "the exchange, plus two", which is an extra
term in each place rather than a number that is simply right.

It also costs nothing to adopt. The peripheral counts data frames and appends
the check after them, confirmed from the silicon vendor's own driver before any
of this was written, so arming 1022 instead of 1024 is a constant, and the
driver's transfer length goes back to a single `FIXED_PACKET_LEN`.

**To be taken with whatever fixes the check value itself**, since both sides
move together and there is no reason to spend two flashes where one will do.
Until then the check field stays off on both sides and the exchange stays at
1024 with nothing appended, which is the state the board is in.

---

## 2026-12-01 — reading both sides instead of testing them, which should have come first

Put plainly at the bench: both sides are in this repository, so this is
parseable from code rather than from experiments. That is right, and the code
answers in minutes what an evening of flashing did not.

### What the firmware actually arms, from the source

```
shared/x8h7_xchg.c:18    arm->len = X8H7X_EXCHANGE_BYTES;          /* 1024 */
shared/x8h7_xchg.c:45    if (moved != (uint16_t)X8H7X_EXCHANGE_BYTES) {
m7/src/x8h7_slave.c:140  static uint8_t tx_buf[2][X8H7X_EXCHANGE_BYTES]
m7/src/x8h7_slave.c:141  static uint8_t rx_buf[2][X8H7X_EXCHANGE_BYTES]
m7/src/x8h7_slave.c:353  LL_SPI_SetTransferSize(spi, a->len);
```

So the coprocessor arms **1024 data frames**, its buffers are **1024 bytes
with no room for a check value**, and it treats an exchange as complete when
exactly **1024** frames moved.

**`X8H7_CHECK_BYTES` appears nowhere in the firmware.** It is defined in
`shared/x8h7.h` and used only by the driver patch. So the firmware switches
the peripheral's check generation on and then accounts for it in no other
place: not in the armed length, not in the buffer sizes, and not in the
completion test.

**That last one is the code-level consequence worth chasing.** `moved` is read
from the peripheral's own remaining-frame register rather than from what was
armed - deliberately, and the comment says why. If the generated check frames
count toward that register, `moved` is 1026 against an expectation of 1024, so
every exchange is classified as the wrong length and the state machine
re-arms on that basis. `shared/x8h7.h` asserts that the engines "stay
programmed for the payload and never see those two bytes"; the firmware never
checks that assertion, and nothing in the tree establishes it for the
generation side.

### A counter that nearly became evidence, and did not

The gate's failure message reads
`no reply to verb 0x01 within 2.0s (crc_errors=0, resyncs=0)`, and that zero
was about to be written down as "the coprocessor's receive check agreed, so
the algorithm is right and only the transmit path is wrong" - a conclusion
that would have redirected the whole investigation.

It is `self.decoder.stats.crc_errors` from `tools/linkframe.py`: **the host
client's inner-frame decoder**, counting our own `A5 5A` framing. It reads
zero because the kernel driver refused every exchange on the exchange-level
check, so no bytes ever reached the frame layer at all.

**So there is no evidence either way about the coprocessor's receive check**,
and the asymmetry that number seemed to show does not exist in the data.
Checked before use, which is the only reason it is not in this file as a
finding. The host driver's own `crc_errors` was climbing through 56 and 64 at
the same moment, which is what made the zero worth questioning.

### What arithmetic has eliminated, so the code reading has less to cover

`0x0E73`, against a received exchange of a four-byte header and 1020 zeros
whose software check is `0x3223`:

- not a byte swap - `0x3223` reversed is `0x2332`
- not a standard 16-bit check under 14 polynomials, 7 initial values, both
  reflections and two final XORs, over 16 spans including 1016, 1020, 1022
  and the exchange plus the check bytes both ways round - 12544 combinations,
  one match against 0.38 expected by chance, in a configuration the
  peripheral cannot hold
- not the other direction's value - the host's own transmit buffer checks to
  `0x4393`
- not a residue arrangement - appending the value either way round gives
  `0x1A0D` and `0xCB32`, neither zero
- not a slice of a wider register - 32-bit, 24-bit and 8-bit variants over the
  same bytes produce nothing containing `0x0E73`
- not a value hiding inside the exchange at `[1022:1024]` - those bytes were
  zero, established because the driver's own computation over all 1024 matched
  a reconstruction of header plus zeros exactly

### So the question is narrower than it was

Two bytes are being clocked after the payload that are not a cyclic check of
it under any arrangement tried. The firmware enables the generator and adjusts
nothing else. **The next read is the peripheral's own registers** - the check
width as it actually holds after configuration, and whether the remaining-frame
register counts the generated frames - and both need the check-field firmware
on the part, so that is one flash taken for a measurement.

The manual section on that unit is still unread and still the shortest path.
`HARDWARE_FROM_MANUAL.md` has no entry for it, which is now the fourth time
that gap has been the blocker.

---

## 2026-12-01 — the check field works, and the answer was in the chip vendor's driver

### Where it was found, which is the point

Put at the bench: both sides are in this repository and the chip vendor's own
driver is the source of truth for the part, so this is parseable from code.
Both were right, and the answer took minutes once it was looked for there
rather than on the wire.

`stm32h7xx_hal_spi.c`, in the vendor's own initialization:

```
    /* Write CRC polynomial and set MSB bit at 1 in SPI Register */
    /* Set MSB is mandatory for a correct CRC computation        */
    crc_poly_msb_mask = (0x1UL << ((crc_length >> SPI_CFG1_CRCSIZE_Pos) + 0x1U));
    WRITE_REG(hspi->Instance->CRCPOLY, (hspi->Init.CRCPolynomial) | crc_poly_msb_mask);
```

**The polynomial register does not take the polynomial.** It takes the
polynomial with its implicit leading term written out. For a 16-bit width the
encoded size is 15, so the mask is `1 << 16` and the register wants
**0x11021** where this firmware was writing **0x1021**.

Which branch applies was checked rather than assumed: the vendor's code writes
the polynomial bare and sets a wide-computation bit instead, but only for a
16-bit width on a peripheral that is **not** one of the full-featured
instances, or a 32-bit width on one that is. `stm32h747xx.h` lists the first
three serial peripherals as the full-featured ones, and this bridge is on the
third at a 16-bit width, so neither case holds and the mask is what applies.
The wide-computation bit stays clear, which is its reset state.

**And this explains the sweep's negative result rather than contradicting
it.** 12544 parameter and span combinations found no standard check producing
0x0E73, which is what a malformed polynomial looks like: not a different CRC,
but no CRC. The search was not wasted - it ruled out every explanation that
would have been cheaper to believe, and left only the register itself.

### Proved in both directions, the negative one first

```
with the field on here and off on the coprocessor:
  crc_checked = crc_errors, 8 of 8 in the boot window      (70 of 70 earlier)

with both sides on, the polynomial register corrected:
  gate: PASS - whoami answered: appid 'portenta-x8-m7 fw 0.1.0'
  before   checked=18   errors=8
  after    checked=621  errors=8     603 checked, ZERO new errors
```

The eight errors are the window between the driver loading with the field on
and the firmware being flashed, which the ordering has to pass through. They
are left in the count rather than cleared, because a counter that only ever
reads zero is one nobody can tell is working.

### What it costs, measured

```
                      without the field    with it
mean transfer             1122.9 us        1168.0 us
floor                     1059.6 us        1056.9 us
engine rate (mean)         911.9 kB/s       876.7 kB/s
```

**About 45 us a transfer, roughly 4%.** Two more bytes on the wire account for
1 us of that. The rest is this processor computing the field in software twice
per transfer - once to append, once to verify - over 1024 bytes each way,
which is 16384 bit iterations. The coprocessor spends nothing, because it has
the register.

**The floor did not move**, which places the cost in the computation rather
than in the transfer, and is consistent with that reading.

**A comment in patch 0009 is now weaker than when it was written.** It justifies
a bit-serial implementation over a table by saying the table "would not touch"
a 216 us per-transfer cost. The per-transfer cost is 630 us rather than 216,
and the software check is 45 us of it, so a table would recover perhaps 35 us
- about 3% of throughput. That is no longer negligible, and the comment's
arithmetic rested on the figure this evening corrected.

### What is on the board now

Both sides at a 1024-byte exchange with the check field on, the coprocessor
answering `portenta-x8-m7 0.1.0`, 603 exchanges checked clean, and the image
confirmed so it is the revert target for the next one. `X8H7_CHECK_FIELD` and
`tools/crc-enable.conf` are both committed in their on form, so neither side
can move without the other being a deliberate choice.

### Still open, and unchanged by this

**Three transfers per read**, where a 256-byte exchange gave two. Counted
identically across every run tonight and not explained. At 1168 us each, a
spurious transfer is the largest single cost on the link.

**The check value belongs inside the exchange rather than after it**, so that
1024 bytes cross rather than 1026 and "the exchange size" means one number
everywhere. Recorded earlier today; worth taking with the next firmware
change rather than on its own.

---

## 2026-12-01 — the check field is now free, and the third transfer is explained

### Driver patch 0012: a table, and it recovered more than was predicted

The estimate was 35 us of the 45 us the software check cost. Measured:

```
                        no check field    bit-serial    table
mean transfer              1122.9 us      1168.0 us    1122.9 us
engine rate                 911.9 kB/s     876.7 kB/s   911.9 kB/s
```

**It recovered all of it.** A byte at a time through a 256-entry table is
about an eighth of the operations of a bit-serial loop, which against a
1122.9 us transfer leaves nothing measurable. The check field now costs
nothing in the mean.

**A check field that became free is what a check field that stopped working
looks like**, so that was the first thing tested rather than the last:

```
crc_checked 1521   t_trx_n 1521        every transfer checked, none skipped
+50 reads -> checked +150, transfers +150, errors 0
```

`crc_checked` equal to `t_trx_n` exactly is the proof - the counter moves once
per transfer, so no transfer went unchecked.

**The table is built at attach, before the selftest**, so the selftest proves
the table rather than building it afterwards and proving nothing. And the
bit-serial form is kept, used only by that selftest, which now compares the
two over every byte value at every length from 1 to 256. The published vector
alone would not have caught a single wrong table entry: nine bytes cannot
reach 247 of the 256 entries, so a typo in any of them would pass. The
arithmetic was also checked on the host before the build - the published
value, zero disagreements against the loop, and 0x3223 over the real
exchange - so the board was not the first place the algorithm ran.

The driver refuses to attach if either check fails, so a working link is
itself the evidence both passed.

### The third transfer, read out of the code rather than guessed

Three transfers per read, 3.00 in every run tonight, and the handler says why:

```
m7/src/x8h7_slave.c:526
    /* Arm before waking anyone: the controller may start the next
     * exchange immediately and does not wait for a thread. */
    arm_exchange(&next);
    k_sem_give(&exchange_done);
```

The completion handler arms the next exchange **before** waking the thread,
which it must: the controller does not wait, and arming late is the defect
this transport was rebuilt to avoid - 217 of 336 handler runs found chip
select already asserted for the next exchange. So when the thread then builds
a reply, the buffer it writes is the one after the exchange already armed.

```
transfer 1   the request arrives
transfer 2   the exchange already armed, carrying the other buffer - empty
transfer 3   the reply
```

**So it is an artifact of request and reply, not a link defect.** In a
streaming pattern every buffer carries payload, so the middle exchange carries
data rather than nothing and the cost disappears. The earlier reading of this
as "a spurious transfer is 1122 us of pure cost" holds only for a peripheral
read.

### And it prices the case for size negotiation

A peripheral read costs three transfers whatever the exchange size, so the
frame size multiplies it:

```
at 256 bytes    3 x ~339 us  = about 1.0 ms a read
at 1024 bytes   3 x 1122.9 us = about 3.4 ms a read
```

**A peripheral read is therefore 3.4 times slower at the larger frame**, while
streaming is faster. That is the strongest argument yet for the coprocessor
asking for a size rather than one size being chosen: streaming takes the large
exchange, peripheral reads keep a small one, and neither pays the other's
cost.

Whether the empty middle exchange can be removed at all is a separate
question. The thread would have to abort the armed exchange and re-arm with
the reply before the controller clocks it, which reintroduces exactly the race
that arming-in-the-handler exists to avoid. It is not worth taking for
streaming, where the exchange is not empty.

---

## 2026-12-01 — does a transfer overstep and pull more transfers after it

The question as put at the bench: not secrets escaping, but a transfer running
past its bounds and initiating further transfers because of the overstep. The
coprocessor counts exactly that, and the driver cannot - the driver counts what
it asked for, not what happened on the wire.

```
$ python tools/x8link.py wire --host <board>
exchanges 1825
short_exchanges 0
overruns 1
arm_failures 0
exchange_bytes 1024
payload_bytes 1020
declared_cap 1020
check_field 1
check_errors 0
check_dropped 0
```

**No overstep, over 1825 exchanges.**

- `short_exchanges 0` - the controller never released slave-select before the
  agreed length, which is the one case completion cannot see and the reason
  that edge is watched at all
- `arm_failures 0` - the engine never refused a reload, so no exchange ran
  against a half-armed peripheral
- `overruns 1` - one, and the firmware's own comment prices it: "Harmless
  once, and a sign the thread is starved if it accumulates". One in 1825 is
  the first exchange, before anything had been built to send

So the third transfer per read is not an overstep spawning another transfer.
It is the arming order - the completion handler arms the next exchange before
waking the thread, which it must, so a reply lands in the buffer after the one
already armed. That was read out of the code and these counters agree with it
rather than offering a second explanation.

### Two things this confirmed that were not its purpose

**The check field, from the other side.** `check_field 1` with
`check_errors 0` and `check_dropped 0` is the coprocessor reporting that it is
computing the field and has found no bad value from this end. That is the
direction claimed earlier today from `linkframe`'s decoder counter and
withdrawn when the counter turned out to measure something else. It is now
established from the counter that actually measures it.

**One exchange in three carries content.** `superframes 666` against
`exchanges 1803` in the first reading is 37%, which is the three-transfer
pattern seen from the coprocessor's end: of the request, the already-armed
empty exchange and the reply, only two carry a superframe and one of those is
the request arriving. An independent arrival at the same structure, from a
counter that was not consulted when it was worked out.

### And the counters are reachable now

`tools/x8link.py` offered only `whoami` on its command line, so these had to
be read through a throwaway script. It now takes `stats` and `wire` as well,
printing the firmware's text as it comes rather than parsing it - the
firmware owns that field list, and a second definition of it here is a second
thing to keep in step.

**A stale diagnosis was removed in the same pass.** The no-answer path printed
that the kernel's driver did one 256-byte transfer while every vendor firmware
did two, so no vendor firmware could answer. Both sides now run at 1024 with
our own firmware resident and the link answers, so that text would have sent a
reader to repair something already right. It is replaced by the three things
actually worth checking, cheapest first: whether the version attribute still
reports our firmware, whether `crc_errors` equals `crc_checked` (which is the
two sides disagreeing about the check field rather than a dead link), and
whether the coprocessor needs its reset line pulsed.

---

## 2026-12-01 — the empty slot already gets filled, and three per read was the harness

Asked at the bench: the link is full duplex, so would filling the idle
outbound slot remove the third transfer. The premise about duplex needed
correcting - it is already bidirectional, both directions armed to the same
length in one exchange - but the instinct was right about the slot, and the
measurement says the filling already happens.

```
transfers per read against the number of readers in flight:
   1 concurrent    40 reads    120 transfers  3.00 per read   10.7 ms per read
   2 concurrent    40 reads    110 transfers  2.75 per read    6.0 ms
   4 concurrent    40 reads    101 transfers  2.52 per read    4.2 ms
   8 concurrent    40 reads     71 transfers  1.77 per read    3.5 ms
  crc_checked 2341  crc_errors 0
```

**So 3.00 was a property of the test and not of the link.** Every
transfers-per-read figure taken earlier used sequential processes, one at a
time, which guarantees a single outstanding request and therefore guarantees
the empty middle exchange. With eight in flight the figure is 1.77 and the
wall time per read falls from 10.7 ms to 3.5 ms.

**And there is no driver change to make for it.** The superframe already
carries many subframes, `x8h7_pkt_enq` already batches whatever is queued into
the next exchange, and patch 0002 already matches replies to requests by
sequence - which is the part that makes more than one request in flight safe.
The capability was built and never exercised.

The check field stayed clean throughout, which matters because concurrency is
the condition under which a shared buffer would show up as corruption.

### Why it stops at 1.77 rather than 1.00

The vendor's peripheral module for the firmware channel keeps **one reply slot
per device**:

```
tdir/x8h7-c0b3550/x8h7_h7.c:56    x8h7_pkt_t          rx_pkt;
tdir/x8h7-c0b3550/x8h7_h7.c:100   memcpy(&priv->rx_pkt, pkt, sizeof(x8h7_pkt_t));
```

Every arriving packet overwrites it, so concurrent readers of that peripheral
contend for one slot and partially serialize. The reading code does check the
peripheral and opcode of what it finds, so a reply of the wrong kind is
rejected rather than believed - two concurrent reads of the same attribute get
the same answer either way, which is why this is a throughput limit here and
not a wrong answer.

**It is not worth changing, and the reason is which peripherals exist.** Our
firmware answers two: the firmware channel, which is where this limit is and
which serves an identity string nobody reads in a loop, and the byte pipe,
which is the streaming path and is a character device rather than a single
slot. The limit sits on the one that does not matter.

### What this changes about the earlier entries

The entry above this one explains the third transfer from the arming order,
and that explanation stands - the completion handler must arm before the
thread runs, so a reply lands in the buffer after the one already armed. What
was wrong was treating 3.00 as the cost of a peripheral read. It is the cost
of a peripheral read **with nothing else in flight**, and the link fills the
gap as soon as there is anything to put in it.

The pricing of size negotiation is affected the same way: a peripheral read
costs about 3.4 ms at 1024 bytes when it is alone and about 2.0 ms when eight
are in flight, against about 1.0 ms at 256 bytes alone. The argument for
negotiation is weaker than it looked an hour ago, though not gone.

---

## 2026-12-01 — the clock is 25 MHz, and a reboot failure I blamed on it

### The sweep, with the check field as the instrument

```
rate asked   answered  mean xfer   checked   errors     kB/s
tree          150/150    1169.8 us      450        0    875.3
25000000      150/150     924.3 us      450        0   1107.9
50000000        0/150     680.8 us      503      503   1504.1
12500000      150/150    1405.3 us      450        0    728.7
```

**Read the 50 MHz row before anything else.** It reports 1504 kB/s, the
highest figure in the table, with every one of 503 exchanges refused and not
one read answered. A throughput number taken at that rate without the error
count beside it would have been the best result of the evening. That is the
whole case for ordering the check field before the clock, demonstrated rather
than argued.

12.5 MHz is there as the other control: slower, and still zero errors, so the
field is not producing false positives at a rate the part is comfortable at.

### 25 MHz, soaked

```
800/800 reads answered
  exchanges checked 2400, errors 0 (0.0000%)
  mean transfer 922.3 us, engine 1110.3 kB/s
```

Repeated after a power cycle and a fresh boot: 922.3 us against 922.7 us
earlier, which is the same number twice from different boots. Against the
device tree's effective 16.67 MHz that is **1110 kB/s from 875, about 26.5%**,
and the transfer falls from 1169.8 us to 922.3 us.

**A first soak had to be thrown away.** It reported 1165.9 us while claiming
25 MHz, which is the 16.67 MHz figure - the rate had never been set, because
`echo 25000000 | sudo -S tee ...` makes the elevation read its password from
the pipe and the write silently fails. The timing is what caught it, which is
why the soak script now prints a rate implied by the measured transfer rather
than only the rate it asked for.

### The reboot that did not come back, and the explanation that was wrong

With `link_hz=25000000` added to the boot-time module arguments, the board was
rebooted and did not return. Not the network: another device on the same
subnet answered in 3 ms and the gateway was reachable, both checked before
concluding anything.

**It was blamed on the clock, and that was wrong.** The reasoning looked sound
- the drop-in edits a unit that is `WantedBy=sysinit.target`, a hang there
stalls the boot before the network starts, and the leading dash on that line
forgives a non-zero exit but not a hang. A confident mechanism was written
into the tracked configuration file.

Then a power cycle brought the board back **with that exact line still in
place**, and it came up clean: `link_hz` read 25000000, the identity verb
answered, and the soak above found zero errors across 2400 exchanges. So the
boot-time clock boots. The explanation was an over-attribution to the most
recent change, and the file has been corrected.

**The cause is unknown and is being left that way.** Guessing again would
produce another plausible paragraph with the same standing as the last one.

### What would have answered it, and has been deferred four times

`console=ttymxc2,115200` is already on the kernel command line, so a 3.3 V
serial adapter on the carrier's first serial port would have shown where the
boot stopped - loader, kernel or userspace - instead of leaving it to
inference and a power cycle. It has been on the "check at next bench session"
list since the first session.

**This evening is the second time an unexplained silence cost real time**, the
first being the fifteen-second restarting that turned out to be a cable. In
both, a console would have been the shortest path, and in both its absence
turned a diagnosis into a sequence of guesses.

### A number that held up

Temperature through the sweeps and soaks: **58 to 61 C**, reported at the
bench and read off the thermal zone. Nothing thermal is involved in any of
the above, and the clock increase did not move it.

---

## 2026-12-01 — the frame is not a lever, and the plan's founding premise was wrong

### The measurement, at the settled clock

```
exchange   mean transfer   usable   engine rate   overhead per byte
   1024        922.3 us     1020    1105.9 kB/s      0.581 us
   4096       3783.4 us     4092    1081.6 kB/s      0.604 us
```

Taken twice at 4096 - 3783.0 us and 3783.4 us - so the figure is not noise.
Both at 25 MHz with the check field on and zero errors.

**The prediction was wrong, and in the interesting direction.** It said about
1148 kB/s at 4096 against 1110 at 1024, a 3.4% gain for four times the frame.
The measurement is 1081.6, a 2.2% **loss**, and well outside the agreement
between the two samples.

### What the two points say

A straight line through them, at 25 MHz:

```
  slope      0.931 us per byte
  intercept  -31 us
```

**There is no fixed per-transfer cost left to amortize.** An intercept of
roughly zero means the exchange costs what its bytes cost and nothing for
being an exchange, so making it larger spreads nothing over more data. That is
why 4096 does not win, and why it slightly loses: a larger buffer costs a
little more per byte to prepare than a smaller one.

### Which contradicts the premise the whole plan was built on

The plan says the binding constraint is "per-transfer overhead, charged
whatever the size", and prices it at 216 us. That figure came from patch
0007's measurement at a 256-byte exchange, and it was read as a fixed cost. It
is not. Per byte, the same overhead reads:

```
   256 bytes at 16.67 MHz    216.0 us total    0.844 us per byte
  1024 bytes at 16.67 MHz    678.3 us          0.662 us per byte
  1024 bytes at 25 MHz       594.6 us          0.581 us per byte
  4096 bytes at 25 MHz      2472.7 us          0.604 us per byte
```

Fitting the two 16.67 MHz points gives about **62 us fixed plus 1.082 us per
byte**. So the fixed component was never 216 us - it was around 62, and the
rest was per-byte work misread as setup. By 1024 bytes the 62 us is already
spread thin enough to be invisible, which is exactly what the 4096 point
shows.

**The consequence for the plan is large.** "Raise the frame" was Stage B's
headline and the reason the exchange went from 256 to 1024. That move was
right - 256 to 1024 did gain, because it amortized the fixed part - and it is
also the end of the road. 4096, 16384 and the 65535 ceiling are worth nothing
in throughput, and the projection table that priced them at 1873 and 2677
kB/s was modeling a fixed cost that is not there.

**The clock is the lever that remains**, and this is why it earned 26%: it cuts
the wire term, 0.48 us per byte at 16.67 against 0.32 at 25. What is left is
about **0.60 us per byte of driver and mapping work**, which is twice the wire
cost at 25 MHz and is now the largest single item on the link. That, not the
frame size, is where the next throughput comes from.

### And the latency argument reverses too

```
wall per read   1024 bytes   about 10 ms
                4096 bytes        18.8 ms
```

So the larger frame nearly doubles the time to complete a peripheral read
while giving up throughput. There is no regime in which it is the better
choice, which also weakens the case for size negotiation: the thing
negotiation was for - a large exchange for streaming and a small one for
peripheral reads - has no large exchange worth having.

### The board was put back at 1024

Both sides, check field on, zero errors, verified from the coprocessor's own
counters: `exchange_bytes 1024`, `short_exchanges 0`, `check_errors 0`.

**And the revert path failed on the way, which is a defect worth its own
entry.** `m7load revert --yes-flash` reported `** Programming Failed **` and
left the coprocessor on the 4096 image - but it had already rewritten its own
state, so `previous.bin` became the 4096 image and the 1024 one it was
supposed to restore was no longer the revert target. Recovery was to stage and
flash the 1024 image explicitly, which worked first time and verified.

That is the safety net failing in two ways at once: the flash did not take,
and the record of what to go back to was overwritten before the flash was
known to have succeeded. State should be written after a successful program,
not before.

## 2026-12-01 — the exchange length became negotiable, and two audits found the design wrong at its root

**Built, not yet proved on hardware.** Everything below compiles, the state
machine's selftest passes on a host, and the coprocessor image links with
54.18% of its RAM used. Nothing in this entry has been clocked over a wire
yet, and the entry says so rather than reading as a result.

### Why build this at all, when the entry above argues against it

The frame-size measurement concluded that "the thing negotiation was for — a
large exchange for streaming while peripheral reads keep a small one — has no
large exchange worth having." That stands. Negotiation was built anyway, for
three reasons that survive it:

- **Measuring the link needs the length to be a variable.** Every figure in
  this file above was taken at a length baked into two images, so each point
  cost a flash of both sides. A length that moves at runtime makes the
  packet-size axis and the clock axis one script instead of nine flashes, and
  the conclusion that frame size is not a lever was itself drawn from two
  points taken that expensively.
- **A mismatch currently needs a reflash to recover.** The two ends must agree
  at every instant, and before this the only way back from a disagreement was
  to flash one of them. That is the recovery path, not an optimization.
- **The measurement that weakened it was taken on an implementation these
  audits then showed to be broken.** Lowering the ceiling to 4096 on the
  strength of it was proposed and rejected for exactly that reason: it would
  shrink the range before the range had been measured with working code.

### The root error: this peripheral is a clock counter, not a framer

`m7/src/x8h7_slave.c` sets `LL_SPI_NSS_SOFT`, and its own comment has said all
along what that means — "the peripheral does not gate shifting on its
slave-select input at all: it shifts on the clock, and the exchange is bounded
by the transfer size."

The negotiation fallback was designed against the opposite assumption, that
chip select bounds each exchange. It does not, and three things follow:

- **A length mismatch does not necessarily break framing.** Armed for four
  times what the controller clocks per transfer, this side accumulates four of
  the controller's transfers into one exchange and completes normally. Byte
  zero of the receive buffer is then the controller's *genuine header*, every
  cycle, deterministically — so a header check passes on a link that is
  mis-framed, and the detector built on it reports health.
- **`short_exchanges` reads zero on a link whose length nobody is changing,
  which is a narrower fact than it looks.** `moved` is computed as
  `TSIZE − CTSIZE` at end of transfer, and `CTSIZE` is zero there by
  definition, so `moved` always equals the length this transfer was **armed**
  at. Commit `d22b672` answered the overstep question with "no short
  exchanges in 1825", and what that establishes is only that the armed length
  was clocked in full — not that the content was framed, which under soft
  slave-select is a separate question and the one the preceding item is
  about. The `arm_failures 0` half of the same claim holds unchanged.

  **CORRECTED 2026-12-01, by watching it move.** An earlier revision of this
  entry said the counter "can never increment" and was "evidence about
  nothing". That is wrong, and the mistake was reasoning about the
  comparison's left side without reading its right side. The branch compares
  `moved` against `x->exchange_bytes` — the length **in force in software** —
  not against the `TSIZE` it was just read from. The two are equal only while
  nobody is changing the length. During the dropped-command proof below they
  diverged, and the counter reached **182**, matching `check_errors` exactly:
  the same 182 exchanges, seen by both detectors. So it is live, and what it
  reports is an exchange completing at a length other than the one now in
  force, which is the mismatch condition itself.
- **The stall is real but circular, and not where it was looked for.** Armed
  for more frames than the controller goes on to clock, this side waits with
  frames outstanding and no end-of-transfer — so the thread is never woken and
  every detector that counts *completed* exchanges counts zero. It cannot ask
  for the clocks it needs either, because the request line is asserted from
  the thread that is blocked.

### What that means for detection: two mechanisms, neither redundant

| mismatch | what it looks like | what sees it |
|---|---|---|
| armed shorter than the controller clocks | exchanges complete on schedule carrying garbage, with a plausible header at offset zero | the check field, and a header declaring more than the exchange carried |
| armed longer | exchanges stop; nothing completes | a timeout sampling the outstanding-frame count |

A run-of-invalid counter cannot see the second, because nothing calls it. A
timeout cannot see the first, because nothing has stopped. Both are built.

**Negotiation is only safe with the check field on**, and that is now stated
where it can be read rather than left to be discovered. With the field off,
the only validity evidence is a header that a mis-framed link still supplies.

### The bugs the audits found, each fixed

- **The coprocessor marked a header valid that declared more than its exchange
  carried**, clamping silently instead of refusing. The strongest available
  evidence of a disagreement was being read as proof of agreement, so the
  fallback could never fire. The controller end had always refused this case;
  this side now does too, and counts it as `rx_oversize`.
- **The receive clamp used the length now in force rather than the length the
  completed exchange was armed at.** Those differ on *every* size increase,
  because the completion handler applies a staged length and only then releases
  the semaphore — so a 256-byte buffer was bounded by 1020 and the parser
  walked 768 bytes that were never clocked, handing fabricated subframes to
  peripherals. The armed length is now passed over with the buffer, read off
  the peripheral's own register.
- **A zero-size header produced no signal at all on the host.** The test was
  `if (hdr->size && !crc_bad)`, so an all-zeros receive buffer took neither
  branch. With the coprocessor armed longer, three exchanges in four read all
  zeros and nothing counted them, which is what made one mismatched pair
  undetectable by *either* end. A legal empty superframe carries checksum
  `0x5555`; all-zeros does not, and is now counted invalid.
- **The host packed subframes against the buffer rather than the length in
  force.** With the ceiling raised 64-fold this would have packed up to 65532
  bytes into a 1024-byte exchange. Nothing overruns, so no fault and no
  warning — but the declared size exceeds what is clocked and the far end
  discards the whole superframe, losing every subframe in it including the ones
  that fit.
- **The per-exchange clear covered the whole allocation**, 128 KB of memset per
  exchange whatever its length — more memory traffic than moving the data.
  Bounded to the length in force, and to the larger of this length and the next
  so an increase is not one exchange late.
- **The host never reset its idle run when a length was adopted**, so the
  mismatch window left it at up to 7 and the first imperfect exchange at a
  newly commanded length reverted to the fallback.
- **The reply to the `exch` verb was clocked at the NEW length**, while both
  files documented the opposite and the procedure has the controller still at
  the old one — so the acceptance the operator was told to wait for could never
  arrive. A staged length now waits one extra arming, which is the one that
  swaps to the reply buffer.
- **Thread and interrupt both mutate the staged length and the idle run.** A
  completion landing inside `note_invalid` could discard the fallback while
  still counting the revert — the one recovery the scheme depends on, lost,
  with the counter claiming it happened. The thread's calls now hold interrupts
  off.
- **An ignored transfer return.** With the ceiling raised, a length the
  controller refuses is commandable; a refused transfer left the previous
  buffer in place, and because the clear covered only the old length the tail
  could still hold a header that passes its own checksum — so a transfer that
  never happened could be counted valid.
- **Completed exchanges the thread never sampled were silent.** The semaphore
  saturates at one, so a second completion overwrote the handoff and the first
  buffer was never parsed. Counted now as `rx_dropped`, because "eight
  consecutive invalid" meant eight consecutive *of those sampled*.

### The invariant nothing checked

The fallback, the idle limit, the boot default and the ceiling exist twice —
once in the firmware, once inside a kernel patch, in different trees under
different licenses with no shared header. The scheme's safety rests entirely on
the fallback matching, and the boot default matters more still, because at boot
neither end has anything to fall back *from*.

`tools/linkpair.py` now asserts all four pairs, prints one line per pair
including the agreements, and has a `--selftest` that plants a disagreement in
each and checks it is refused — because a text-matching check is evidence only
about what it was given.

### What this costs

- **256 KB of the coprocessor's 512 KB**, permanently, for four buffers at the
  ceiling. Measured from the linker, not estimated: RAM 284036 of 524288,
  54.18%. The memory-protection-unit alignment concern was speculative and did
  not materialize.
- **About 128 KB resident on the Linux side** for the pair of transfer
  buffers, against 2 KB before.

### Still open

- **None of it has been clocked over a wire.** The two-direction proof — a
  size change commanded and used, then a command deliberately dropped and both
  ends observed to reach 256 on their own with no reset — is the next step and
  has not been run.
- **There is no console on the coprocessor** (`CONFIG_CONSOLE=n`), and the only
  path to the `exch` verb is the link it changes. Any state the fallback cannot
  recover is a power cycle or a reflash.
- The packet-size and clock-rate measurement this was built to enable.

---

## 2026-12-01 — the fallback proved on hardware in both directions, and a deploy that left the board with nine empty files

**The negotiated exchange length runs on the board, and both directions of
the failure it exists to survive have now been clocked over the wire.** The
previous entry ended with "none of it has been clocked over a wire"; this is
that measurement. It also records a deploy failure that cost the board its
bridge driver, because the two defects behind it were in committed code and
would have fired on anybody who ran it.

### What was deployed

Driver first, then firmware, which is the order
`kernel/deploy_x8h7_modules.py` enforces: the peripheral modules talk to the
coprocessor as they unload, so that step needs the link it is about to break.

- The nine bridge modules from the build carrying patch 0014, driver 37648
  bytes, installed and verified by digest against the staged copies.
- `zephyr.bin` 29788 bytes, sha256 `d02ae51ab2689465`, signed, staged, flashed
  over the debug port with OpenOCD reporting `** Verified OK **`, gated, and
  confirmed. The firmware reports `built Dec  1 2026 01:48:25`, which is how a
  running image is told from a stored one.

The coprocessor's counters came up carrying everything the change added:
`exchange_max 65532`, `exchange_fallback 256`, `sizes_taken`,
`sizes_refused`, `size_reverts`, `rx_oversize`, `rx_dropped`, `stalls`.

**Loading the driver resets the coprocessor.** Its uptime read 18 s
immediately after the module set came up. Worth knowing because
`x8h7-resync.service` explains that rebooting the application processor does
NOT reset that core, which is true and is about a different event.

### Proof one — a size change commanded, accepted and used

Run four times, 1024 → 2048 → 4096 → 8192 → 1024, each by commanding the
coprocessor over the byte pipe and then writing the module parameter.

**Both commands go over one secure-shell session.** Two invocations of the
host tool would each pay a fresh connection and the ends would disagree for
seconds; over one session the window measured **0.58 to 0.59 s** every time,
and no fallback fired in it.

| | |
|---|---|
| the reply to `exch` | `staged 8192, in_force 4096` — it reports the length it will arm and the one still in force, because the reply itself has to be clocked at the old length |
| both ends after | at the commanded length, read from the coprocessor's own counters rather than from the commands returning |
| `sizes_taken` | advanced by one per change; `sizes_refused` 0, `size_reverts` 0, `stalls` 0 |
| the wire | 21 transfers after the change carried 172074 bytes, which is 21 × 8194 exactly: every one of them at 8192 plus the two check bytes |
| check errors | 0 across 142 exchanges checked |

### Proof two — the command dropped, and both ends reach 256 on their own

The coprocessor was commanded to **16384** and Linux was told nothing,
leaving it clocking **8192**. This is the direction that had no mechanism at
all before this change set. The coprocessor is armed for 16386 bytes and
Linux clocks 8194, so its transfer cannot complete, and the end-of-transfer
interrupt that notices everything else never fires.

```
  coprocessor  exchange_bytes 8192  size_reverts 0  stalls 0  check_errors 0  uptime 283s
  host         exchange_bytes 8192  size_reverts 0  crc_errors 0
  coprocessor replied: staged 16384 | in_force 8192 | max 65532 | fallback 256
     3.3s  host 256    reverts 1    link silent
     3.9s  host 256    reverts 1    link answers
  coprocessor  exchange_bytes 256  size_reverts 1  stalls 8  check_errors 182  uptime 288s
  host         exchange_bytes 256  size_reverts 1  crc_errors 8
```

**Both detectors fired, and each saw only its own half of the failure.**

- The coprocessor **stalled 8 times** and reverted. That is the thread
  timeout, double-sampling the outstanding-frame count, and it is the only
  thing that could have seen this: a transfer that never completes looks
  exactly like a quiet link to every counter driven by the completion
  interrupt.
- Linux's check errors advanced by **exactly 8**, which is `X8H7_IDLE_LIMIT`,
  and then it reverted. Its exchanges completed the whole time, carrying
  content it could not parse.
- The coprocessor counted **182 check errors** during the mismatch and
  delivered none of them.
- **And `short_exchanges` reached 182 as well**, the same number, which
  corrects a claim made in the entry above this one: that counter was
  described there as structurally unable to increment. It can, because it
  compares what moved against the length in force in software rather than
  against the length the peripheral was armed at, and the dropped command is
  exactly what drives those apart. The correction is recorded at that claim
  rather than only here.

**The coprocessor ran throughout: 283 s of uptime before, 288 s after.** It
recovered because both ends independently chose the same constant, not
because anything restarted. Linux reached the fallback 3.3 s after the
command and the link answered again at 3.9 s.

Then 1024 was commanded on both ends and the link returned to 21 transfers of
1026 bytes each, which is where the board was left — the boot default, so a
reboot comes up matched.

### The deploy failure, which is the part worth reading

The first run of `deploy_x8h7_modules.py` left the board **with nine
zero-byte modules in `/lib/modules/<release>/extra/` and no bridge driver**,
and `insmod` reporting `Invalid parameters` because a zero-byte file is not an
ELF object. The host-side read waited out its full 600 s timeout, because the
board reset and the channel never returned end-of-file.

**The signature was unmistakable once the backups were read.** The set copied
aside seconds BEFORE the install was also nine zero-byte files, digest
`e3b0c44298fc1c14`, which is the digest of nothing. The install had not
truncated anything. That is what delayed allocation leaves behind when a
machine resets: the names reach the journal and the data blocks were never
allocated, so the files exist and are empty.

Staging was then replicated on its own and all nine arrived with matching
digests, which is what ruled the transfer out. The reset itself left no
record — no pstore entry, and this image keeps no persistent journal.

**Two defects in committed code, both of which would fire on anybody.**

- **The relocation glob was `extra.bak-*`**, and the board carried
  `extra.pre0011` — put there by hand before the script existed, holding the
  vendor's 2018 driver, with `modules.dep` resolving every bridge module to
  it. So the index named the vendor's driver while the patched one ran,
  because the boot path `insmod`s `extra/x8h7_drv.ko` by absolute path. Had
  the reset not happened, the index check would have refused once the unload
  and the install were already done, leaving nothing loaded. Now every
  `extra.*` is relocated.
- **The reload used a bare `modprobe`**, dropping `crc_enable=1
  link_hz=25000000`. Those live in a systemd drop-in because `crc_enable` is
  read-only once loaded and the vendor's loader uses `insmod`, which does not
  read `modprobe.d`. A driver loaded without them clocks 1024 where the
  coprocessor is armed for 1026. The arguments are now read out of that
  drop-in rather than repeated, so a reload and a boot cannot differ.

Two checks were added for what the failure showed:

- **A `sync` between the install and the load.** It does not stop the board
  resetting; it stops a reset from taking the installed modules with it,
  including after a reboot, because what is on disk is what boots.
- **A digest comparison of what landed against what was staged.** The script
  counted files, and the count was nine both times — nine empty files satisfy
  it. This is the same lesson as the word list and the dead counter: a check
  that cannot produce a false clean is the only kind worth having.

And one refusal was narrowed: the link-alive check guards the unload, so with
nothing loaded it was asking about a step that would be skipped, and refusing
there blocks the one install that carries no risk — the install that puts a
driver back after there was none.

### Two other things this session established

**The secure-shell host key changes on every boot of this image.** Six
distinct keys had been recorded across one evening and none matched what the
board presented. `sshtrust`'s refusal says a reflash changes the key, which is
true and too narrow: this image regenerates it every boot, so the refusal
fires after every reboot. The board was identified instead through its own
read-only status page on port 8080 — hostname, model, image version and the
coprocessor's firmware version — which needs no credential, and only then was
the stale entry removed.

**Six check errors at boot, all reading a check field of `0000`, and none in
the nine hours after.** They are not an error rate; they are the first
exchanges before the coprocessor has filled a buffer. Patch 0014 counts a
zero check field as invalid for exactly this reason, where before an
all-zero exchange was a legal empty superframe with a plausible header.

### Noted, not fixed

- **`pkt_dump` carries an 8192-byte buffer on the stack**, giving an
  8208-byte frame against the kernel's 2048-byte warning threshold. Confirmed
  against the pre-0014 source, so it predates this work; it is compiled only
  under verbose debug, which this build has on.
- **Cumulative counters are not a length.** `bytes / transfers` on the
  controller spans the driver's whole life, so after a change it reads
  between the two lengths — 1308 when the old was 1026 and the new 2050. Two
  of my own measurements said a proof had failed when the link was correct.
  The figure that means something is the difference across a mark taken after
  the change settles.

### Still open

- The packet-size and clock-rate measurement this was built to enable, now
  unblocked: the length is commandable at runtime and both ends recover from
  disagreeing about it.
- Whatever reset the board during the install. The serial console on
  `ttymxc2` is the instrument that would have answered it, and this is the
  second session that would have paid for it.
- `m7load revert`'s state ordering.

---

## 2026-12-01 — the table, filled in: exchange length by link clock, with check results

**54 points, 51025 exchanges checked, and a result the size axis alone could
not have produced.** The exchange length became commandable at runtime earlier
today, so for the first time both axes move without a flash. `tools/linktable.py`
walks them; `tools/linktable_board.py` does the timing on the board, because
over the network a per-transfer measurement would be network latency.

Lengths are powers of two from the 256-byte fallback to the 65532-byte
ceiling. Clocks are the achievable set: the controller divides a 50 MHz root
by an integer, so only 50/n exists and **there is nothing at all between 25
and 50**. Each request is a little above the rate it means, because the
controller rounds a request down.

### Microseconds per exchange

```
  size         6.25      8.33      10.0      12.5     16.67      25.0      50.0
  256           723       617       562       492       411       328       374
  512          1296      1119      1018      1001      1358      1066         -
  1024         2389      1906      1666      1426      1168       942         -
  2048         4681      3722      3242      2755      2265      1793         -
  4096        10250      8458      7578      6487      5272      3859         -
  8192        18609     14825     12938     11044      9136      7257         -
  16384       40708     33624     30022     25682     20812     15148         -
  32768       77164     65757     58966     58003     80975     62417         -
  65532      162387    134154    119416    102425     82970     60321         -
```

### Wire megabytes a second, every byte the controller clocked

```
  size         6.25      8.33      10.0      12.5     16.67      25.0      50.0
  256         0.357     0.418     0.459     0.525     0.628     0.787       bad
  512         0.397     0.459     0.505     0.513     0.378     0.482         -
  1024        0.429     0.538     0.616     0.719     0.878     1.089         -
  2048        0.438     0.551     0.632     0.744     0.905     1.143         -
  4096        0.400     0.485     0.541     0.632     0.777     1.062         -
  8192        0.440     0.553     0.633     0.742     0.897     1.129         -
  16384       0.403     0.487     0.546     0.638     0.787     1.082         -
  32768       0.425     0.498     0.556     0.565     0.405     0.525         -
  65532       0.404     0.488     0.549     0.640     0.790     1.086         -
```

### Check errors out of exchanges checked

```
  size           6.25        8.33        10.0        12.5       16.67        25.0        50.0
  256          0/2701      0/3198      0/3528      0/4020      0/4777      0/5936     655/655
  512          0/1535      0/1775      0/1929      0/1982      0/1457      0/1850           -
  1024          0/833      0/1042      0/1198      0/1397      0/1683      0/2128           -
  2048          0/426       0/535       0/614       0/723       0/877      0/1109           -
  4096          0/195       0/235       0/263       0/307       0/378       0/516           -
  8192          0/107       0/134       0/154       0/181       0/218       0/275           -
  16384          0/49        0/59        0/66        0/77        0/96       0/131           -
  32768          0/25        0/30        0/33        0/34        0/24        0/32           -
  65532          0/24        0/24        0/24        0/24        0/24        0/33           -
```

**Zero check errors in every cell up to 25 MHz, at every length including the
ceiling.** 51025 exchanges. The check field spans the whole exchange and has
been seen to fire, so this is a clean link rather than an unexamined one.

**50 MHz fails at every length**, and fails differently at the two ends. At
256 bytes every exchange completes and every one is corrupt - 655 of 655 - and
the engine rate still reads 0.690 megabytes a second, which is what a
throughput figure without an error count beside it is worth. At every larger
length no transfer completes at all, so there is nothing to report and the
cell is blank.

### The frame is not a lever, now measured across the whole range

The previous entry on this settled it between 1024 and 4096 and said the size
axis could not be swept. It can now, and the conclusion holds to the ceiling:
at 25 MHz the wire rate is **1.089 at 1024, 1.143 at 2048, 1.062 at 4096,
1.129 at 8192, 1.082 at 16384 and 1.086 at 65532**. A sixty-four-fold increase
in frame size moves the rate by under 5%, and 1024 already reaches 96% of the
best figure in the table.

**256 is the only length that is clearly worse** - 0.787 against 1.143 - which
is the one thing the old 256-to-1024 move did buy.

### What two axes buy, and it is the open question in docs/NEXT.md

At one length, time against one-over-clock is a straight line:

    microseconds = A + N / f

`N` is the number of bit-times the controller actually spends and `A` is
everything that does not depend on the clock. **One axis cannot separate
them**, which is why every earlier figure here reported a single lump and
called it overhead.

Three lengths - 1024, 2048 and 8192 - are described by that line to within 1%
of their own fastest time, and those are the three the summary rests on:

| length | bit-times spent | the frame's own bits | ratio | clock-free |
|---|---|---|---|---|
| 1024 | 12246 | 8208 | 1.492 | 444.7 us, 0.434 a byte |
| 2048 | 24392 | 16400 | 1.487 | 809.2 us, 0.395 a byte |
| 8192 | 95727 | 65552 | 1.460 | 3404.3 us, 0.416 a byte |

So the controller spends about **1.48 bit-times for every bit the frame
contains**, and the clock-free cost is **0.416 microseconds a byte with no
measurable constant** - the fitted intercept across the three is -9.9
microseconds, which is zero inside the noise rather than a negative cost.

At 25 MHz, per byte:

| | |
|---|---|
| the frame's own bits on the wire | 0.320 us |
| clock-dependent, measured | 0.474 us |
| **of which dead clock time** | **0.154 us** |
| clock-free work on this side | 0.416 us |
| total | 0.890 us, so 1.124 MB/s |

Measured at 25 MHz: 1.089, 1.143 and 1.129. The prediction lands inside the
measurements, which is the check on the decomposition.

**This revises the standing claim.** `docs/NEXT.md` carried about 0.60
microseconds a byte as unexplained and "roughly twice the wire cost at 25
MHz", which was right in magnitude and undifferentiated. It splits: **0.154 of
it is clock-proportional and 0.416 is not.** Three quarters of the cost will
not move for any clock change, and the quarter that would is dead clock time
rather than work.

**The clock asked for is the clock that ran, and that matters to the above.**
The root clock reads 50 MHz in `clk_summary`, and every rate requested here
sits at or just above a 50/n value, so the controller's divider lands on it
exactly. The alternative reading - that the clock is two thirds of what was
asked and there is no dead time - is ruled out by the achievable set rather
than by a register: a uniform 1.48 factor across seven requests would need
each achieved rate to be that request over 1.48, and those values (4.26, 5.68,
6.76, 8.45, 11.28, 16.89) are not 50/n. Divider rounding produces errors that
differ per request; the measured factor does not differ.

**The register that would have settled it directly is unreadable on this
kernel.** `tools/ecspi_divider_board.py` fails with `[Errno 14] Bad address`
reading 0x30840000, because this build has `CONFIG_STRICT_DEVMEM=y`. That tool
has therefore never run on this image, and its header's own warning - that a
throughput figure is equally consistent with a slow clock running
continuously and a fast one idling - is exactly the ambiguity it could not be
used to resolve. The arithmetic above is what resolved it instead.

### The payload cap, which decides what length to actually use

The byte pipe clamps one write to 1024 bytes - `X8H7_UI_DATA_MAX` in
`x8h7_ui.c` - whatever the exchange length, and the driver packs a subframe
only while `frame + 4 + size < exchange - 4`, so a write may carry at most
`exchange - 9`. Payload a second through that channel:

```
  size         6.25      8.33      10.0      12.5     16.67      25.0
  256         0.344     0.401     0.440     0.502     0.600     0.754
  1024        0.424     0.532     0.609     0.711     0.866     1.077
  2048        0.218     0.275     0.316     0.370     0.452     0.570
```

**1024 is the optimum for this channel and every larger exchange is strictly
worse**, because the payload stops growing at 1024 while the wire time keeps
growing. At 2048 half the wire is padding; at 65532, 98% of it is. The
link's wire rate is flat across those lengths, so nothing is gained to offset
it.

That is a property of this channel rather than of the link. A path that could
fill a long exchange would see the flat wire rate instead. Nothing in the tree
has one today.

### A write that is too large is dropped where nobody can see it

Found by making the mistake. `x8h7_ui_write` passes the buffer to
`x8h7_pkt_send_sync` and returns the count it accepted without consulting the
result, so a write exceeding what the exchange can carry is discarded inside
the driver, **the write reports success, and no exchange happens**. The first
run of the sweep asked for 1024 bytes at a 256-byte exchange and reported "no
transfers", which is true and says nothing about why.

### Two reproducible anomalies, cause not established

**512 and 32768 are not monotonic in clock, and both are worst at 16.67 MHz.**
512 runs 1001 microseconds at 12.5 and 1358 at 16.67, and 32768 runs 58003 at
12.5 and 80975 at 16.67. The 512 row reproduced across two runs to within 0.4
microseconds, so it is not sampling noise; 32768 has only 24 to 34 transfers
a point and is weaker evidence. A straight line through either misses by 24%
and 27%, so both are left out of the decomposition and named here instead.

**And three more lengths carry systematic curvature rather than one bad
point**: at 4096, 16384 and 65532 the middle clocks all sit above the line
through the ends, missing by 8%. So the two-term model describes some lengths
within 1% and others not, and the split above is approximate - good enough to
separate 0.154 from 0.416, not good enough to carry a third digit.

### Noted

- **The driver's own transfer timer did not move during any of this.**
  `t_trx_n` showed a zero delta at every point, so the timing here is
  wall-clock across the writing thread. The counters are 0444 and cumulative;
  why they stayed still on this path is not established, and it means the
  driver's own view of a transfer was unavailable as a cross-check.
- Each write produced **exactly one transfer** and exactly `length + 2` bytes
  at every point, checked rather than assumed, which is what rules out the
  factor above being extra transfers.
- The sweep leaves both ends at 1024, the boot default.

### Still open

- Why the dead clock time is 32%. Eight bits a word with no burst override is
  what the driver asks for; whether the gap is per word, per burst or
  somewhere else needs the register this kernel will not read, or a scope.
- What makes 512 and 32768 behave differently from their neighbors.
- The 0.416 microseconds a byte on this side. It is now known to be
  clock-free, which rules out the wire and narrows it to work in the driver or
  the mapping - and the cache-maintenance explanation was already ruled out by
  two orders of magnitude.

---

## 2026-12-01 — processor load on both cores, and the coprocessor turns out to be the binding constraint

**The two cores are nowhere near each other.** Across the whole table Linux
uses between 0.8% and 23% of one of its four Cortex-A53 cores, while the
coprocessor's exchange thread is at 99% for most of it. The link does not run
at the rate the wire can carry; it runs at the rate the Cortex-M7 can service,
and above that rate the coprocessor **discards most of what arrives**.

Measured with `tools/linktable.py`, which now samples both sides per point.
The coprocessor's own counters are read from the board, immediately either
side of the timed run, with a request frame the host builds and passes down as
hex - so the window they are differenced over is the window the traffic ran
in.

**The coprocessor needed a flash for this.** It had no load instrumentation
and no build option was used to add it: `x8h7_slave.c` now accumulates cycles
inside the completion interrupt and across the thread's service of a
completed exchange, and `wire` reports both as microseconds alongside
`uptime_ms` and `cpu_hz`. Totals rather than a percentage, because this side
cannot know which window the reader cares about.

**That core's cycle clock reads 64 MHz**, which is the figure these
percentages are against. This board runs no phase-locked loop, so the
coprocessor is not at the part's maximum.

### Linux, percent of ONE Cortex-A53 core

```
  size         6.25      8.33      10.0      12.5     16.67      25.0      50.0
  256          10.7      12.4      13.6      15.4      18.4      23.2      20.8
  512           6.5       7.4       8.2       8.3       6.2       7.9         -
  1024          4.7       5.7       6.5       7.5       8.6       9.8         -
  2048          2.8       3.5       4.0       4.7       5.4       6.1         -
  4096          1.5       1.8       2.1       2.4       2.9       4.0         -
  8192          1.4       1.7       1.8       2.1       2.5       3.2         -
  16384         1.0       1.2       1.4       1.5       1.9       2.5         -
  32768         1.0       1.1       1.2       1.2       0.9       1.1         -
  65532         0.8       1.0       1.1       1.3       1.6       2.2         -
```

Falls with length and rises with clock, both for the same reason: the cost is
charged per exchange, so it tracks exchanges a second. The worst case in the
table is a quarter of one core out of four. **Linux has headroom everywhere.**

This is the writing thread's own processor time at nanosecond resolution. The
transfer is synchronous in that thread, so its time is the link's cost, and
the wait while the controller's direct memory access runs is sleep rather than
work - correctly absent.

### The coprocessor's exchange thread, percent of its core

```
  size         6.25      8.33      10.0      12.5     16.67      25.0      50.0
  256             -      90.4      87.9      97.0      97.6      98.7         -
  512          99.4      99.7      99.6      99.7      99.4      99.5         -
  1024         99.5      99.6      99.7      99.9      99.7      99.8         -
  2048         99.2      99.4      99.3      99.5      99.6      99.6         -
  4096         99.2      57.2      90.7      99.4      99.6      99.8         -
  8192         75.5      69.3      99.0      58.4      99.2      99.5         -
  16384        76.3      18.3      28.7      91.2      98.7      98.9         -
  32768        36.7      75.4      87.9      98.2      22.4      36.8         -
  65532        35.1       8.5      13.2      40.4      61.0      86.3         -
```

### Its completion interrupt alone, percent of its core

```
  size         6.25      8.33      10.0      12.5     16.67      25.0      50.0
  256             -       4.6       5.0       5.7       6.8       8.6         -
  512           2.0       2.4       2.6       2.7       2.0       2.5         -
  1024          1.1       1.4       1.6       1.9       2.3       2.8         -
  2048          0.6       0.7       0.8       1.0       1.2       1.5         -
  4096          0.3       0.4       0.5       0.4       0.5       0.7         -
  8192          0.2       0.3       0.2       0.3       0.3       0.4         -
  16384         0.1       0.1       0.1       0.2       0.1       0.2         -
  32768         0.1       0.1       0.1       0.0       0.0       0.1         -
  65532         0.0       0.0       0.0       0.0       0.0       0.1         -
```

**The interrupt is 26 to 35 microseconds per exchange whatever the length**, so
as a percentage it falls away as the exchange grows. It is the one figure here
that is clock-independent and length-independent, which is what a fixed
per-exchange cost looks like. The two figures are not added: both are elapsed
time, so an interrupt that preempts the thread is already inside the thread's
own measurement. Summing them produced 101.8% once, which is how the double
count announced itself.

### And the column that decides what the rates mean: percent dropped

```
  size         6.25      8.33      10.0      12.5     16.67      25.0      50.0
  256             -        21        40        55        60        55         -
  512            77        83        84        86        68        76         -
  1024           68        82        74        90        87        81         -
  2048           67        88        69        55        88        74         -
  4096           50         0         0        60        71        76         -
  8192            0         0        61         0        47        31         -
  16384           0         0         0         0        23        40         -
  32768           0         0         0        20         0         0         -
  65532           0         0         0         0         0         0         -
```

`rx_dropped` counts an exchange that completed while the previous one was
still unserviced: its receive buffer is overwritten before anything reads it.
**The bytes were clocked and nothing received them.**

So the throughput table in the entry above measures what the wire carries, and
at 512 through 2048 only a fifth to a third of it is delivered. **65532 is the
only length that drops nothing at any clock**, and 32768 nearly so - because
there the exchange period is long enough that the thread finishes in time.

**The two conclusions pull in opposite directions and both are real.** For
delivered payload 1024 still wins by an order of magnitude: about 19% of
1.077 megabytes a second is 0.205, against 0.017 at 65532, where the byte
pipe's 1024-byte write cap leaves 98% of the wire as padding. For delivering
*every* exchange, only the longest lengths qualify.

**The remedy is already wired and unused.** `README.md` records that the
flow-control line is claimed by the driver at probe and never used, and that
"a protocol here cannot rely on the coprocessor applying back pressure". This
is the measurement of what that costs: at 1024 bytes and 25 MHz, four
exchanges in five are clocked into a buffer nobody reads.

### What the thread is doing with that time is NOT established

Where the thread is not saturated the per-exchange cost works out near **0.86
microseconds a byte**, and at 1024 bytes that is 881 microseconds against a
933-microsecond exchange at 25 MHz - which is why it saturates there. But the
measured per-iteration time tracks the exchange period closely wherever drops
occur, and a fixed amount of work should not scale with the clock. Either the
thread is waiting on something inside its service path, or its work is being
stretched by contention with the active transfer: the buffers are `__nocache`,
so every access the thread makes goes to memory while the controller's direct
memory access is reading and writing the same region. That is a hypothesis
with a clear falsifier - time `build_into` on its own - and it needs another
flash, so it is written down rather than acted on.

**A first attempt blamed the wrong thing and is recorded because the
correction is the useful part.** The traffic payload was a counting pattern,
which contains no frame preamble, so the far end's framer shifted one byte and
retried for every byte of every exchange. That looked like an obvious
explanation for a 13-millisecond service time. Replacing it with a well-formed
frame of a type the far end counts as unknown changed the figures by under a
percent, so the framer was not the cost. The sweep now sends the well-formed
frame regardless, because feeding a protocol noise is not a measurement of
carrying it.

### Reproducible cells that do not fit

`16384` at 8.33 MHz reads 18.3%, `65532` at 8.33 reads 8.5%, `32768` at 16.67
reads 22.4%, and `4096` at 8.33 reads 57.2% where its neighbors are at 99%.
These reproduced across four runs with windows from 1.5 to 12 seconds, so they
are not sampling noise, and they sit beside the timing anomalies already
recorded at 512 and 32768. Something couples the exchange rate to the service
rate at particular combinations and it is not understood.

### A power of two is not required, and this was checked rather than assumed

The sweep used powers of two as a convenient ladder. Both validators were then
read - `n & 3u` in the driver and in `x8h7x_set_exchange` - and both say the
only shape constraint is **a multiple of four from 256 to 65532**. Checked
against the hardware, 9 of 9 cases as expected:

| commanded | result |
|---|---|
| 1500, 1300, 3000, 260 | accepted, armed, and read back on both ends |
| 65532 | accepted - the ceiling is not a power of two either |
| 1023, 1026 | refused by both ends, not a multiple of four |
| 252 | refused, below the fallback, so there would be nowhere to retreat |
| 65536 | refused, past the ceiling and past a 16-bit length |

### Still open

- What the coprocessor's thread spends 0.86 microseconds a byte on, and why
  the figure tracks the exchange period.
- The flow-control line, which is the mechanism that would stop the drops.
- The cells that do not fit the pattern.

---

## 2026-12-01 — the drops are a design fault, not a property of the link, and the odd speeds are not the coprocessor

**A checked transport that silently discards good frames is incoherent, and
that is what this one does.** The check field and the drop counter describe
different things and only one of them is honest:

| counter | what happened | does the sender learn? |
|---|---|---|
| `check_errors` | the exchange arrived corrupted; the payload was not parsed | the exchange is counted and the request is reissued. Detected, and handled |
| `rx_dropped` | the exchange arrived **intact and passed its check**, and was then thrown away because the thread was still busy with the previous one | **no.** Nothing tells the application processor, which goes on clocking |
| `overruns` | the coprocessor had nothing new to send, so the **same buffer was re-armed** | no, and see the race below |

So the check field proves the bytes crossed the wire correctly and says
nothing about whether anything read them. At a 1024-byte exchange and 25 MHz,
four exchanges in five were clocked, checked, and dropped.

### The receive buffer is re-armed under the reader, and a passing check does not cover it

Established from the code, not measured. The interrupt captures
`finished_buf = xchg.active` and hands that index to the thread as
`completed_buf`. `x8h7x_exchange_done` flips `active` **only when the thread
has a newly built outgoing buffer ready**; with nothing new to send it counts
an overrun and leaves `active` alone. `arm_active` then sets
`arm->buf = x->active`, so the interrupt arms *the same index it just handed
up*, and the thread goes on to parse `rx_buf[done]` at
`x8h7_slave.c:1108` and `:1170` while the controller's direct memory access
writes into it.

`overruns` was **58140 of 92135** exchanges, so this is the common case rather
than a corner. And the check field cannot see it: the field was verified
against the contents at completion, and the contents change afterwards. A
torn superframe can therefore be parsed with a passing check and its
subframes handed to peripherals.

**That is the concrete sense in which the check field and the drops run
counter to each other**, and it is a correctness defect rather than a
performance one.

### Why the coprocessor is consumed: it is the payload, not the exchange

The exchange length and the clock were held fixed - 1024 bytes, 25 MHz, so
the wire time and everything proportional to the exchange are constant - and
only the subframe inside it was varied:

| payload bytes | coprocessor us per exchange | exchange period | dropped |
|---:|---:|---:|---:|
| 8 | 251 | 937 | 0% |
| 32 | 272 | 931 | 0% |
| 128 | 791 | 933 | 0% |
| 256 | 924 | 933 | 33% |
| 512 | 929 | 934 | 65% |
| 1015 | 934 | 936 | 81% |

**The drops begin exactly where the parse cost reaches the exchange period**
and not before. Below 128 bytes of payload the coprocessor keeps up and
nothing is dropped; at 256 it is at the limit; past that the measured cost is
pinned to the period because it cannot exceed it, and the surplus becomes
drops. This is the whole of the drop mechanism: the wire delivers faster than
the parse, and nothing applies back pressure.

It also settles what the cost is **not**. It is not the exchange length, not
the builder's clear of the unused region, and not the wire - all three were
constant across that table.

### What the parse spends it on

`linkf_rx_feed` in `shared/linkframe.c` is byte-at-a-time: for each received
byte it appends to the holding buffer and then calls `parse_front`, which
re-reads the preamble and length from the front. On each complete frame
`linkf_crc16_update` runs, and it is **bit-serial - eight iterations and a
branch per byte** - and then `consume` does a `memmove` of everything behind
the frame it removed. Three costs, each proportional to payload bytes or to
frames, on a core whose cycle clock reads **64 MHz**.

The jump from 32 to 128 payload bytes is 519 microseconds for 96 bytes, and
the filler frame is 30 bytes, so the step is about 173 microseconds for each
additional complete frame delivered - roughly 11000 cycles to receive a
30-byte frame whose type the far end does not even implement.

### The odd transfer speeds are NOT the coprocessor

Tested rather than assumed, because the two findings looked related. The same
clocks were swept twice at 512 bytes and at 32768, once with a payload that
saturates the coprocessor and once with 24 bytes, which leaves it idle:

```
  512 bytes, saturating          512 bytes, with headroom
  12.50 MHz   999.6 us  86% drop   12.50 MHz   998.8 us  0% drop
  16.70 MHz  1346.3 us  69% drop   16.70 MHz  1353.1 us  0% drop
```

The coprocessor's own per-exchange cost fell from 996 to 823 microseconds and
its drops went to zero, and **the transfer time did not move**. Same at
32768: 80815 microseconds saturating, 80689 with headroom. So the anomaly is
on the application processor's side.

**And it is inside `spi_sync`.** The driver already times that call. At 512
bytes:

| requested clock | spi_sync | wall | outside spi_sync | wire time |
|---|---|---|---|---|
| 10.00 MHz | 993.9 us | 1016.3 | 22.4 | 411 us |
| 12.50 MHz | 978.3 us | 1000.6 | 22.3 | 329 us |
| 16.70 MHz | **1331.8 us** | 1354.3 | 22.4 | 246 us |
| 25.00 MHz | 1043.0 us | 1065.6 | 22.6 | 164 us |

Our driver contributes a flat 22 microseconds outside the call. Everything
else, including the non-monotonic part, is inside the controller driver or its
direct memory access. For comparison the same measurement at 1024 bytes is
well behaved - 1630.8, 1391.9, 1125.8, 899.3 microseconds - with a flat 32
microseconds outside. **A 514-byte transfer costs more than a 1026-byte one**
at 25 MHz, which is the shape of a size-dependent fault in that path rather
than anything about this protocol.

Not diagnosed further. It would mean reading this kernel's `spi-imx` DMA path,
and the earlier guess at a one-jiffy wait does not survive the 1024-byte row
running at 899 microseconds, under a millisecond.

### What would fix the drops, in the order the evidence supports

- **Arm the other buffer always.** One line in `x8h7x_exchange_done`: flip
  `active` whether or not a new outgoing buffer is ready, and re-send the
  previous contents from the other set. That removes the race outright and
  turns an overrun back into an honest drop. It is the correctness half and it
  costs nothing.
- **Use the flow-control line.** It is wired, claimed by the driver at probe
  under a comment calling itself an example, and never read. It is the only
  mechanism that stops the application processor clocking data the
  coprocessor cannot take, which is what a checked transport needs in order
  for "no errors" to mean "nothing lost".
- **Make the parse cheaper**, which is where the headroom is. A table-driven
  check would remove eight iterations a byte; feeding the framer a buffer
  rather than a byte at a time would remove a parse attempt per byte; a ring
  buffer would remove the `memmove` per frame. The measurement says the
  budget at 1024 bytes and 25 MHz is 933 microseconds and the parse wants 934.
- **The coprocessor is running at 64 MHz.** `cpu_hz` reads 64000000, and this
  board runs no phase-locked loop, where the part allows 480. If that is a
  board configuration rather than a hardware limit it is the largest single
  lever on every number above, and it is worth settling before optimizing the
  parse.

### Still open

- The `spi_sync` size anomaly, which is in the controller driver's path.
- Whether the coprocessor's clock can be raised on this board.
- Nothing above changes the wire rates already recorded; it changes what
  fraction of them is delivered.

---

## 2026-12-01 — the two check values, which are at different layers and only one is hardware

**Correcting a conflation in the entry above.** It said the check field costs
the coprocessor nothing because the peripheral has the register, and then
attributed the coprocessor's per-byte cost to a bit-serial check. Both are
true and they are **different check values at different layers**, which the
text did not say.

### Layer one: the exchange check field

What `crc_enable`, `check_field`, `check_errors` and `check_dropped` all
refer to. It covers **the whole exchange** - every byte of `exchange_bytes`.

| | transmit | receive |
|---|---|---|
| coprocessor | **hardware** | **hardware** |
| application processor | software, table driven | software, table driven |

**BOTH DIRECTIONS ARE HARDWARE ON THE COPROCESSOR**, which is worth saying
outright because the entry above left it to be inferred and the inference went
the other way. `LL_SPI_EnableCRC` turns on both engines, which is why the two
initial patterns are set separately. On receive the peripheral computes over
the `TSIZE` frames as they shift in and compares against the two bytes the
controller clocks after them; a mismatch raises `CRCERR`, and that flag is the
receive check. The coprocessor runs no software check over an exchange in
either direction.

**And it has been seen to fire.** During the dropped-command proof the
coprocessor's own `check_errors` went from 0 to **182** while it was being
clocked at a length it had not armed. The hardware receive check caught every
one and the thread delivered none of them.

On the coprocessor, `configure_peripheral` writes it once while the
peripheral is disabled, which is the only time the enable bit may move:

```c
LL_SPI_SetCRCWidth(spi, LL_SPI_CRC_16BIT);
LL_SPI_SetCRCPolynomial(spi, X8H7_CHECK_POLY_REG);
LL_SPI_SetTxCRCInitPattern(spi, LL_SPI_TXCRCINIT_ALL_ONES_PATTERN);
LL_SPI_SetRxCRCInitPattern(spi, LL_SPI_RXCRCINIT_ALL_ONES_PATTERN);
LL_SPI_EnableCRC(spi);
```

The unit computes as the bits go past, so **this core spends nothing per
byte**. The two bytes ride on the wire after the payload and are deliberately
NOT counted in the transfer size, so the engines stay programmed for the
payload alone. Verification is one flag read in the completion handler,
`LL_SPI_IsActiveFlag_CRCERR`, taken before anything else is decided about the
exchange because the next transfer can start inside that handler.

`X8H7_CHECK_POLY_REG` is `0x1021 | (1 << 16)` - the leading term written out,
which is the part's requirement rather than the format's. Passing the bare
polynomial is what made it append `0x0E73` where the other end computed
`0x3223`, and `tools/crcsweep.py` found no standard check producing that
value over 12544 combinations.

On the application processor there is no check unit in the controller, so
driver patch 0009 computes the same value in software - and it is already
**table driven**: a 256-entry table built at attach and validated at init
against a bit-serial reference (`x8h7_crc16_ref`), so the table cannot be
wrong without the module saying so. It runs twice per transfer, once to
append over the transmit buffer and once to verify over the receive buffer.
Measured cost about **45 microseconds a transfer**, roughly 4%, of which
1 microsecond is the two extra bytes on the wire.

### Layer two: the link frame check value

A different thing entirely, inside the payload. The application framing that
rides in the `0x0A` byte pipe is

```
A5 5A | type | len | payload | CRC16
```

and that check value is `linkf_crc16` in `shared/linkframe.c`. **Software on
both sides, and bit-serial on both** - eight iterations and a branch per
byte. This is the one in the coprocessor's hot receive path and the one the
cost belongs to.

**So the two sides have made opposite choices about the same arithmetic.**
The application processor's layer-one check is table driven; the
coprocessor's layer-two check is bit-serial, on a core at a seventh of the
clock. The remedy on the coprocessor is the one the driver already took: a
256-entry table costs 512 bytes of memory and removes seven of every eight
iterations.

### What each layer does and does not protect

- **Layer one covers the wire.** It is verified against the buffer contents at
  the instant the transfer completed. It cannot cover what happens to that
  buffer afterwards, which is why the overrun race recorded above can deliver
  a torn superframe with a passing check.
- **Layer two covers a frame end to end** through the pipe, so it would catch
  the torn case - for traffic that uses the framing. Subframes delivered to
  the bridged peripherals do not, and they have no check of their own.

### Also corrected: a claim in the board definition

`arduino_portenta_x8_stm32h747xx_m7.dts` justified running this core from the
internal oscillator at 64 MHz with: "the link to the application processor is
a slave interface clocked by the other chip and served by direct memory
access, so the core clock does not gate it."

**The measurement overturns it.** The data path is as described and the core
clock gates the link anyway, because what the core does between transfers is
parse what arrived, and at 64 MHz that costs more than an exchange takes. The
sentence is struck in place with the measurement beside it, and moving to the
external crystal is reclassified from a tidy-up to the largest single lever on
the delivered rate.

### Cache was ruled out before being blamed

A uniform memory-access penalty would have explained the gap between the
framer's visible work and the 173 microseconds a delivered frame costs, so it
was checked rather than assumed: the resolved configuration has
`CONFIG_DCACHE=y`, `CONFIG_ICACHE=y` and `CONFIG_CACHE_MANAGEMENT=y`, with
`CONFIG_NOCACHE_MEMORY=y` carving out only the exchange buffers. Caches are
on. **The gap is still unaccounted for**: the framer's own work - a parse
attempt per byte, 208 bit-iterations of check value for a 26-byte frame
body, and one `memmove` per frame consumed - comes to roughly 2000 cycles,
against about 11000 measured.

`CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC` reads 64000000, and the coprocessor's
`uptime_ms` was checked against real time independently - 8452 milliseconds
across an 8.0 second host wait plus two verb round trips - so the microsecond
conversions these figures rest on are sound.

---

## 2026-12-01 — the coprocessor at 480 MHz, and the drops are gone

**The core now runs at its rated speed from the internal oscillator, and
every drop in the table went to zero.** The throughput did not move at all,
which was the expectation going in.

### What changed

One device tree node. The loop was disabled and the core ran from the
internal oscillator directly:

```
internal oscillator  64 MHz
  / div-m 8        =  8 MHz   reference
  * mul-n 120      = 960 MHz  loop output
  / div-p 2        = 480 MHz  system clock
```

**The crystal was never the point - the frequency was.** The earlier choice
avoided the loop because this board's crystal is unverified, and feeding the
loop from the internal oscillator skips that question entirely while still
reaching the rated speed. Every divisor was checked against this part and
this driver rather than copied: the reference must be 2 to 16 MHz and 8 is
mid-band, the loop output must be 192 to 960 MHz and 960 is the top of it,
and `clock_stm32_ll_h7.c` carries ceilings of 480 MHz system, 240 MHz bus and
140 MHz peripheral bus. The prescalers in the common file were **already** the
values this speed wants - they had been dividing 64 MHz down to 32 and 16.

**8 rather than the 4 usually quoted.** `div-m = 4` gives a 16 MHz reference,
which sits exactly on the documented maximum, and the internal oscillator's
own tolerance of about a percent would carry it outside. 8 MHz costs nothing
and leaves the margin.

### Proved at the new speed, two ways

`cpu_hz` reads **480000000**, which is what the build configured, so on its
own it proves only that the configuration took. The measurement that proves
the hardware followed is timekeeping: the coprocessor's `uptime_ms` advanced
**8448 ms** across an 8.0 second host wait plus two verb round trips, against
8452 ms measured the same way at 64 MHz. Had the core still been at 64 while
Zephyr believed 480, uptime would have advanced about 1126 ms.

### The drops, before and after

Percent of completed exchanges the coprocessor dropped unserviced:

```
                 at 64 MHz                          at 480 MHz
  size     6.25  8.33  10.0  12.5 16.67  25.0    6.25  8.33  10.0  12.5 16.67  25.0
  256         -    21    40    55    60    55       -     0     0     0     0     0
  512        77    83    84    86    68    76       0     0     0     0     0     0
  1024       68    82    74    90    87    81       0     0     0     0     0     0
  2048       67    88    69    55    88    74       0     0     0     0     0     0
```

**Zero in every cell.** And the payload sweep at a fixed 1024-byte exchange
and 25 MHz, which is where the crossover was measured, no longer has one:

| payload | 64 MHz cost | dropped | 480 MHz cost | dropped |
|---:|---:|---:|---:|---:|
| 8 | 251 us | 0% | 13 us | 0% |
| 128 | 791 us | 0% | 28 us | 0% |
| 256 | 924 us | 33% | 49 us | 0% |
| 512 | 929 us | 65% | 94 us | 0% |
| 1015 | 934 us | 81% | 248 us | 0% |

Against a 934-microsecond exchange, 248 microseconds is 27% of the core with
3.8 times the headroom. The completion interrupt went from 26 to 35
microseconds an exchange down to **4.8**.

**The improvement is larger than the clock ratio and that is not explained.**
480/64 is 7.5, and the unsaturated points moved by 19 times at 8 payload
bytes and 28 at 128. The bus clock rose by the same 7.5 and the flash wait
states and cache behavior changed with it, so there is more than one
contribution; no attempt is made here to apportion them.

### What did NOT change, and three of them matter

- **The transfer times are identical.** 256 bytes runs 723, 618, 561, 491,
  411 and 327 microseconds across the clocks, against 723, 617, 562, 492, 411
  and 328 before. The wire rate is untouched, so **this bought no
  throughput** - it bought headroom and the removal of the drops. That was
  the expectation going in rather than a disappointment.
- **The 512-byte anomaly is still exactly there**: 1357 microseconds at
  16.67 MHz against 1358 before. Independent confirmation that it is on the
  application processor's side, which the headroom test had already shown.
- **50 MHz still fails at every length**, with 256 bytes completing and every
  check failing. A seven-fold increase in the coprocessor's compute changed
  nothing there, which is strong evidence that column is not a compute limit.
  It leaves the kernel clock as the candidate: that peripheral's kernel clock
  is `per_ck` from the internal oscillator and is **still 64 MHz**, so the
  ratio against a 50 MHz incoming clock is 1.3 where 25 MHz gives 2.6. The
  loop could now supply a faster one, and the exact ratio this part needs is
  in the reference manual and has not been read here.

### A flash that exercised the fallback without being asked to

The gate failed on the first attempt and the reason is worth keeping. A
measurement script earlier in the session had left the application processor
at 512 bytes and not restored it. Flashing reset the coprocessor to its
1024-byte boot default, so the two ends came up mismatched - and the log
shows exactly what the design says should happen:

```
x8h7: exchange check field 0000 does not match 8EC9 computed over 512 bytes,
      discarded (6205 bad of 381002)
x8h7: 8 exchanges carried nothing valid at 512 bytes, falling back to 256
```

Both ends independently reached 256, the check field then passed on every
exchange, and the gate passed on the next attempt with nothing reset. The
two-direction proof was run deliberately earlier in the day; this is the same
mechanism recovering a mismatch nobody intended, which is the case it exists
for.

**The lesson for the tooling, not the firmware:** a script that changes the
exchange length has to put it back, and `trxtime.py` did not. The committed
sweep does.

### Still open

- The `spi_sync` size anomaly, unchanged and still in the controller driver.
- Whether the peripheral's kernel clock is what limits 50 MHz.
- The framer's cost is now 27% of a core rather than 100%, so making it
  table driven is a tidy-up rather than a necessity - but the check value
  should become optional anyway, which is the next piece of work.

---

## 2026-12-01 — the frame checksum from a table, and the receive path is now a tenth of a core

**The coprocessor's received-frame path costs 94 microseconds an exchange
where it cost 934 this morning.** The clock change took it to 248; the table
took it to 94. At a 1024-byte exchange and 25 MHz that is **10.1% of the
core**, against a path that was saturated and dropping four exchanges in five.

### What changed

`linkf_crc16_update` in `shared/linkframe.c` computed the checksum a bit at a
time - eight iterations and a branch per byte. It now indexes a 256-entry
table, one lookup per byte. The values are unchanged: same polynomial 0x1021,
same initial value, same published check value 0x29B1 over "123456789".

**The table is in flash, not built into memory at startup.** Flash went from
30032 to 30820 bytes, 2.94% of the part; **memory did not move at all**,
staying at 284100 bytes. That also removes a whole class of problem: there is
no initialization call, so no user can reach the checksum before the table is
ready, and no two threads can race to build it.

**The bit-serial version is kept as `linkf_crc16_bitwise` and exported.** It
is the definition; the table is an optimization of exactly it. Keeping it is
what makes the table checkable rather than 256 numbers nobody can read.

### Four controls, and one of them was watched failing

| | |
|---|---|
| `linkf_selftest` | rebuilds **all 256 entries** from `linkf_crc16_bitwise` and compares, then checks the two agree over a 64-byte run and from a seed that is not the initial value - because a table can be right entry by entry and still be indexed wrongly, which is a different mistake |
| `tools/crctable.py --check` | derives the table from the polynomial and compares it against the committed C, so a bad table cannot be committed and left for the next person's selftest. All 256 match |
| `tools/crctable.py --selftest` | the published vector both ways, agreement over a run, a non-initial seed, and a planted wrong entry that must be caught. 5 of 5 |
| the host build | zero warnings under `-Werror -Wconversion`, and the two implementations agree over **1048576 bytes** |

**And the selftest was proved to fire.** One digit of entry 1 was changed from
0x1021 to 0x1022 in a copy of the source - never the repository - and the
selftest refused it by name: `the table disagrees with the polynomial`. A
comparison that has never been seen to fail is not evidence.

The two checks are the same assertion from inside and outside the build, and
neither can produce a false clean, because both **derive** the table from the
polynomial rather than comparing it against another copy of itself.

### Measured

On the host, over a megabyte: **2.3 ms from the table against 9.4 ms a bit at
a time, 4.1 times**. On the coprocessor at 480 MHz, with the exchange held at
1024 bytes and the clock at 25 MHz, varying only the payload:

| payload | bit at a time | from the table | ratio |
|---:|---:|---:|---:|
| 8 | 13 us | 9 us | 1.4 |
| 128 | 28 us | 17 us | 1.6 |
| 256 | 49 us | 27 us | 1.8 |
| 512 | 94 us | 51 us | 1.8 |
| 1015 | 248 us | 94 us | 2.6 |

The ratio grows with the payload, which is the expected shape: the checksum
is the payload-proportional part and the rest of the per-exchange cost is
not. Per byte of payload the path went from 0.244 to **0.093 microseconds**.

**The cost is now identical at every clock**, which is what work rather than
wire should look like:

```
  coprocessor microseconds per exchange serviced
  size         6.25      8.33      10.0      12.5     16.67      25.0
  256            22        22        22        22        22        22
  1024           94        94        94        94        94        94
  2048          101       101       101       101       101       101
```

At 480 MHz before the table the same row read 251, 314, 392, 238, 284, 240 -
the variation was the measurement struggling with a larger cost, not the
cost varying. **2048 costs only 7 microseconds more than 1024** because the
byte pipe caps a write at 1024 bytes, so the parse work barely grows; that is
the same payload-driven behavior seen from the other direction.

### The whole day, on this one path

| | cost at 1024 bytes, 25 MHz | dropped |
|---|---:|---:|
| 64 MHz, bit at a time | 934 us, saturated | 81% |
| 480 MHz, bit at a time | 248 us | 0% |
| 480 MHz, from a table | **94 us** | 0% |

Transfer times never moved through any of it - 256 bytes still runs 726, 616,
561, 491, 409 and 326 microseconds across the clocks. None of this bought
throughput. It bought a core that is 90% idle while serving the link, where
this morning it had nothing left and was discarding most of what arrived.

### Not done, deliberately

**The checksum is not yet optional.** It should be, and on both sides
together: the application layer is the only thing that knows whether it wants
a second check over a transport whose wire is already covered in hardware.
Making it optional on the coprocessor alone would leave the two ends unable
to agree about the format, which is the same class of fault as the exchange
length. That is the next piece of work.

`tools/crctable.py --check` is not wired into the pre-commit hooks. It is a
one-line addition and the hooks are per-clone and untracked here, so it is
left as a decision rather than made quietly.

---

## 2026-12-01 — die temperature on both processors, and neither is near throttling

**Both dies are now read during the sweeps, and the prediction that they
would barely move was right.** Across 25 points the application processor sat
between **60.0 and 61.0 degrees** and the coprocessor between **46.7 and
49.0**. The application processor's first trip point is 95, so there is about
34 degrees of margin and nothing in the tables is a thermal artifact.

The coprocessor runs 13 degrees cooler than the application processor, at 480
MHz, which is worth knowing: the part that was suspected of being the
expensive one is the cold one.

### Where each reading comes from

| | |
|---|---|
| application processor | `thermal_zone0`, type `cpu-thermal`, in millidegrees. Needed nothing built |
| coprocessor | its own sensor on an internal channel of the third converter, newly enabled, reported over the link as `die_temp_mc` |

**The coprocessor needed a flash and three things it did not have**:
`CONFIG_SENSOR`, `CONFIG_ADC`, and the device tree nodes enabled. Flash grew
from 30820 to 37844 bytes, 3.61% of the part, and memory by 192 bytes.

**The converter's clock had to be chosen, not defaulted.** The binding
requires a source and a prescaler. The synchronous source is derived from the
bus clock, where this part offers division by 1, 2 or 4 only - and the bus is
now 240 MHz, so the slowest synchronous option is 60 MHz, past what the
converter is rated for. So it runs asynchronously from `per_ck`, the internal
oscillator at 64 MHz, divided by two: **32 MHz at the converter**, inside its
limit, and off the loop so a later change to the loop's outputs cannot
quietly take the temperature reading with it.

**Two build errors caught it before any flash**, which is the point of
checking: the node needed `st,adc-clock-source` and `st,adc-prescaler`, and
then a name per clock once a second clock was added. Neither reached the
board.

**A failed reading is distinguishable from a cold part.** `die_temp_mc`
carries a negative value when the device never became ready, when the sample
could not be fetched, and when it could not be converted - three different
reasons, three different values. Zero degrees is a temperature, so a sensor
reporting a plausible number while not working would have that number
believed and a reader would conclude the part is cool when nothing measured
it. The host side therefore leaves an unreadable sensor absent from its
tables rather than printing it.

### What the tables show

```
  application processor, degrees, by requested clock
  size         6.25   8.33   10.0   12.5  16.67   25.0   50.0
  256          60.0   60.0   61.0   60.0   61.0   61.0   61.0
  1024         61.0   61.0   61.0   61.0   61.0   61.0    n/a
  4096         61.0   61.0   61.0   61.0   61.0   61.0    n/a
  65532        61.0   61.0   61.0   61.0   61.0   61.0    n/a

  coprocessor, degrees
  256          46.7   46.7   47.3   47.7   47.0   46.7    n/a
  1024         47.0   47.3   47.7   48.3   47.7   47.3    n/a
  4096         47.7   48.3   47.7   47.3   47.3   48.6    n/a
  65532        48.3   48.0   49.0   48.3   47.7   47.7    n/a
```

The coprocessor's reading is quantized to about a third of a degree, which is
the calibration pair's resolution over this range rather than noise. Its
spread of 2.3 degrees tracks nothing in particular; the link is a small part
of what that part is doing thermally.

### A correction this found

`tools/linkbench_board.py` has said since it was written that this part
"idles at roughly 62 degrees Celsius with its first throttle point at 75".
**The trip points are 95 and 105**, read from `thermal_zone0` rather than
recalled. The idle figure was about right; the 75 was not, and it understated
the margin by a factor of two and a half. Corrected in place.

### `sweep_results.md`

`tools/linktable.py` now **rewrites** `sweep_results.md` on every run: the
conditions, then tables for clock, processor idle on each core, packet size,
the drop fraction, both die temperatures at the end of each point, and the
check errors. It is replaced rather than appended, and says so at the top,
because it answers "what is the link doing now" - the history, with what
changed between runs and why, is this file.

`--no-results` suppresses it; `--results PATH` puts it somewhere else.

---

## 2026-12-01 — the application check field became a policy, per processor, and all nine combinations were run

**Three states on each end - mandatory, optional, ignored - with both left at
mandatory.** All nine combinations carry data, and each state does something
different to a frame whose field disagrees. Both were tested on hardware.

### The design decision that removes the pairing hazard

**The field is always present and always computed when sending, whatever the
policy says. Only the receiving side is settable.** That is deliberate: the
cost worth saving is on receive, and a sender that skipped the field would
make every strict receiver reject everything while saving almost nothing. With
the sender fixed, the two ends' policies are **independent** - there is no
combination that breaks, and nothing to keep paired. The exchange length has
to match on both ends at every instant; this does not, and that difference is
the whole point.

`LINKF_CRC_MANDATORY` is **zero**, so a zeroed structure is strict and
`linkf_rx_init`'s existing `memset` sets it with no new line. A field someone
forgets to initialize checks rather than trusts.

### What `ignored` gives up, and it is not only integrity

**The check field is also the resynchronization oracle.** `A5 5A` followed by
a legal length can occur inside payload data, and under `mandatory` it is the
mismatching field that makes the framer shift one byte rather than consume a
frame nobody sent. With no check, any preamble with a legal length is taken as
a frame and its bytes consumed, so the stream loses synchronization rather
than merely losing its integrity guarantee.

That makes `ignored` reasonable on a transport that hands over whole frames -
the byte pipe here carries one subframe per write and delivers it as a unit -
and unsafe on a byte stream. Written down at the enum rather than left for
someone to find on a serial port.

### Two new counters, because "we chose not to look" and "we looked and
### accepted it anyway" are different results

| counter | only moves under |
|---|---|
| `crc_accepted_bad` | optional: delivered despite a disagreeing field |
| `crc_unchecked` | ignored: delivered without the field being computed |

`frames` now means "frames delivered", which under `mandatory` - the default,
and everything before today - is the same number it always was. Said outright
in the header, because a counter that quietly changes meaning is how a capture
stops being comparable with the ones before it.

### A frame with a disagreeing field, on hardware

One well-formed frame of a type the coprocessor does not implement, with a
payload byte flipped:

```
  policy     crc_errors  accepted_bad  unchecked  verdict
  mandatory  1           0             0          as expected
  optional   1           1             0          as expected
  ignored    0           0             5          as expected
```

Each row is the policy doing its own thing: refused and counted; accepted and
counted; not examined. The 5 under `ignored` is correct and is a floor rather
than a count - every frame goes unchecked there, including the four verb
frames the counters were read with.

### All nine combinations, with good traffic

```
  coprocessor  this end     round trips
  mandatory    mandatory    4 of 4
  mandatory    optional     4 of 4
  mandatory    ignored      4 of 4
  optional     mandatory    4 of 4
  optional     optional     4 of 4
  optional     ignored      4 of 4
  ignored      mandatory    4 of 4
  ignored      optional     4 of 4
  ignored      ignored      4 of 4
```

Nine of nine. That is the claim that the setting is safe to change, and on its
own it would prove nothing - nine passes are also what you would see if
nothing were being checked anywhere, which is why the corrupted-frame table
above comes first.

### Where it is set

| | |
|---|---|
| coprocessor | the `crcpol` verb, `0`, `1` or `2` as decimal text, reported back in `wire` as `frame_crc` with both counters |
| application processor | `tools/x8link.py --crc-policy`, and `linkframe.Decoder(crc_policy=...)` under it |

**The request to change it is checked under the OLD policy**, because the
frame carrying it was parsed before the verb ran. So a request to stop
checking is verified and a request to start checking is not. That asymmetry
is in the safe direction, and it is written at the verb rather than left to be
discovered.

An unknown value is **refused, not clamped**, on both ends and in both the
constructor and the setter - a clamp would leave the caller believing frames
are checked when they are not.

### Tested the same way in both implementations

`shared/linkframe_selftest.c` and `tools/test_linkframe.py` carry the same
cases one for one - three policies against a good frame and a corrupted one,
the two counters, and the refusal of an unknown value - so a disagreement
between the C and the Python shows up as one of them failing rather than as a
silent difference in behavior on the wire. 78 checks on the Python side, 10 of
them refusals.

### A correction to my own test, kept because it is the useful part

The first hardware run reported two of three policies as failures. Both were
the test's expectations. It differenced `unknown_type`, which **the stats verb
does not report**, so that column read zero either way; and it expected
`unchecked` to be exactly 1 under `ignored` when every frame goes unchecked
there. The firmware was correct in all three rows. The discriminators that
mean something are the three check counters, and the test now uses only those.

**Worth adding at the next flash:** `unknown_type` to the stats verb. It is
counted in the frame layer and reported nowhere, which is how a test came to
difference it and get zero.

### Still open

- The checksum is now optional and table driven, and both ends are left
  **mandatory**, which is where they were.
- The buffer flip and the flow-control line, from the drop entry, are
  untouched.

---

## 2026-12-01 — 50 MHz is not the kernel clock: the hypothesis tested and falsified

**The serial peripheral's kernel clock was nearly doubled and 50 MHz failed
exactly as before.** 18 of 18 exchanges refused at a 120 MHz kernel clock,
against 19 of 19 at 64 MHz. The source has been put back to where it was.

### The hypothesis, and why it was worth a flash

In slave mode this peripheral shifts on a clock the other chip provides, and
its kernel clock has to be fast enough relative to that clock for the
peripheral to resolve every edge. The kernel clock was `per_ck` from the
internal oscillator at **64 MHz**:

| link clock | ratio to the kernel clock | result |
|---|---|---|
| 25 MHz | 2.6 | clean over hundreds of thousands of exchanges |
| 50 MHz | 1.3 | every exchange refused |

Two independent things pointed here rather than at the wiring.

**Raising the core clock changed nothing.** The coprocessor went from 64 MHz
to 480 that morning - a seven-fold increase in compute, and the bus clock
with it - and 50 MHz failed identically. So that column is not a compute
limit. The kernel clock was the one clock that had **not** moved.

**And the corruption is deterministic.** Captured at 50 MHz, before anything
was changed:

```
x8h7: exchange check field 1911 does not match 2B65 computed over 1024 bytes
x8h7: exchange check field 1911 does not match 2B65 computed over 1024 bytes
x8h7: exchange check field C6ED does not match 84F5 computed over 1024 bytes
x8h7: exchange check field 1911 does not match 2B65 computed over 1024 bytes
x8h7: exchange check field 1911 does not match 2B65 computed over 1024 bytes
x8h7: exchange check field C6ED does not match 84F5 computed over 1024 bytes
```

The received field alternates between exactly **two** values and the value
computed over the received payload between exactly **two** others - one pair
per buffer set, repeating. That rules out two simpler stories at once: the
field is not zero, so the coprocessor **is** driving the bus; and the errors
do not vary, so this is not noise. A synchronizer that cannot resolve every
edge gives the same wrong answer every time, which is what this looks like.

### The experiment

The loop is running since that morning, so the source the silicon's own
device tree names became available. `div-q` was set to 8 for **120 MHz** and
the peripheral's kernel clock moved from `per_ck` to the loop's Q output,
making the ratio at 50 MHz **2.4** - essentially what 25 MHz has always had
at 2.6.

```
  25 MHz, known good        checked +18, failed +0
  50 MHz, the broken column checked +18, failed +18
```

**No change at all.** The link was clean at 25 MHz with the new source, so
the selection took - a kernel clock that had not been selected would have
left the device unable to initialize, which is this board's documented
failure for exactly that mistake. So the ratio is not what breaks 50 MHz.

### Put back, and why keeping it would have been worse

The source is `per_ck` again. What the move left behind was a kernel clock
that **depends on the loop**: a later change to the loop - moving to the
external crystal, say - would move the link's timing with it, and the
peripheral's note would have to be re-derived. What it bought was margin at a
clock the link cannot reach, because the achievable set is 50/n and **there is
nothing between 25 and 50 MHz**. Margin that cannot be spent against a
dependency that can bite is the wrong trade.

`div-q` went back to 2 and now feeds nothing, which is checked in the
resolved device tree rather than assumed.

### What is left as the candidate

The wire and the two parts' timing at a 20 nanosecond bit period, or an
absolute ceiling on slave-mode clock that this part has independently of its
kernel clock. **The datasheet's serial peripheral timing table would settle
it and has not been read here** - which is why the arithmetic above was worth
an experiment rather than an assertion, and why the result is a falsified
hypothesis rather than a diagnosis.

### Two things about the measurement itself

**The log's rate limiter hid the pattern at the new clock.** The refusal
message is `printk_ratelimited`, and after 8800 of them the burst allowance
was spent, so the 120 MHz run produced counters but no values. The pass/fail
is unambiguous; whether the two-value pattern is *identical* at 120 MHz is
not measured.

**And my first attempt at the capture printed stale lines.** It wrote a
marker into the log and matched it with `sed`, which finds the marker's
FIRST occurrence - the one from the previous run. Both sections printed
identical lines from before the change being tested. Counting the log's
length first and reading only past it is what fixed it. A capture that reads
the same bytes whatever it was pointed at will agree with every hypothesis
it is shown, so a reader takes it as confirmation of whichever one they
brought.

### Also in this flash

`unknown_type` is now reported by the `stats` verb. It was counted in the
frame layer and reported nowhere, which is how a test earlier in the day came
to difference it and read zero either way in every case.

---

## 2026-12-01 — both datasheets read: the master is the ceiling, and 25 MHz is already outside it

**The 50 MHz question is answered from primary sources, and it was never the
coprocessor.** The i.MX's own read timing caps this bus at **23.26 MHz**, the
STM32's slave full-duplex mode at **31 MHz**, and the link has been running at
**25**. Every figure below is from the datasheets, extracted locally with
`pdftotext`; the tables are reproduced in `docs/HARDWARE_FROM_MANUAL.md`.

### The two ceilings

**i.MX 8M Mini**, `IMX8MMIEC` Rev. 2, 11/2022, Table 30, ECSPI **master** mode
- the role the i.MX has here:

| line | parameter | min |
|---|---|---:|
| CS1 | SCLK cycle time **- Read** | **43 ns**, so 23.26 MHz |
| CS1 | SCLK cycle time - Write | 15 ns, so 66.7 MHz |
| CS8 | **MISO setup time** `tSmiso` | **18 ns** |

**STM32H747xI/G**, `DS12930` Rev 3, January 2026, Table 110, `fSCK` maximum:

| mode | max |
|---|---:|
| slave **receiver** | 100 MHz |
| **slave transmitter / full duplex**, 2.7-3.6 V | **31 MHz** |

### Three things this explains at once

**Why 50 MHz fails.** 20 ns against a 43 ns minimum. It is past both parts'
limits, and past the master's by a factor of 2.15.

**Why it fails in only one direction.** The master's read limit is 43 ns and
its write limit is 15 ns - a factor of nearly three, documented. So at 50 MHz
the i.MX's writes are comfortably inside spec and its reads are far outside,
which is exactly what was measured: the check errors counted by the driver
climbed while the coprocessor's did not. The corruption was in what the i.MX
read back.

**Why neither experiment moved it.** The coprocessor's core clock went 64 to
480 MHz and its serial peripheral's kernel clock 64 to 120, and 50 MHz failed
identically both times. The wall is in the master's input timing. Nothing on
the coprocessor could ever have reached it.

### And 25 MHz is an exceedance, not a margin

40 ns against the master's 43 ns minimum: **the link runs about 7% outside the
i.MX's documented read cycle time**, and has from the day the clock was set.
It works - hundreds of thousands of exchanges with zero check errors, and 2850
consecutive at the time the clock was chosen - but "works" and "inside spec"
are now known to be different statements for this board, where before today
only the first had been established.

16.67 MHz, which is what `spi-max-frequency = 20000000` actually produced and
what the link ran at before 2026-12-01, is 60 ns and inside the master's 43 ns
cycle time. The step to 25 MHz bought about 26% and spent that margin to get
it. That is a trade someone should get to make deliberately; it was made on
measurement alone.

### Composing the two parts, which moves the compliant limit down again

**Written the same day, after this entry first called 16.67 MHz
"comfortably inside". Against the master's cycle time alone it is. Against
the two parts TOGETHER it is not**, and the difference is the slave's output
delay, which the 43 ns figure does not contain.

The per-edge chain, assuming the ordinary mode-0 relationship - the slave
drives on the falling edge, the controller samples on the next rising edge,
so the window is half a clock period:

| term | value |
|---|---|
| `tv(SO)`, the coprocessor making MISO valid after the edge | 12.5 ns typical, 16 ns maximum |
| `tSmiso`, the controller needing MISO stable before its sample | 18 ns |
| **sum that must fit in half a period** | **30.5 ns typical, 34 ns worst case** |

So the pair closes at **16.4 MHz** on typical figures and **14.7 MHz** on
worst-case ones - both below the 23.26 MHz the master's cycle time allows on
its own, because that figure assumes a slave which drives MISO instantly.

Against the rates this controller can actually produce, which are 50/n:

| rate | half period | verdict against 30.5 / 34 ns |
|---|---:|---|
| 10 MHz | 50 ns | inside worst case, about 16 ns spare. **This is what the factory image uses** |
| 12.5 MHz | 40 ns | inside worst case, about 6 ns spare. The fastest achievable rate that is |
| 16.67 MHz | 30 ns | outside worst case by 4 ns, on the typical boundary |
| 25 MHz | 20 ns | outside by 10 to 14 ns. What this link runs at |
| 50 MHz | 10 ns | outside by 20 to 24 ns. Measured wholly corrupt |

**The factory setting of 10 MHz is the only one in this project's history
that fits both parts' worst-case figures with margin left over**, and the
20 MHz in the device tree is this project's own change rather than the
vendor's. An earlier
draft of this reasoning credited the vendor with choosing a figure that sat
exactly on the timing boundary; it was reading intent into a number this
project picked, and 16.67 sitting near the typical boundary is a coincidence.

**12.5 MHz had not been considered.** The ladder is 10, 12.5, 16.67, 25, and
the compliance line falls between 12.5 and 16.67 - so there is a rate 25%
above the factory setting that is still inside both worst-case budgets.

Two things this rests on, neither verified: the mode-0 edge relationship above
is taken from the parameter names rather than from the timing diagrams, which
are images in both documents; and adding two vendors' worst-case numbers is
pessimistic, since real parts will not both sit at their limits. The
direction is not in doubt - 25 MHz is outside, 10 and 12.5 are inside - but
the 0.5 ns by which 16.67 misses is well inside what this method can resolve.

**And being outside that budget is a narrower statement than it first reads.
The full argument is now in `docs/timing.md`;** the part that matters here is
that `tHmiso`, the controller's hold requirement on this line, is **0 ns**, so
raising the clock erodes setup margin and nothing else - there is no second
constraint to collide with and no hold-side cliff at any rate. These are edge
driven parts: nothing latches on a level, so the period is not a requirement
in itself, and the 21.5 ns minimum high or low time is exactly half the 43 ns
cycle time rather than an independent rule.

What 25 MHz actually spends is guardband in a figure specified across the
whole operating envelope. The board captures correctly with **4 to 7.5 ns of
setup where 18 is specified**, over 44126 exchanges with no check error in the
sweep that followed this entry. That puts the real requirement here at or
below 4 ns, so the published 18 carries something like four and a half times
margin - which is what a worst-case input specification beside a zero hold
requirement looks like. It remains unsupported by either vendor at temperature
or on another part, and that is the real exposure rather than the arithmetic.

### The forum figure this file discounted was right

An earlier entry spends three paragraphs on a second-hand report of
"corruption above about 22.8 MHz", correctly noting it was uncited and not
vendor documentation. **The documented master limit is 23.26 MHz** - within
half a megahertz. The provenance criticism was sound and the implication that
the number was therefore doubtful was not. Corrected at that entry.

The lesson is cheaper than it looks: the datasheet was two commands away the
whole time. Both documents resisted being read as text by a fetch, which
returned their compressed streams, and `pdftotext -layout` on the saved files
produced the tables immediately.

### Where this leaves the clock

- **The achievable set is 50/n**, so between 16.67 and 25 there is nothing.
  The choice is 16.67 inside spec or 25 outside it; there is no compliant 20.
- **50 MHz is not reachable** by any configuration of either part. The column
  can come out of the sweep as a known-impossible rather than an open
  question.
- **31 MHz is the coprocessor's limit**, so if the master were ever not the
  i.MX, more would be available. That is not this board.

### What was NOT established

Composing the master's 18 ns input setup with the coprocessor's 16 ns output
valid time into a single per-edge budget. That needs both parts' timing
diagrams read against each other, including which edge each references, and
it has not been done. A first attempt at the arithmetic suggested 25 MHz
should already fail, which it demonstrably does not - so the naive sum is
wrong somewhere, and the comparable cycle-time and frequency rows above are
what the conclusions rest on instead.

Also unestablished: whether the two-value deterministic corruption pattern
captured at 50 MHz is identical at both kernel clocks. The log's rate limiter
suppressed the values on the second run.

## 2026-12-01, later: a read offset in the framer, and the flow-control line driven at last

Two changes that do not depend on each other, and a third thing that was
learned by getting the deployment order wrong.

### The framer keeps a read offset instead of moving its remainder

`linkf_rx` now holds its unparsed bytes between `head` and `len`, so
consuming a frame is arithmetic. The buffer is squeezed down only when it
fills, counted as `compactions` and reported by the `wire` verb as
`frame_compactions`.

**It is not a ring buffer, deliberately.** A frame that wraps is not
contiguous, and `parse_front` hands the callback a plain pointer into the
payload - every caller relies on that. Wrapping would mean either copying
each payload out, which reintroduces the copy, or changing the callback to
take two segments, which breaks every user. A read offset removes the same
moves and keeps frames contiguous.

**What it is measured to have done: nothing, in this traffic, and that is
the honest answer.** `frame_compactions` read **0** after 4252 exchanges, and
the 30-point sweep repeated afterwards is identical to the one before it
within noise - 0.644 against 0.639 MB/s at the 65532-byte ceiling and
12.5 MHz. So the change costs nothing.

**The saving it was built for is not exercised by this test.** The old code
moved the remainder only when bytes were left after a frame; the bench
traffic sends one frame per exchange and consumes it whole, so neither the
old path nor the new one moves anything. The case that mattered - a payload
holding around 33 frames, where the old code moved the remainder after each
of the first 32 - needs a sender that batches frames, which nothing here
does yet. **Do not credit the earlier 934 to 94 microsecond improvement to
this change**; that was the check-field table, measured separately.

Correctness is covered rather than assumed: the selftest grew cases that
reach the three new paths, because nothing else in it fills the buffer, and
two deliberate breaks in a copy were both refused - a `consume` that never
resets both ends, and a `compact` that moves the bytes without moving the
offset. The second refused by crashing on a reparse loop, which is a
refusal and worth recording as the shape it took.

### The flow-control line is driven, and both ends were made to prove it

`PE5` on the coprocessor, `GPIO1_IO14` on the controller - both ends named in
documents, which is why it could be wired without a probe to find it. The
coprocessor asserts it while a finished exchange is waiting for the thread,
which is exactly the window in which another completing exchange overwrites
the handoff and increments `rx_dropped`. Driver patch 0015 waits for the line
to clear before each transfer.

**Fail open, on a 2000 microsecond bound.** A line stuck asserted would
otherwise stop the link permanently and look exactly like a dead bus. The
expiry is counted separately from the waits, so back pressure being overridden
is visible rather than silent.

**The counters had to be moved before they were worth anything.** They were
first put on the driver's device structure, where nothing can read them: the
only observable was a rate-limited warning, so "the wait never fired" and
"the wait fired and always cleared" were indistinguishable. They are now
read-only module parameters - `flow_waits`, `flow_timeouts`, `flow_us` -
following the pattern the driver's existing timing counters already use.

**In service the wait never fires, and that needed proving rather than
assuming.** `flow_waits` stayed at 0 while the coprocessor reported
`flow_asserts` rising on every exchange, because the coprocessor collects its
buffer in microseconds and the controller looks only when it is about to start
a transfer, roughly 1425 microseconds later. Zero is also what a driver that
cannot read the pin would report.

So a `flowhold <ms>` verb was added to assert the line on command, and both
branches were then observed:

| held | `flow_waits` | `flow_timeouts` | `flow_us` | what it shows |
|---|---:|---:|---:|---|
| 1500 ms | +74 | +74 | +148000 | every wait hit the bound and transferred anyway: fail open works, and the link kept running with `rx_dropped 0` and no check error |
| 1 ms | +12 | 0 | +2285 | the ordinary branch: the line cleared on its own, 190 microseconds average |

The kernel logged `flow control still asserted after 2000 us, transferring
anyway` for the first case, which is the warning doing its job.

**The short branch could not happen until the hold moved to a timer.** It was
first released from the thread loop, which runs when an exchange completes or
a 50 ms stall wait expires - and a held line is what stops exchanges
completing. So a 1 ms hold stayed asserted until the controller's own bound
expired, and every short hold was recorded as a timeout. **The mechanism being
tested never had that circularity**: its release comes from the thread
collecting a buffer that has already arrived, which needs no further exchange.
The test instrument had the bug, not the thing under test - but a test that
can only ever show one branch is not evidence about the other.

### Replacing the driver failed the coprocessor image's trial

The order these were deployed in cost a reflash, and the interaction is worth
recording because nothing in the design anticipated it.

The coprocessor image was flashed and its gate passed, and it was left on
trial rather than confirmed. The driver modules were then replaced, which
unloads the bridge and takes the link away. The trial's health check needs the
link, so it failed, wrote `failed.json`, and the board reverted to the
previous image and rebooted - which is the rollback design working exactly as
intended, on a deployment that was not actually broken.

**Either half runs safely without the other**, which was true and still is:
the coprocessor can drive a line the controller ignores, and the controller
can read a line nothing drives. What was missed is that **an image on trial is
counting on the link staying up, and replacing the driver is the one thing
that takes it down.** So the order is flash, gate, confirm, and only then
touch the driver.

### Two tooling notes from the same session

**`deploy_x8h7_modules.py` must be run with `python -u`.** Piped into `tail`
it produced no output at all and the pipeline reported `tail`'s exit status,
so a deploy that had actually succeeded looked like it had done nothing; then
a run redirected to a file produced an empty file for 580 seconds and was
killed, while the install had in fact completed. Python block-buffers stdout
when it is not a terminal.

**The flow-control edit was first applied to the wrong source tree.**
`~/x8h7src` is the unmodified vendor source - none of patches 0001 to 0014 in
it - so a patch generated from it would have been against the wrong base. The
tree carrying the series is the one the earlier patches were cut from, and the
generator now refuses a source with no `exchange_bytes` in it rather than
producing a patch nobody could apply.

### Where the link stands after all of it

12.5 MHz, 1024-byte exchanges, check field mandatory on both ends, flow
control driven and honored.

| | |
|---|---|
| exchanges since the last reflash | 4252 |
| check errors | 0 |
| dropped unserviced | 0 |
| overruns | 1 |
| framer compactions | 0 |
| flow asserts / controller waits | 4252 / 0 |

The 30-point sweep across five lengths and six clocks: **43729 exchanges,
zero check errors and zero drops in every cell**, and throughput unchanged
from before these two changes.

## 2026-12-01, last: the receive buffer is no longer re-armed under the reader

The defect, in one sentence: **one buffer index served both engines, so an
exchange with nothing new to send re-armed the receive engine into the buffer
the thread had just been handed.**

### How it worked, and why the counter that recorded it was not read that way

`x8h7x_exchange_done` decides what to arm next. On a completed full exchange
it swapped the buffer set only `if (x->ready)` - that is, only when the thread
had built a new outgoing superframe. With nothing built it counted an
`overrun` and re-armed the same set, which is correct and documented for the
outgoing side: the previous superframe is clocked again rather than a
half-built one.

But `arm->buf` was a single field, used by the caller for both
`tx_buf[a->buf]` and `rx_buf[a->buf]`. So that outgoing decision governed the
incoming engine too. The exchange had already been handed up - the thread was
given `completed_buf` and woken - so the receive engine was reloaded into the
buffer the parser was walking.

**`overruns` was counting it the whole time and nobody read it that way.** It
was documented as "completed with no built buffer to swap to", which is true
and is only half of what the condition meant. On the morning of 2026-12-01 it
read **58140 of 92135 exchanges** - the coprocessor was at 64 MHz and the
thread could not keep up - so for 63% of exchanges the hardware was writing a
buffer being parsed. After the core went to 480 MHz it fell to **1 in 5785**,
which is why it stopped looking urgent.

**The check field cannot catch this.** It is computed over the bytes the
engine delivered, and the corruption arrives afterwards, written by the next
transfer into memory the parser has not reached yet. A clean check and a
corrupt parse are compatible.

### The fix

`struct x8h7x` gained `rx_active` beside `active`, and `struct x8h7x_arm`
carries `tx_buf` and `rx_buf` instead of one `buf`. The incoming set flips on
**every exchange that is handed up**, whatever the outgoing side does; a short
exchange leaves it alone, because nothing was handed up and no thread owns a
buffer.

**Two buffers are enough only because something else holds the controller
back**, and that is worth stating because it is not self-evident. Flipping
gives the thread one exchange period; the exchange after that would fill the
buffer it was given. What prevents it is the one-deep handoff refusing to be
overwritten and the flow-control line asserted while it is occupied. **Fixing
this after the flow-control line, rather than before, is what makes two
buffers sufficient rather than merely better.** The line fails open on a 2000
microsecond bound by decision, so a thread stalled longer than that can still
be read from underneath, and `rx_dropped` is what counts it.

### How it is verified, and what the verification does not cover

**Proved against the defect it replaced, not against an invented break.** Two
plants in a copy, both refused:

- the flip moved back inside the `ready` branch, which is exactly where it
  used to live - the old behavior, restored
- the flip also applied to short exchanges, which is the other way to get it
  wrong

Three new selftest cases exist because **every assertion already there passes
either way**: the old code and the new one agree on the outgoing set in all of
them, and nothing checked the incoming one. The new cases assert that the
receive set moves off a handed-up buffer with nothing new to send, that it
does not move on a short exchange, and that it has flipped once per handed-up
exchange after a run that included an overrun.

**On hardware: 5785 exchanges at 12.5 MHz with 1024-byte and 65532-byte
payloads, zero drops, zero check errors, zero short exchanges.** That shows
the split did not break the link. It is **not** a demonstration that the race
is closed, because the bench traffic produces the triggering condition once in
5785 exchanges - the thread at 480 MHz nearly always has something built. The
evidence that the hazard is gone is structural, and the plants are what make
the structure testable rather than asserted.

### What the counter means now

`overruns` counts only the duplicate send, which is harmless on an idle link.
It no longer implies anything about the receive side. Captures from before
today read differently and the header says so: without that note, someone
comparing this week's `overruns` against this morning's 58140 would read a
hazard that had been removed as a hazard that had become rare.

## 2026-12-01 into 12-02: the core clock swept down, and what the link's cost is made of

Four core clocks measured with the full link sweep, then the coprocessor's
per-exchange cost taken apart until the parts added up. The clock ladder was
the question; most of what it found was about the instrument.

### The ladder: 480, 240, 120, 60 MHz, and 24 which does not run

One divider changes between rungs - the loop output stays at 960 MHz and
only `div-p` moves - so each rung differs from production in one number.
Built with `m7/boards/coreclock.overlay`, which is named rather than
auto-included so a throttled image cannot ship by being forgotten.

Full 30-point sweeps at 240, 120 and 60 MHz, in `docs/measured/sweeps/`.
**Zero check errors and zero drops in all 30 cells of all three.** Delivered
rate is
untouched at every rung: 3.23 / 3.91 / 4.38 / 5.16 / 6.32 / 8.70 Mbit/s
against the 480 MHz baseline's 3.23 / 3.91 / 4.38 / 5.15 / 6.32 / 8.69.

What a slower core costs is the exchange period at the short lengths, and
only after the thread stops keeping up. At 1024 bytes and 12.5 MHz:

| core | period | coprocessor busy |
|---|---:|---:|
| 480 MHz | 1427 us | 7.3% |
| 240 MHz | 1429 us | 24.7% |
| 120 MHz | 1476 us | 99.5% |
| 60 MHz | 1669 us | 99.6% |

7.3 -> 24.7 is 3.4x for a 2x drop and 24.7 -> 99.5 is 4.0x for the next,
both steeper than proportional. From 120 MHz the thread is saturated and
flow control absorbs it as a longer period rather than as loss - which is
the first time both halves of that mechanism showed up in one table.

**24 MHz does not work at all.** Built, flashed, and it failed its gate: no
`whoami` inside two seconds, and peripheral 0x09 timing out too. The
evidence, all from the controller because the verb layer is what stopped
answering:

- `flow_timeouts` 86 of 98 waits, averaging 1778 us against a 2000 us bound
- eight consecutive exchanges with the check field arriving as **0000** - a
  buffer that was never built, which is what distinguishes this from wire
  corruption
- the driver then fell back to 256 bytes, which makes it worse: the same
  per-exchange cost, more exchanges
- then silence. The `x8h7` interrupt froze at 996 and `t_trx_n` at 82804
  across five seconds, so the coprocessor had stopped requesting exchanges
- stepping the link clock 12.5 -> 6.25 -> 3.2 -> 1.6 MHz did not recover it

So the floor is between 24 and 60 MHz, and below it the link does not
degrade, it collapses into the circular stall the firmware's own comments
describe: the controller clocks when this side asks, and this side cannot
ask.

### The per-exchange cost was real, and the instrument could not say so

`thread_us / exchanges` had been read as a cost per exchange. It is a sum of
elapsed time per loop **iteration** divided by exchanges, so it cannot tell "one
exchange costs 1469 us" from "the thread ran continuously and there was one
exchange per 1476 us". At 120 MHz it read 1469 against a 1476 us period,
which is consistent with both. It also moved with the LINK clock - 1469 us
at 12.5 MHz against 940 at 25 for the same payload on the same core - and a
cost per exchange cannot depend on the wire rate.

So a loop-iteration counter went in beside it. **It reads 1.00 per exchange
in every cell**, so the figure is a genuine per-exchange cost and the
hypothesis was wrong. Worth recording as a wrong turn that cost a flash:
the suspicion was reasonable, the measurement refuted it, and without the
counter it would still be believed.

Brackets around the two places the work is, then inside the first of them.
At 1024 bytes and 12.5 MHz on a 120 MHz core, of a 1467 us pass:

| part | us |
|---|---:|
| superframe walk | 2 |
| **frame layer** | **1298** |
| verb dispatch | 140 |
| building the reply | 20 |

88% in `linkf_rx_feed`. At 16384 bytes the cost moves to the builder - 3113
of 3800 us - which is nearly all `memset` over the padding.

### The framer asked after every byte, and that was the cost

`linkf_rx_feed` appended one byte and then called `parse_front`: **990 calls
to deliver 33 frames**, 957 of them re-reading a preamble and a length to
reach the same "not yet". The frame's length is known after four bytes, so
the next attempt can be deferred until it could possibly succeed. A `need`
field holds what the last refusal was waiting for, counted in **held bytes**
rather than as an index so it survives the squeeze that moves them down.

| frame layer, 120 MHz core | before | after |
|---|---:|---:|
| 1024 B at 12.5 MHz | 1298 us | **821** |
| 1024 B at 25 MHz | 808 | **491** |
| 16384 B at 12.5 MHz | 527 | **219** |
| 16384 B at 25 MHz | 528 | **223** |

37 to 58% off, and **the exchange period went back to wire speed**: 1476 ->
1425 us at 1024 bytes and 12.5 MHz, against a 1427 us baseline at 480 MHz.
So a quarter of the production core clock now carries full rate, where
before the thread was gating it. Busy at that cell fell from 99.5% to 81%.

Proved by eight feed shapes agreeing on 33 frames - one byte at a time,
seven at a time, whole buffer, exactly one frame per chunk, extended
length, garbage then frames, frames behind a stalled header - and two
plants refused. A third plant passed, correctly: it removed a reset that
cannot change an outcome, because `linkf_rx_init` refuses a buffer below
`LINKF_MAX_FRAME` and an over-long declared length is rejected before
`need` is set from it. The comment there had claimed that line prevented a
wedged stream; the test written to prove it could not be built. The line
stays and the comment now says it is unreachable.

### Memory placement: three layouts, and the caches were already winning

The framer's cost per byte looked high enough - 157 core cycles a byte at
120 MHz for a table lookup and a copy - to suspect stalling. Three layouts,
16384-byte exchanges on a 60 MHz core, frame layer nanoseconds per byte:

| placement | 6.25 | 8.33 | 10.0 | 12.5 | 16.67 | 25.0 |
|---|---:|---:|---:|---:|---:|---:|
| AXI static memory, both caches | 2963 | 1148 | 1670 | **14242** | 2520 | 1773 |
| data in the data memory, code and table in flash | 3133 | 1156 | 1663 | **20354** | 2657 | 1775 |
| code in the instruction memory, all data and the stack in the data memory | 3651 | 1420 | 1992 | **17943** | 3239 | 2142 |

Payload held at 1005 to 1014 bytes in all three, so this is the same work.

**Zero-wait-state memory is about 20% **slower** than flash plus cache**, at
every clock. If cache misses were the cost, memory that cannot miss would
have to be faster. The best available explanation is that the third row
concentrates four access streams - stack, buffers, framer state and table -
into one memory with one port pair, where before they were spread across
the data memory, the data cache, the instruction cache and the bus-side
memory and ran in parallel. Not tested; the useful part is the refutation
rather than the replacement.

Also measured and null: caching the outgoing buffer. Parsing halved with
the incoming one cached, 665 -> 325 us at 16384 bytes, while building went
3113 -> 3463. Obvious once measured - this core writes every byte of the
outgoing buffer, so the flush writes every line back and the bus carries
what the uncached writes carried, with a maintenance walk added. The split
configuration - reads cached, writes uncached - cut the whole pass 3800 ->
2546 us.

### The payload per exchange does not scale with the exchange, and why

Measured at the coprocessor for the first time, since it is the receiving
end and the only count worth trusting: **~1010 payload bytes an exchange at
every exchange length**, 1024 through 65532, with one writer or with four.

The wire rate rises with length and the payload rate collapses:

| exchange bytes | wire MB/s | payload MB/s | useful |
|---:|---:|---:|---:|
| 1024 | 0.776 | 0.749 | 97% |
| 4096 | 1.034 | 0.257 | 25% |
| 16384 | 1.081 | 0.067 | 6% |
| 65532 | 1.085 | 0.017 | 1.6% |

From the driver's source rather than inference: `x8h7_ui_write` caps one
write at `X8H7_UI_DATA_MAX` (1024) and sends it with `x8h7_pkt_send_sync`,
which enqueues AND transfers. One write is one subframe is one exchange,
and concurrent writers queue inside that call rather than filling a
superframe together - which is why four writers changed nothing. A 16 kB
exchange was 94% padding.

Driver patches 0016 and 0017 address the two directions. 0016 splits a
write across as many subframes as it needs and sends them in one
superframe, using the `x8h7_pkt_send_defer` / `x8h7_pkt_send_now` pair that
was already exported; the buffer moves to the heap, because raising a
kilobyte of kernel stack to the exchange ceiling would overrun it. 0017
replaces the receive buffer with a queue, so a partial read keeps the rest
instead of discarding it, and counts an overflow instead of dropping it
with a bare `goto`. Neither is compiled yet.

And the firmware half, which was a bug reachable before any of this: the
builder emitted ONE subframe of `min(queued, room)`, and the driver's
receive path truncates a subframe past 1020 bytes rather than refusing it.
With a 1024-byte queue any take of 1021 to 1024 lost its tail, on the wire,
past the check field, with nothing on either side to say so. It now emits
as many subframes as fit, each inside `X8H7_PEER_SUBPKT_MAX`, draining with
one offset so a filled exchange costs one move instead of sixteen.

### The 12.5 MHz peak, and the five things it is not

At 16384 bytes on a 60 MHz core, the frame layer costs 5 to 9 times more at
12.5 MHz than at either neighbor, and the shape is a peak in one bin rather
than a trend:

    6.25   8.33   10.0    12.5   16.67   25.0
    3651   1420   1992   17943    3239   2142

Ruled out, each by measurement rather than argument:

- **the iteration normalization**: the per-byte figure is a ratio of two
  deltas over one window and never divides by exchanges
- **sample size**: five times the exchanges, from 58 to 310, changed nothing
- **payload volume**: constant at 1005 to 1014 bytes across the row
- **memory**: present in all three layouts above, including one where the
  whole hot path is in zero-wait-state memory
- **the stall path, drops, resyncs and length renegotiation**: `stalls 0`,
  `rx_dropped 0`, `sizes_refused 0`, `size_reverts 0`, `arm_failures 0`,
  and the period is 25.8 ms against a 50 ms stall timeout

A peak that sharp suggests a beat between two periodic things. The system
tick was the obvious candidate and is dead: `CONFIG_SYS_CLOCK_TICKS_PER_SEC`
is 10000, so a tick is 100 us against a 25.8 ms period and cannot produce a
factor of nine. The fixed times in the firmware are `X8H7_STALL_MS` 50,
`X8H7_STALL_SETTLE_US` 200, a 1 us busy wait in the arming path, and the
acquisition thread's 48 ms block interval - which cannot preempt the
exchange thread, being priority 5 against 3. On the controller side,
`X8H7_FLOW_WAIT_US_MAX` 2000 polled every 5 us, and an `HZ/10` wait in the
identity peripheral's get path, which the byte pipe does not use. None of
them lands near 25.8 ms. **Unexplained, and the search for a magic number
has not found one.**

### Build host notes that cost time today

- **The configure needs the project's virtual environment.** A fresh cmake
  without `-DPython3_EXECUTABLE=$HOME/.x8venv/bin/python` fails on a missing
  `jsonschema`, and without `-DBOARD_ROOT=<repo>` it cannot find the board.
- **Two build directories with different toolchains.** `x8build/m7` uses the
  distribution's cross compiler and `x8build/m7sdk` the Zephyr one, and they
  produce images 376 bytes apart. The measured baseline came from the first,
  so every rung was built there; using the other would have changed the
  compiler as well as the clock.
- **`zephyr,dtcm` and `zephyr,itcm` have to be declared or the section tags
  place into FLASH.** The architecture's linker script wraps each
  tightly-coupled group in a test for its chosen node, so without the node
  the tag names an output section no region claims. Measured: `.dtcm_bss` at
  0x08009d28, the region reporting zero bytes used, on buffers written on
  every arriving byte. The build succeeded and the image grew by exactly the
  three buffers. Only the map file showed it.
- **`Z_THREAD_STACK_DEFINE_IN` is declared only under `CONFIG_USERSPACE`**,
  and its absence reads as a syntax error forty-five columns into the line -
  the compiler parses the undefined macro as a function declarator and
  complains about a numeric constant. `Z_KERNEL_STACK_DEFINE_IN` is the
  variant that exists without userspace, and without userspace the two
  objects are the same thing.
- **`bitbake` piped into `tail` writes nothing until it exits**, so a run
  that was killed partway left a zero-byte output file. A reader waiting on
  it concludes the build is still working and keeps waiting, which is what
  happened for most of an hour - and the `cleansstate` before it meant
  nothing survived to resume from. Log to a file on the host, and do not
  clean before a run that may be interrupted.
- **A short sweep used to replace a long one.** `sweep_results.md` is
  rewritten whole, so a two-point check after a firmware change overwrote
  the 30-point reference table. It now refuses unless the run has at least
  as many points, and the Conditions block records the coprocessor's core
  clock so two sweeps taken at different ones cannot be read as one
  experiment.

## 2026-12-02: the framer's remaining cost, and what a teardown must not be able to touch

Continues the entry above. Three things were settled: where the frame
layer's time was going, how much of the link's throughput was being thrown
away by a number chosen for roundness, and how to run work that a torn-down
session cannot take with it.

### Stalling, not looping: the parser entry count

The frame layer cost three to eight times more in one (length, clock) cell
than in its neighbors, for the same bytes and the same frames. Two
explanations remained and nothing measured so far separated them: the loop
executing more iterations, or the same iterations taking longer.

`parse_calls` counts entries to the parser. **It reads exactly 4.00 per
frame in every cell**, the anomalous one included. Identical control flow,
different time. So it is stall, not work - which is what justified going
after the one buffer that cannot move.

### The one buffer that cannot leave the bus-side memory

`rx_buf` is addressed by the memory-access engine, so it stays in the AXI
static memory whatever else moves - and the framer was reading it **one byte**
**at a time** while that engine streamed the next exchange into the same
memory. That is why putting the code, the table, the framer state and the
stack in tightly-coupled memory changed nothing: everything moved except
the thing being contended for.

`need` already says how many bytes must arrive before the parser could
possibly succeed, so the bytes up to that point can be copied in one block
and the parser asked once. Same decisions, same order, questions it cannot
answer left unasked.

Frame layer nanoseconds per byte on a 60 MHz core, byte copy then block
copy:

| length | 6.25 | 8.33 | 10.0 | 12.5 | 16.67 | 25.0 |
|---|---:|---:|---:|---:|---:|---:|
| 16384 before | 3651 | 1420 | 1992 | 17943 | 3239 | 2142 |
| 16384 after | 1923 | 862 | 1153 | 11630 | 1851 | 1279 |
| 16428 before | 3961 | 1996 | 7359 | 3504 | 2090 | 1334 |
| 16428 after | 2147 | 1221 | 3750 | 2065 | 1259 | 893 |

**1.5 to 2.0 times faster in all twelve cells**, zero check errors, and the
parser still entered 4.00 times per frame - the control flow is unchanged,
which is what the deferral invariant guarantees. The best cell is now 893
nanoseconds a byte, about 54 core cycles, against 157 at the start of the
previous entry.

**The anomaly scaled down with everything else** rather than disappearing.
That is informative on its own: the excess is proportional to the **number** of
accesses, which is what contention would do and not what a fixed-cost stall
would.

### The controller's DMA burst size is an accident of arithmetic

From the controller's own driver, `spi-imx.c`:

    /* Get the right burst length from the last sg to ensure no tail data */
    for (i = spi_imx->devtype_data->fifo_size / 2; i > 0; i--)
            if (!(sg_dma_len(last_sg) % (i * bytes_per_word)))
                    break;

The engine's water mark level - its burst threshold - is the largest value
from 32 down that **divides** the transfer length. The buffers are
`devm_kzalloc`, so physically contiguous and one segment, which makes this
deterministic per length:

| exchange | total bytes | factors | water mark | bursts an exchange |
|---:|---:|---|---:|---:|
| 256 | 258 | 2·3·43 | 6 | 43 |
| 1024 | 1026 | 2·3³·19 | 27 | 38 |
| 4096 | 4098 | 2·3·683 | 6 | 683 |
| 16384 | 16386 | 2·3·2731 | 6 | 2731 |
| 65532 | 65534 | 2·7·31·151 | 31 | 2114 |
| 512 | 514 | 2·257 | **2** | 257 |

**That explains the 512-byte transfer anomaly** that had been open in this
project since the link was first measured: 514 is twice a prime, so the
only divisors under 32 are 1 and 2, and the engine runs with a **two-byte**
burst. Worst possible case, arrived at by factorization rather than by any
decision.

Changing the exchange length by 44 bytes, at one clock, measured:

| | 16384 | 16428 |
|---|---:|---:|
| frame layer | 18229 us | 3452 us |
| exchange period | 25742 us | 21209 us |
| wire rate | 0.637 MB/s | 0.775 MB/s |
| payload an exchange | 1010 B | 1012 B |

A 5.3-fold drop in the frame layer and 22% more throughput, for a length
chosen so that 16430 = 2·5·31·53 gives a water mark of 31 instead of 6.

**And every exchange length in use was chosen for roundness.** 256,
1024, 4096, 16384, 65532 are powers of two and the ceiling; none was picked
for how it factorizes, because nothing had read this loop. The protocol
requires a length that is a whole number of words, so length+2 is always
two more than a multiple of four and the water mark can NEVER reach 32 -
the best reachable is an odd divisor or twice one, and it has to be chosen
deliberately.

The peak also MOVES with the length - 12.5 MHz at 16384, 10.0 MHz at 16428 -
reproducibly, two runs agreeing within half a percent. So it is a (length
by clock) interaction and not a property of any clock. What it is not, each
by measurement: the clock divider path, which resolves every one of the six
rates exactly through one pre-divider; the iteration count; the sample size;
the payload volume; the caches, wait states or bus contention on anything
that could be moved; an interrupt storm, the one handler being fully
bracketed at 0.1%; resync churn, compaction or check failure, all counters
zero; and the system tick, at 100 microseconds against a 25.8 millisecond
period.

What would settle it is the core's own `DWT_LSUCNT`, which counts load and
store stall cycles directly - one firmware field, no probe, no debug
connector.

### Work that a torn-down session cannot take with it

A `bitbake` run was lost twice, and the second loss was expensive because
nothing survived to resume from.

**What happened.** The build was a child of the `wsl.exe` client. The
harness moved the command to the background on its own timeout, that task
later ended, the client went away and the build went with it. Two choices
made it unrecoverable rather than merely interrupted: its output was piped
into `tail`, so nothing was ever written to disk and a dead build looked
exactly like a working one; and it had been given `cleansstate` first, so
there was nothing part-built to continue from.

**What to do instead**, and this is now how the build is launched:

    setsid nohup bash <script> > <log> 2>&1 < /dev/null &

Its own session, no controlling terminal, stdio on files. The launching call
returns in under a second, so it never reaches a timeout and nothing is ever
moved anywhere; the build then survives the session ending, the harness
restarting and the conversation being summarized, because its whole state is
two files - a log and a one-line state file saying started or finished with
a code.

- **Never `cleansstate` before a run that might be interrupted.** Bitbake
  resumes; cleaning is what takes that away.
- **Progress goes to a file, never to a pipe.** `tail` on a long-running
  command writes nothing until it exits, so an interrupted run and a
  working one are the same empty file.
- The virtual machine can still be stopped underneath a detached process.
  `vmIdleTimeout` in `.wslconfig` governs that, and it needs a shutdown to
  take effect, so it is set when nothing is running.

**What this does NOT need to protect, and why.** Flashing the coprocessor is
already safe against an interruption by construction: stage, flash, gate,
confirm, with the pending state on disk, so a teardown between the flash and
the confirm reverts on the next boot with no code of ours needing to run.
The debug port works from Linux whatever the coprocessor is doing, so its
image is always replaceable. **The class that can actually destroy a board
is the one where Linux is both the tool and the target** - bootloader,
kernel, root filesystem, partitioning - because interrupting one of those
breaks the thing that performs the recovery. Those are the operations that
must never be started from a session that can be torn down, and each
board-modifying step is kept short, atomic, and preceded by a copy kept
aside.

### Two traps in the image build's own setup

Both were hit while getting the module built, and both report their cause
several layers away from where it is.

- **`setup-environment` **prompts** for a machine.** With none set it opens an
  interactive chooser; detached, with no terminal, the dialog is canceled
  and `MACHINE` becomes the literal string `Failed`. Bitbake then looks for
  `conf/machine/Failed` and reports "not a BitBake file". Nothing in that
  mentions a machine not having been chosen. Pin `MACHINE=portenta-x8`.
- **Sourcing it **replaces** `bblayers.conf` with a symlink** to the manifest's
  template, and that template adds the partner layers through
  `include bblayers-partner.inc` - a file which does not exist in this
  checkout. `include` is silent about a missing target, so
  `meta-partner-arduino` vanishes from `BBLAYERS`, taking both the
  `portenta-x8` machine and the `x8h7` recipe with it. What that looks like
  is `MACHINE=portenta-x8 is invalid` while `portenta-x8.conf` sits in the
  layer that is no longer listed.

  The `bblayers.conf.bak` the setup script leaves behind is **not** a usable
  copy: it spells the layer path out followed by a stray second backslash,
  which bitbake reads as a layer directory named `\` and refuses. A correct
  copy is kept at `~/bblayers.conf.good`, and the build script re-asserts it
  after sourcing, every time, because every sourcing clobbers it.

---

## 2026-12-02, later: the transport's own channel on hardware, and two defects it found in itself

Both halves of the status package were installed on the board and the four
checks written down for it were run. The channel works end to end. It also
reported something false on its very first package, which is the part of this
entry worth reading: the mechanism exists to stop one end acting on a stale
belief about the other, and as built it told the operator to act on one.

### What was installed, in the order the deploy script enforces

Driver first, because the peripheral modules talk to the coprocessor as they
unload, so that step needs the link it is about to break.

| | |
|---|---|
| nine bridge modules | driver `x8h7_drv.ko` 47376 bytes, sha256 `211bba489ec5ef16`, all nine verified by digest against the staged copies after the install |
| coprocessor firmware | `zephyr.bin` 43656 bytes, sha256 `c5328145c0de9fb8`, signed, staged, flashed with OpenOCD reporting `** Verified OK **`, gated and confirmed |
| then a corrected firmware | 43864 bytes, sha256 `43519b6ec904c7ad`, for the two defects below |

**The driver came up with the eight protocol parameters and the boot path's
own arguments**, `crc_enable=Y link_hz=12500000 exchange_bytes=1024`. The
clock is the drop-in's deliberate 12.5 MHz rather than the 25 MHz that had
been written at runtime before the reload, so figures here are not comparable
with the 25 MHz entries above.

**Which driver came up was settled by measurement, not by path.** 32
transfers carrying 32832 bytes is 1026 each, exactly the 1024 exchange plus
the two check bytes. The controller's counters reset with the reload, which
is also what explains the 3100 bytes per transfer read before it: that
average spanned a driver life that included the 4096 and 8192 experiments.

### The first three checks

**Patch 0018 is installable alone, as claimed.** With the new driver running
against firmware that predates the channel: `proto_packages 0`,
`proto_status` empty, `proto_epoch 0`, and the link carrying traffic with
`crc_errors 0`. The hook never fired because nothing sent on `0x0B`. The
driver's own epoch was drawn at probe - `proto_self_epoch 1369397533` - and
it announced once.

**After the firmware, both ends hold each other's identity.** The driver
reports the coprocessor's epoch and the coprocessor reports
`peer_epoch 1369397533`, which is the driver's own figure read back across
the wire rather than a second copy of it.

**The boot counter survives a reset and keeps counting.** This is the one
claim in the design that could not be checked by building, and it is now
measured. A debug session was opened and the core reset with no flash
written:

```
  before   epoch 2   restarts 1   packages 2
  after    epoch 3   restarts 2   packages 4   epoch_valid 1
```

`epoch_valid 1` is the part that matters: the store was found intact and the
count continued rather than restarting from one. So the backup registers do
survive the reset that reflashing this core performs, and the `ramoops`
finding above - that nothing in memory survives a reset here - is a fact
about the application processor's own memory and was never true of this
domain.

**A flash through `m7load.py` advances the counter by two, not one.** Read
off the tool rather than guessed at: `flash` runs OpenOCD twice, once to
program and once for an independent read-back, and that second invocation
ends `-c 'reset run'`. Both leave the new image executing. The first flash
landed on `epoch 2` and the second on `epoch 5`, which is correct arithmetic
for two boots each. An earlier explanation here blamed the release of the
bit-banged debug pins; the single-reset measurement above falsifies it,
because that session booted the core exactly once.

### The defect the channel found in itself

The fourth check was going to be a length disagreement provoked on purpose.
It fired on its own first, and for the wrong reason.

```
x8h7: coprocessor epoch 3, so it has restarted since this end last heard
      from it; anything cached about it is void
x8h7: the coprocessor is clocking 0 bytes an exchange and this end is set
      to 1024; set exchange_bytes to match or the link carries nothing
```

**The link was at that moment carrying 1026-byte transfers with no check
errors.** Following that instruction is what would have broken it. Two
causes, both in committed code:

- **`status_build()` reads the exchange length before there is one.** It is
  called before `x8h7_bus_start()` on purpose, so the announcement rides the
  first exchange rather than waiting to be asked - but the exchange structure
  is given its length inside that call, so the accessor returns 0 and the
  announcement carries `exchange_now 0`.
- **The corrected package was prepared and never sent.** The periodic build
  runs every second and marked a package due only when the measured rate
  moved. The rate had not been measured at all yet, so nothing marked it
  due, and the driver held the wrong value for the rest of the run. Proved by
  asking: a write to `proto_request` brought back the same package with
  `exchange_now 1024`, so the bytes had been right on the coprocessor all
  along and only the sending was missing.

Both are fixed in the second firmware. The length key is **left out** while
it is zero, which is what the format is for - an absent key says this end is
not reporting a length yet, and the driver only compares the key when it is
present, so no driver change was needed. And the periodic build now marks a
package due **when its bytes differ from the ones last prepared**, one rule
in place of a per-field trigger, so a correction leaves unasked.

Measured after the corrected flash, with the predictions stated before it was
written: `epoch 5`, `epoch_valid 1`, `restarts 3`, the held package carrying
`exchange_now 1024` with nothing having asked for it, `crc_errors 0` over 193
checked - and **no length warning after the restart line**, which is the
proof the announcement no longer carries the key, since a zero would have
warned again.

### The second defect: a report that threw away the distinction it exists for

The `proto` verb printed `peer_epoch_valid 0` about a driver that does not
send that key at all, which reads as the far end declaring its own epoch
untrustworthy. `struct links_peer` has carried a presence flag per field from
the start and the verb was consulting only one of them, so `peer_crc_policy`
said `unreported` while four numeric fields beside it said `0`. Now:

```
peer_epoch           1369397533
peer_epoch_valid     unreported
peer_rate_bps        unreported
peer_rate_gen        unreported
peer_exchange_max    65532
peer_exchange_now    1024
peer_crc_policy      unreported
```

Which is the truth: the driver sends three keys and not the other four.

### What is still not exercised

- **`rate_bps` has never appeared**, because it needs 4096 payload bytes
  through the frame layer and this session put about 40 across. `tools/linkbench.py`
  cannot drive it - it times the bridged converter, which this firmware does
  not serve, and it refuses by name rather than reporting a zero. It belongs
  with the bandwidth sweep that is owed anyway.
- **A length disagreement set on purpose.** The warning has now been seen to
  fire and to name both numbers, which is most of what that check was for,
  but it has not been fired by a real mismatch.

### And the deploy script reported failure on an install that worked

`kernel/deploy_x8h7_modules.py` installed all nine modules, reloaded them and
left the board correct, then **exited 1 with a traceback**. The channel read
timed out at its 600 second limit: `board.sudo()` reads to end of file, so
nothing at all is returned until the remote script exits, and a slow install
and a wedged one look identical from the host. The install had in fact
completed - digests on disk matched the staged copies and the loaded driver
carried the new parameters - so the tool's own report was the only thing
wrong. What a reader needs to know is that its failure is not evidence the
install failed; check the digests and the loaded parameters before undoing
anything.

---

## 2026-12-02, last: the controller stops transferring into a coprocessor that is not ready

**The fail-open is gone, and the counters are named for what they mean.** The
link had a rule that said: wait 2000 microseconds for the coprocessor to be
ready, then transfer anyway. What that failed into was an exchange clocked at
a coprocessor whose receive handoff was still occupied, so the earlier
exchange was overwritten before anything parsed it.

**The invariant this session adopted:** `rx_dropped` is to be **zero at every
clock rate**, not small at fast ones. A bound on the wait is a rate at which
this side chooses to lose data, and the fix for a drop is never to make the
receiver faster - that only moves the rate at which it starts losing, and a
faster controller moves it back.

### What was changed

| | |
|---|---|
| driver patch 0019 | the wait has no bound; if the coprocessor says it is not ready, no transfer happens |
| `flow_waits` -> `flow_pause` | transfers that found the coprocessor holding off and paused |
| `flow_asserts` -> `flow_holdoff` | times the coprocessor said it was not ready (firmware) |
| `flow_timeouts` | removed - there is no bound for a wait to hit |
| `flow_us` | removed - it summed a fixed 5 per `usleep_range(5, 10)`, so it reported a loop count wearing microseconds |

Driver `x8h7_drv.ko` 46192 bytes, md5 `2e830179b6f4077a`, 1184 bytes smaller
than the build before it. Coprocessor `zephyr.bin` 43864 bytes, sha256
`9505b86abafac7cb`, signed, flashed, gated, confirmed.

### The question an unbounded wait has to answer, measured rather than argued

An unbounded wait is only safe if a stuck hold-off can be cleared from
outside. The application processor owns this coprocessor's reset line, so the
question is whether a reset **releases** the flow line - and the pin is a
floating input while the core is reset, so that depends on the net's bias
rather than on the firmware.

The core was held in reset through the debug port and the pin read:

```
gpio-14  (                    |flow-ctrl           ) in  hi ACTIVE LOW
```

**High, which is the inactive level for an active-low line**, steady across
two seconds, and the same before and after. So the net is biased high, a
reset genuinely clears the hold-off, and liveness does not depend on the
transfer path giving up. Had it read low, a reset would have been the thing
that caused the hang rather than the thing that cleared it, and the bound
would have had to stay.

### The proof that the wait now honors a long hold-off

The `flowhold` verb asserts the line for a commanded number of milliseconds,
bounded at 5000 in the firmware - 6000 is refused with status 3, which is
correct and was worth meeting.

**Issuing the command from the host does not demonstrate anything**, and two
attempts that way measured nothing: a second secure-shell session costs more
than a second, so a 300 or 3000 millisecond hold had already expired before
the reads ran, and every read came back at the usual 15 milliseconds. The
third attempt built the request frame on the host, wrote it to the byte pipe
from a script **on the board**, and timed reads in that same script with
nothing in between:

```
commanding a 4000 ms hold-off, then reading straight away
  read  0    3996 ms
  read  1      15 ms
  read  2      15 ms
  ...
flow_pause 2 -> 3
crc_errors 0,  the link answers
```

**3996 of a commanded 4000 milliseconds.** The old driver would have returned
that first read in about 2 milliseconds and clocked the transfer anyway. One
transfer entered the wait and stayed in it for the whole hold; everything
behind it serialized on the bus mutex, which is why `flow_pause` advanced by
exactly one rather than by the hundreds of exchanges the window spans.

### Both ends afterwards

```
exchanges 148     thread_iters 148      <- every exchange serviced
rx_dropped 0      rx_oversize 0
short_exchanges 0 stalls 0              check_errors 0
flow_holdoff 151                        <- 148 completions + 3 commanded holds
flow_pause 3
```

`flow_holdoff` and `flow_pause` are a matched pair now, and the 151 is exact
arithmetic rather than a round number.

**`exchanges` against `thread_iters` is the detector that matters**, not
`rx_dropped`. `rx_dropped`'s own declaration admits the thread's clear races
the interrupt's set, so "a drop at that instant may be missed"; a zero from it
is not evidence of no loss. Every exchange must be serviced exactly once, so a
persistent gap between those two counts is the loss, and neither can hide it.

### What a zero in `flow_pause` does and does not mean

Before the hold test it read **0** while the coprocessor's `flow_holdoff`
read 10 of 10 exchanges. That is not the mechanism failing: at idle the
coprocessor collects a finished exchange in about 45 microseconds while the
controller starts one about every 400, so the line is already clear every time
it is read and pausing never becomes necessary.

So **back pressure does not engage at idle at all**, and "no timeouts observed"
was never evidence the fail-open was harmless. It engages under load, and
`flowhold` is how to engage it deliberately without a load rig.

### Still open after this

- **The receive handoff is one deep**, and that is now the only way an
  exchange can be lost: the line cannot retract an exchange the controller has
  already begun. `NEXT.md` carries what closes it - depth, with the line
  asserted while there is no free slot for the next completion.
- **The wait still polls** every 5 microseconds. The line is a GPIO, so an
  edge trigger and a wait queue would make the wake-up exact. Correctness item
  no longer; efficiency item now.

## 2026-12-03: the burst rule confirmed, and the slow-rung errors are one corner of length by clock

Two questions were asked and they came back with different answers. The burst
rule is confirmed on a second, independent axis. The slow-rung check errors
have nothing to do with burst count, and nothing to do with the clock on its
own either: they are an interaction between one length and one clock, and the
length is 256, the fallback.

No firmware was built and nothing was flashed for any of this.

### The burst rule, confirmed a second time

Three transfer lengths at one clock, chosen to hold the byte count inside 12
percent while the burst count spans 13 times. Wire time is subtracted at 0.64
microseconds a byte, which is 8 bits at 12.5 MHz, so what remains is the cost
that is not the clock.

| exchange | transferred | burst | bursts | measured | wire | not the clock |
|---:|---:|---:|---:|---:|---:|---:|
| 288 B | 290 | 29 | **10** | 856.3 us | 185.6 | **670.7 us** |
| 256 B | 258 | 6 | 43 | 842.9 us | 165.1 | 677.8 us |
| 260 B | 262 | 2 | **131** | 907.2 us | 167.7 | **739.5 us** |

**The residue is monotonic in burst count and not monotonic in length.**
Ordered by bytes it runs 677.8, 739.5, 670.7 - the middle length is the most
expensive, which no per-byte effect produces. Ordered by burst count it runs
670.7, 677.8, 739.5, in order.

The sharpest pair, and both of these had a full measurement window: **262
bytes took 907 microseconds where 290 bytes took 856.** A transfer 10.7
percent shorter took 5.9 percent longer; 28 fewer bytes cost 51 more
microseconds. That works out to about **0.57 microseconds per extra burst
event**, and it is the second confirmation the rule has had, on a different
axis from the 16384 to 16428 pair.

**The 256-byte row is a weak sample and is kept here only for its residue.**
Its window closed after 372 exchanges and 0.31 seconds against a 1.5 second
target, which is the `calibrate()` defect at `tools/linktable_board.py:409`
firing for the third run running. It only ever hits 256, because 256 is the
length already in force when a group starts, so establishing it is a no-op and
the calibration times something other than what it goes on to measure. Fixed
the same day, and the arithmetic is below.

### The check errors are one corner, and it is the fallback length

Each cell below is 500 writes from one writer, the length established and read
back before anything was timed.

| | 12.5 MHz | 4.166 MHz |
|---:|---|---|
| **256 B** | 0 of 500, then 5 of 501 (1.00%) | **238 of 501 (47.50%)** |
| **260 B** | 2 of 501 (0.40%) | 0 of 500 (0.00%) |

**Four bytes of length is the whole difference.** Three of the four corners
sit between nothing and one percent. The fourth is 47.5 percent. The 256-byte
cell at the fast clock was driven twice, once at each end of the run, to show
the dirty cell is the corner rather than the order the cells were driven in.

**The same corner reproduces, and the first figure of the day understated it:**
11.2 percent over 188 exchanges, then 42.66 percent over 504, then 47.50
percent over 501. The 188-exchange figure came from a window the calibration
defect had truncated.

**And 1024 bytes is clean at the dirty clock.** Five passes at 4.166 MHz,
1202 exchanges in total, **zero** check errors - while the writer count was
raised from 1 to 16 and the exchange rate held between 107 and 164 a second.
So the slow clock does not corrupt by itself, and the open question about the
32 MHz rung has been asking about the clock.

**Rate is not the mechanism either.** The clean 260-byte cell at 4.166 MHz ran
at 894 exchanges a second; the filthy 256-byte cell at the same clock ran at
610. The faster cell is the clean one.

### What the failing check field actually carries, which is the lead

The driver logs the field it received beside the one it computed, and those
two readings are what name the fault.

| received | what it means |
|---|---|
| `0000`, in 7 of 8 logged lines at the bad corner, and 72 of 106 in the run before it | the value the bus reads when nothing drives the line |
| `706F` `'po'`, `6F63` `'oc'`, `7365` `'se'`, `6E73` `'ns'`, `6C69` `'li'`, `5F61` `'_a'`, `6974` `'it'` | two printable characters, so the bytes are text from somewhere else |

A wrongly computed check value lands anywhere in 65536. Landing on zero in
seven lines of eight does not, and landing on readable text does not. `'po'`
and `'oc'` are both pairs out of **`epoch`**, which is the first word of the
announcement the coprocessor sends; `'li'` is a pair out of `epoch_valid`.

**So the last two bytes of the transfer are not reliably carrying the
coprocessor's computed check value at that corner.** Either nothing drives
them, or the announcement payload is sitting where the check field is read
from. Both readings say the fault is in where the field lands, and the
mechanism is at the far end, where this side cannot see it.

This bears directly on the change under consideration. The check field sits
**outside** the length the memory-access engine is given - the driver writes it
at `[exch]` and `[exch+1]` and then adds two to the length, and the
coprocessor's peripheral clocks its own two bytes beyond the count it armed.
Moving the field inside the armed length removes the two bytes that are
unaccounted for on both sides, so it is a cure for this class of fault and not
only a throughput change. That is now the stronger argument for it.

### The aborted 288-byte point was the fallback working, not a refused length

`ROW 288 4166000 aborted write_failed [Errno 90] Message too long` is what the
sweep recorded. The kernel log carries the whole sequence:

```
x8h7: exchange_bytes now 288
x8h7: exchange check field 00F1 does not match C4AE computed over 288 bytes, discarded (915 bad of 602928)
x8h7: exchange check field 0000 does not match 492B computed over 288 bytes, discarded (916 bad of 602929)
   ... eight more, 0000 in seven of the ten ...
x8h7: 8 exchanges carried nothing valid at 288 bytes, falling back to 256 (56 so far)
x8h7_pkt_enq failed with -12
x8h7_ui:------:x8h7_ui_write:ERROR:a 270 byte subframe does not fit an empty exchange
```

**The length was carried and then corrupted; the automatic fallback fired, and
the write that failed was a 270-byte subframe arriving after the length had
already dropped to 256.** So the message-too-long error is downstream of the
revert and says nothing about whether the rung can carry 288 bytes. A length
refused cleanly and a length that reverted under errors are different entries
in the envelope, and the sweep's `aborted write_failed` label does not tell
them apart.

### Back pressure engages on nearly every send under load

The plan named the flow-control counters as the thread to pull if the errors
turned out flat. The thread is readable, and what it says is a result rather
than a defect.

**`flow_waits`, `flow_timeouts` and `flow_us` are absent, by decision.** Patch
0019 removed all three and published `flow_pause` in their place. Asking for a
name that is not there reports the question rather than the link.

**`flow_pause` counts what it is documented to count, and this entry first
said otherwise.** `x8h7_flow_pause++` does sit above the `while` that polls
the line, which on its own would count every call. Patch 0015 put an early
return above it - the pin is read once, and a call that finds the line already
clear returns before the counter - and patch 0019 renamed the counter without
touching that guard. Reading only the hunk that did the renaming is enough to
get this backwards, and the source as it stands in the build tree is what
settles it.

**So back pressure is engaging almost always under load.** Measured over five
passes at 1024 bytes and 4.166 MHz, pauses against the transfers in the same
window: 603 of 604, 300 of 301, 164 of 166, 77 of 83, 43 of 48. The
coprocessor was asking this side to hold off before very nearly every send.

**That confirms what 2026-12-02 predicted and could not test.** It read 0 at
idle, and the note beside it said back pressure engages under load and that
load is where it has to be tested. It does, and this is that test. Nothing in
that entry needs taking back.

**What the counters do lack is a denominator.** Nothing published counts the
sends that did not pause, so a fraction has to be taken against `t_trx_n`,
which counts every transfer rather than only the sends. The 309329 against
602969 read at the start of the session is therefore a lower bound on the
hold-off fraction and not the fraction.

**One caveat this puts on the burst table above.** Those three points were
taken without reading the pause count, so how much of each residue is the
burst structure and how much is waiting for a coprocessor at a 32 MHz core
clock is not separated. The ordering stands and the 262-against-290 pair still
has a shorter transfer costing more time; what is not established is that 0.57
microseconds is the price of a burst event rather than of a burst event plus
its share of a hold-off. Adding `flow_pause` to the sweep's snapshot is one
line and would settle it.

### How it was driven

The driver publishes the length at `exchange_bytes` mode 0644 and the clock at
`link_hz`, so every cell above is two sysfs writes, a block of writes to
`/dev/x8h7_ui`, and the deltas of `crc_errors`, `crc_checked`, `t_trx_n`,
`size_reverts` and `flow_pause` either side. The received and computed fields
were taken from the kernel log and tallied. Nothing in `sweep_log.csv` or any
`measured_<N>MHz.md` was touched, because the rung is still unsorted.

**One instrument note for whoever repeats this.** Concurrent writers to the
byte pipe at 1024 bytes do not pack - they fail. Completed writes fell from
600 at one writer to 48 at sixteen, each thread stopping at its first error,
and the exchange rate never rose above 164 a second. The claim at
`tools/linktable_board.py:347` that several writers pack 6.67 subframes an
exchange was measured at 16384 bytes, so it is a statement about that length
rather than about the mechanism, and every payload figure taken with several
writers at a short length needs re-reading in that light.

### The measured window is now the window that was asked for

**The defect was a mean of eight.** `calibrate()` drove eight writes, timed the
block, and divided by eight to get the cost of one write. A write blocks for
about a millisecond; the first one after a clock change carries the cost of the
change and can block for tens of milliseconds. One such write inside a mean of
eight moves the estimate by most of its own length, and the count the run was
then given was short by that factor. At 4.166 MHz it calibrated 7.94
milliseconds a write against an actual 1.37, asked for 188 writes where the
window wanted about a thousand, and closed in 0.26 seconds of a requested 1.5.
A warm-up block already ran before the calibration and did not help, because
the transient outlasts eight writes.

**Three changes, and the third is the one that makes the estimate stop
mattering.**

| | |
|---|---|
| a discard | `CAL_DISCARD` writes are made and not timed, so the writes carrying the clock change are not sampled |
| the median | `CAL_SAMPLES` writes are timed individually and the median is taken, so one slow write moves the estimate by nothing rather than by its own length |
| a deadline | `drive()` takes a `time.monotonic` value past which no write is started, so the count is only an upper bound and the clock ends the point |

With a deadline the calibration only has to be in the right order, which is
why the headroom is applied in one direction and why an unresolvable write now
asks for the cap rather than the floor. `MAX_WRITES` went from 20000 to 400000
for the same reason: at the fastest clock and the shortest length 20000 writes
is worth well under the window, so it would have closed those points early
in exactly the same way and just as silently. A point that still ends on the
cap now prints a line saying so, which is what was missing - three runs
produced short rows that looked like every other row.

**Measured on hardware, the same point before and after:**

| point | before | after |
|---|---:|---:|
| 256 B at 12.5 MHz | 372 exchanges, 0.314 s | **1250 exchanges, 1.504 s** |
| 256 B at 4.166 MHz | 188 exchanges, 0.257 s | **864 exchanges, 1.504 s** |

**And the gate was proved by planting the defect it exists for.**
`tools/linktable_board.py --selftest` runs with no board and no link: the pipe
is pointed at an ordinary file, and nine samples of one millisecond with one of
fifty are fed through a replaced clock. Reverting the median to a mean makes it
fail by name, asking for 931 writes where the median asks for 6000 - a 6.4
times underestimate, the same shape as the 188 against a thousand that the
real defect produced. Five further checks exist to show the deadline still
stops a run, for one writer and for four.

**`flow_pause` is in the snapshot now**, differenced over the same window and
printed as a comment line rather than a `ROW` column. A new column would make
the host refuse to append to `sweep_log.csv`, since it guards on column order,
and restarting the log is not a side effect a counter should have. It becomes a
column when something else is already retaking the table. The first two points
it produced: **1248 pauses in 1250 sends** at 12.5 MHz, **719 in 864** at
4.166.

**One thing the longer window shows about the bad corner.** At 256 bytes and
4.166 MHz over a full window it gave 59 errors in 864 exchanges, 6.8 percent,
against 42.66 and 47.50 percent from the driven runs earlier the same day and
11.2 percent from the truncated one. The corner reproduces every time and the
other three corners stay clean, so its existence is not in question, but its
magnitude moves by a factor of seven between runs and no figure quoted for it
should be read as a rate.

### Where this leaves the change

- **The burst half is confirmed** and keeps its justification: the residue
  orders with burst count, and a shorter transfer measurably costs more time
  when it is cut into 13 times as many bursts.
- **The error half is answered and it is not burst count.** The errors do not
  order with burst count, with length, or with rate. They are one corner, and
  the change addresses that corner for a different reason - the two check
  bytes that sit outside the transferred length on both ends are where the
  fault appears.
- **The 256-byte fallback is the length that fails.** Every check-error run
  recorded on 2026-12-03 used it, which is why this looked like a property of
  the slow clock for a day. Moving the fallback is already in the change, and
  it is now the part with direct evidence behind it.
- **Still unexplained:** why that corner and not the three beside it. That
  needs the coprocessor's arming path, which this side cannot see.

## 2026-12-03, last: the 32 MHz rung carries all nine lengths, and the corner above did not survive a reset

The rung was open because it "answers nothing while its wire stays healthy".
Swept with a coprocessor reset before each length, it carries **every length
to 65532 bytes** at every clock from 6.25 to 16.67 MHz, with one check error
group in 46 points. The open item was not the rung.

`sweep_32MHz.csv` and `measured_32MHz.md`, 46 points over 9 lengths and 6
clocks, coprocessor core clock 32 MHz, firmware 0.1.5 running.

### How it was taken, because the method is the finding

One **reset over the debug port per length**, then this end moved to the
length the far end came up at, then the six clocks. The reset costs no erase
cycle; the image in flash is untouched.

That is not tidiness. A single sweep cannot cross the length axis at this
rung: once a group has been exercised the coprocessor stops answering - both
ends read the same length, the clock is one the rung carries, no check fails,
nothing resyncs, and every verb times out - and the lengths after it then
report as lengths the rung refused when they were never asked. Three
consecutive attempts earlier the same day lost six, six and three lengths that
way, and each time the loss read as an envelope boundary.

**Every point ran its full window.** All 46 carry `window_end=deadline`;
none ended on the write cap. The windows ran 1.50 to 1.73 seconds against a
1.5 second target, the spread being the long lengths, where one exchange at
65532 bytes and 6.25 MHz is 84 milliseconds and the deadline can only be
checked between writes.

### Check errors, in the exchanges checked

| exchange bytes | 6.25 | 8.33 | 10.0 | 12.5 | 16.67 | 25.0 |
|---:|---|---|---|---|---|---|
| 256 | **10 / 1304** | 0 / 1568 | 0 / 1663 | 0 / 1807 | 0 / 1954 | 0 / 2260 |
| 512 | 0 / 805 | 0 / 899 | 0 / 960 | 0 / 962 | reverted | — |
| 1024 | 0 / 441 | 0 / 513 | 0 / 558 | 0 / 615 | 0 / 676 | reverted |
| 2048 | 0 / 227 | 0 / 265 | 0 / 289 | 0 / 319 | 0 / 355 | reverted |
| 4096 | 0 / 107 | 0 / 123 | 0 / 132 | 0 / 146 | 0 / 163 | reverted |
| 8192 | 0 / 58 | 0 / 68 | 0 / 74 | 0 / 80 | 0 / 90 | reverted |
| 16384 | 0 / 28 | 0 / 32 | 0 / 34 | 0 / 38 | 0 / 42 | reverted |
| 32768 | 0 / 15 | 0 / 16 | 0 / 17 | 0 / 18 | 0 / 14 | 0 / 17 |
| 65532 | 0 / 8 | 0 / 9 | 0 / 9 | 0 / 10 | 0 / 11 | reverted |

**Ten errors in the whole sweep, all in one cell, and that cell is the first
point of the first group.** Not the slowest clock as such - every other length
is clean at 6.25 MHz. It is the first measured point after a reset, which is
the warm-up position the clock-order option was added to separate from a rate
effect. One cell is not enough to call it, and it is the cell to watch.

### The boundary is 25 MHz, and it is a revert rather than corruption

Every length above the fallback except 32768 **reverted** at 25 MHz, and the
sweep then recorded `write_failed [Errno 90] Message too long`: the length
dropped to the fallback and the write already prepared no longer fitted. 512
reverted one rung lower, at 16.67 MHz. So the refusal is the length not
holding at that rate, not bytes arriving wrong - the check counts above are
zero right up to the point where the length goes away.

**32768 bytes carried 25 MHz where 16384 and 65532 did not**, which no
monotonic story covers and is recorded rather than explained.

### Wire rate, megabytes a second, and the burst rule a third time

| exchange bytes | burst | 6.25 | 12.5 | 16.67 |
|---:|---:|---:|---:|---:|
| 512 | **2** | 0.275 | **0.329** | reverted |
| 1024 | 27 | 0.301 | 0.419 | 0.461 |
| 2048 | 25 | 0.309 | 0.434 | **0.483** |
| 4096 | **6** | 0.291 | 0.398 | 0.443 |
| 8192 | 17 | 0.313 | 0.432 | **0.490** |
| 16384 | **6** | 0.296 | 0.406 | 0.451 |
| 65532 | 31 | 0.304 | 0.419 | 0.466 |

**The length axis shows the burst effect on its own, at a fixed clock.** At
16.67 MHz the two lengths whose transferred size factorizes to a burst of 6
sit below both of their neighbors - 4096 at 0.443 between 2048's 0.483 and
8192's 0.490, and 16384 at 0.451 between 8192's 0.490 and 65532's 0.466 -
while every length with a burst of 17 or more is above 0.46. 512, at the worst
possible burst of 2, is 21 percent below 1024 at 12.5 MHz despite being half
the length. Three independent confirmations now: the 16428 pair, the
three-length residue at one clock, and this.

### The correction, and it is to this day's own conclusion

The entry above narrowed the check errors to one corner of length by clock and
said 256 bytes at 25 MHz was a boundary. **That cell is clean here.** Same
length, same requested clock, same firmware: **623 bad of 2179 then, 0 of 2260
now.**

What differed is the coprocessor's state. The earlier figure was taken on a
part with fourteen hours of uptime and dozens of reverts behind it, and with
the sweep parking at 25 MHz between every point; this one was taken on a part
reset seconds earlier, parking at 12.5 MHz. So **the error rate at a cell is
not a function of length and clock alone**, and a corner measured without
controlling for how long the far end has been running is not yet a property of
the rung.

What stands from the earlier entry: the received check field carrying `0000`
and announcement text, which says those two bytes are not reliably where the
driver reads them; and the burst residue, which this sweep strengthens. What
does not stand: that length 256 by clock is the axis the errors follow. The
4.166 MHz measurements are not contradicted, because that clock is below this
sweep's range and was not retaken.

**The practical rule this leaves:** reset the coprocessor before a point that
is going to be quoted, and record that it was reset. An uncontrolled hours-old
part is a second independent variable, and this bench has now spent a day
reading it as the first.

## 2026-12-03, after the flash: 0.1.6, the single fallback on hardware, and the cell that will not settle

Firmware 0.1.6 built, signed, staged, flashed, gated and confirmed. `whoami`
answers `portenta-x8-m7 fw 0.1.6` and the part reports 32 MHz. The flash ran
through `tools/m7load.py flash`, so `tools/linkpair.py` gated it.

### The change is verified directly, and this is the result that matters

A coprocessor reset, the operation that under 0.1.5 left the link silent and
every verb unanswered:

```
=== resetting the coprocessor over serial wire debug
=== does the identity verb answer now
    portenta-x8-m7 0.1.6
=== what the far end reports about itself
    epoch 130
    exchange_now 256
```

**`exchange_now 256`** - the far end now comes up at the fallback, and the
verb answers at once. Under 0.1.5 the identical reset came up at 1024 against
a driver holding 256, and then nothing was clocked, no check failed, nothing
resynced and every verb timed out. Three sweeps read that as the rung refusing
six, six and three lengths.

### The sweep is unchanged, which is the expected result

52 rows, all nine lengths, every row `fw 0.1.6`, every measured point
`window_end=deadline`. The wire rate is the same table as 0.1.5 to the third
decimal at most cells - 0.490 MB/s at 8192 bytes and 16.67 MHz in both runs,
0.443 and 0.451 for the two burst-6 lengths in both.

That is what should happen. The single fallback state changes **recovery**,
not steady-state throughput: it decides where the two ends land after a reset,
a reboot or a revert, and none of those happen inside a measured window. A
sweep that had moved would have meant the change did something it was not
meant to do.

**And the burst effect reproduced across a firmware change**, to the same
figures: at 16.67 MHz the two lengths whose transferred size factorizes to a
burst of 6 sit below both neighbors, 4096 at 0.443 against 2048's 0.483 and
8192's 0.490, and 16384 at 0.451. Two independent runs on two images.

### The correction, and it is to this morning's correction

The 256-byte, 25 MHz cell has now been measured three times:

| run | coprocessor | check errors |
|---|---|---:|
| the first sweep, no reset, parked at 25 MHz between points | 14 hours uptime | 623 / 2179 |
| the 0.1.5 sweep, reset before the length | seconds old | **0 / 2260** |
| the 0.1.6 sweep, reset before the length | seconds old | 625 / 2090 |

**Two runs with an identical method and a freshly reset part disagree
completely.** So the reading written this morning - that the error rate
follows how long the far end has been running - is not supported either. It
was one data point, and the next run at the same cell with the same method
went back to 29 percent.

What the three runs actually establish: **the cell is bimodal.** It returns
either nothing or about 29 percent, and neither firmware version, nor the
reset, nor the park rate separates the two outcomes. That is the soft rate
boundary this bench recorded weeks ago, and the honest position is that the
cause is open and the cell is not a reliable measurement of anything yet.

**This is the second claim about this one cell to be withdrawn in a day.** The
first said length by clock was the axis; the second said far-end uptime was.
Both were single-run inferences at a boundary, and a boundary is where
single-run inferences are worth least. The rule that survives is the earlier
one: a point at a boundary needs repeating before it is quoted, and the
repeats belong in the record next to each other.

Note also that the **16.67 MHz boundary moved**: 1024 bytes carried it on
0.1.5 and reverted on 0.1.6, while 512 reverted on both. Same scatter, at the
other boundary, and the same conclusion - the edge of the envelope is a band
rather than a line, and one run cannot place it.

### Still open after this

- **The driver module on the board is unchanged.** Patch 0021 is in the tree
  and in the recipe, not in the running `x8h7_drv.ko`, so a revert does not
  yet return the clock with the length. It needs a build in the Yocto tree and
  a module reload, and the reload wants a healthy link.
- **`tools/x8h7-params.conf` is not installed on the board.** It now pins
  `exchange_bytes=256` on the `insmod` line, which is what closes the reboot
  trap left by flashing one half; until it is copied and `systemctl
  daemon-reload` is run, a reboot loads the driver at the length its build
  compiled in.
- **Why 32768 bytes carries 25 MHz where 16384 and 65532 do not.** Recorded
  twice now, unexplained both times.

## 2026-12-03, last: "stops answering" caught in the act, and it is a deadlock already thought fixed

The rung's open failure was described as the link going silent while its wire
stayed healthy. Caught with a watcher running rather than read minutes later,
it is not silence and not the transport: **exchanges complete and pass their
check while nothing at all comes back.**

### The vector, sampled every second through the transition

| reading | value in the fault | what it rules out |
|---|---|---|
| flow-control pin | `hi` on an active-low line, so **clear**, for 30 consecutive exchanges | the far end is not holding this side off - and if its thread had stopped, the receive ring would fill in two exchanges and `arm_or_park` would assert it |
| `t_trx_n` | climbing, 206 to 236 | transfers are happening |
| `crc_checked` | climbing in lockstep with `t_trx_n` | every exchange completes and passes its check: arming, the memory-access engines and the check unit are all working |
| `crc_errors` | frozen at 31 | nothing is arriving wrong |
| `size_reverts` | frozen at 3 | no length is being abandoned |
| `flow_pause` | frozen at 51 | the controller never entered its wait |
| `proto_epoch` | frozen at 144 | the far end has not restarted |
| `proto_packages` | frozen at 8 | **nothing is arriving from the far end** |
| `rate_gen` | frozen at 1 | its announcement is not being regenerated |
| the identity verb | times out every time | and nothing is replying |

**So the far end is clocking empty superframes.** An empty frame is legitimate
traffic in either direction and passes the check, which is exactly why this
fault is invisible from this side: every counter a sweep reads says the link is
healthy.

### Two readings that were wrong, and how they died

- **A held flow-control line.** The structural case was real - the release,
  `xchg_rx_release`, is reachable only after a parsed exchange, and every
  `continue` in `slave_loop`'s stall path passes above it - but the pin reads
  inactive throughout, a write completes in zero seconds, `t_trx_n` advances
  and `flow_pause` never moves. Ruled out by measurement.
- **A restart loop.** `proto_epoch` is a boot counter the far end keeps in
  registers a reset does not clear, so the 141, 142, 144 climb was counting
  the resets taken during this session. Three notices, three resets.

Both died the same way: taken on a healthy idle link, minutes after the fault,
with a reset in between. A watcher that samples the whole vector every second
and prints only on change is what separated them, and it is the instrument this
failure needed from the start.

### The ring is not leaking, and that was worth proving

`x8h7x_tx_claim` and `x8h7x_tx_built` have exactly one caller each. `tx_full`
increments in one place and decrements in one place, inside the arming path
under `if (x->tx_full != 0u)`, so every arming drains a built slot and an
arming with nothing built re-arms the same slot with a zeroed header. A claim
that is never followed by a build leaves `tx_fill` where it was, so it costs
nothing. There is no unbalanced path to find.

### What the firmware already says about this exact state

The comment at the build site in `m7/src/x8h7_slave.c` describes the state
measured above, in these terms: one undeclared-payload frame counted as
occupancy filled the ring's single spare slot, `tx_waiting` then reported
nothing waiting, no request for a clock went out, nothing was clocked, no
completion freed a slot, no exchange published a receive slot, and the thread
ran no further pass - "measured on the board at a 32 MHz core clock and a
25 MHz bus, where the link stopped with both rings idle, the flow line clear
and the request interrupt frozen."

That is this failure, at this rung, on this bus rate, with the same three
observations. **It was found, explained and fixed, and it has come back** - so
there is a second way into the state and the fix closed one of them. The cure
there was to declare a built slot only when it holds payload; whatever remains
is a different route to both rings idle with no clock being asked for.

### Why the next step cannot be another reading

Every counter that would separate the remaining candidates - `tx_full`,
`tx_free`, `tx_blocked`, `tx_high`, `tx_empty`, the thread's own iteration
count - is published by the `wire` verb, **and the fault is that no verb is
answered.** The instrument sits downstream of what it measures. The debug port
is no help either: opening it resets the part, so connecting destroys the state
being asked about.

Read after a reset, those same counters are all healthy: `tx_depth 2`,
`tx_full 0`, `tx_free 1`, `tx_high 1`, `tx_blocked 0`, `rx_depth 2`,
`rx_free 1`, `stalls 0`, `arm_failures 0`. Which says only that the state is
reachable and not where it comes from.

So what this leaves is not a hypothesis to test but two things to build: a way
for the far end to report its transmit state without needing the transmit path,
and a bound on how long it may sit unable to send before it restarts itself.
The restart is already observable, because `proto_epoch` counts them.

### The route in, found by reading, and closed

The application processor owns the clock. The coprocessor cannot send when it
likes: it raises a request line, and the other end then clocks an exchange in
which both directions cross at once. So a reply leaves this side only by
raising that line and waiting to be clocked, or by riding an exchange the other
side started anyway.

Raising the line happened **only at the bottom of a pass**, and a pass begins
only when an exchange completes. On a quiet link with the line already down,
those two facts close a circle: a reply that becomes ready can never be
announced, because asking for the wire is the last step of work that only
starts once something has already been sent. A hand that goes up only when
called on, and is called on only when it is up.

The idle timer does wake the thread every 50 milliseconds, but when it finds
nothing wrong it returns to sleep immediately - and that path never asked
whether this side had anything to say. **It asks now**, and raises the line if
the answer is yes. That is the fix, and it is four lines.

The ring was audited on the way and is not leaking: `x8h7x_tx_claim` and
`x8h7x_tx_built` have one caller each, `tx_full` has one increment and one
decrement, and the decrement sits in the arming path under `if (x->tx_full !=
0u)`, so every arming drains a built slot and an arming with nothing built
re-arms the same slot with a zeroed header. A claim never followed by a build
leaves `tx_fill` where it was and costs nothing.

### A bound, so this can never again need a person

`X8H7_MUTE_LIMIT` is 200 wake-ups of the 50 millisecond idle timer, so about
ten seconds of holding a reply with no way to announce it. Past that the part
stores a reason in a backup register the reset cannot clear and restarts
itself. Ten seconds is far longer than any legitimate wait - a reply is built
and announced inside one pass - and short enough that a bench session does not
lose an afternoon.

**A deliberate hold is excluded, and that matters more than the bound.** While
this side holds its own flow-control line the other side is supposed to wait
with no deadline, so a watchdog that fired during one would break the property
the hold exists to test. The verb that takes a hold happens to cap at 5
seconds against this 10 second limit, which is two unrelated constants not
colliding rather than a reason, so the exclusion is written down instead.

### Both directions of the watchdog were measured, not assumed

With a planted build - the limit lowered to 2 seconds and the deliberate-hold
exclusion bypassed - a 4 second hold produced:

```
restart    could not announce a waiting reply
uptime     0d 00:00:15
```

So the whole chain works: the counter reached its limit, the reason reached a
register that survived the reset, startup read it back, and it arrives in the
**identity reply** - which is the only place it can, because the fault is that
no verb is answered, and the identity reply is the first thing anybody asks
for after a restart.

With the plant removed, the same 5 second hold left uptime growing from 14 to
37 seconds with `flow_holdoff` at 44 and the reason still "an ordinary start":
the hold happened and the part did not restart. A watchdog that had only been
seen not to fire would be worth nothing.

### Soaking overnight at the one rate inside both parts' timing

Started 2026-12-04 06:09 as a transient unit, `x8h7-soak`, logging to
`/var/log/x8h7-soak.log` once a minute.

| | |
|---|---|
| exchange length, bytes | 2048, established on both ends over the verb before the soak starts |
| link clock, MHz | 12.5 |
| why this clock | the only rate inside the published timing of BOTH parts - `docs/timing.md` closes the pair at about 16.4 MHz typical and 14.7 worst case, and 12.5 is the fastest the divider makes below that. It is also the fallback clock, so the link soaks at the rate it recovers to |
| why this length | 319 exchanges with no check error in the 32 MHz sweep at 0.434 MB/s, the highest exchange rate of the long lengths - and more exchanges is more chances for a rare fault |

First two minutes: 9901 writes with **no** write failures, 20410 exchanges all
checked, check errors flat at the 41 the day's experiments left behind, no
reverts, epoch steady, the verb answering. About 165 exchanges a second, so a
night is roughly five million.

**The soak does not set the length, and the first version did.** Writing this
end's `exchange_bytes` moves one end only; the far end is commanded over the
byte pipe, so a length written on one side alone is a mismatch that reverts
the link within seconds - which is what the first attempt did, two seconds
after starting, to the very link it was meant to soak. The host establishes
the length and the soak reads what is in force, resizing its writes if the
link reverts during the night rather than failing every write until morning.

## 2026-12-04 - the two ends disagreed about the superframe region, and it would have cost a whole sweep

Found on the host while finishing `tools/linktable.py` for the aligned length
ladder, before anything was deployed. Not a measurement on the board: an
arithmetic contradiction between the two trees, walked out on paper and then
checked by script.

### What was wrong

The check field moved from two bytes past the transferred length into the last
word inside it. Four bytes of every exchange therefore stopped being available
to the superframe, and the quantity that says how much a superframe may use
was written out in four separate places in the driver:

| site | what it subtracted | what it should |
|---|---|---|
| `x8h7_pkt_enq`, the packing bound | the 4-byte header | header and check word |
| the guard just before sending | the 4-byte header | header and check word |
| that guard's own message | the 4-byte header | header and check word |
| the receive-side oversize test | the 4-byte header | header and check word |

All four were right while the check rode outside the length. None of them
followed it inside.

The coprocessor's two region sites were already correct, and for an
instructive reason: its build side subtracts both terms explicitly, while its
receive side subtracts only the header because the count it reads off the
peripheral's transfer-size register **already excludes the check word** - the
engine was never programmed to move it. Two different derivations of one
number, which is what made the comparison below able to fail at all.

### What it would have done

The enqueue accepts a subframe while `packed + 4 + size < exch - 4`, so
`hdr->size` reaches `exch - 5`. The coprocessor refuses anything above
`exch - 8`. The band between is three bytes wide, and the largest write at
every length in the ladder lands squarely in it:

```
exchange    write      hdr   co_max   margin  verdict
     256      247      251      248       -3  REFUSED BY THE COPROCESSOR
     512      503      507      504       -3  REFUSED BY THE COPROCESSOR
    1024     1015     1019     1016       -3  REFUSED BY THE COPROCESSOR
    2048     2035     2043     2040       -3  REFUSED BY THE COPROCESSOR
    4096     4075     4091     4088       -3  REFUSED BY THE COPROCESSOR
    8192     8155     8187     8184       -3  REFUSED BY THE COPROCESSOR
   16384    16315    16379    16376       -3  REFUSED BY THE COPROCESSOR
   32768    32635    32763    32760       -3  REFUSED BY THE COPROCESSOR
   65536    65275    65531    65528       -3  REFUSED BY THE COPROCESSOR
```

**An oversize superframe is refused whole, not clamped**, which is a decision
recorded earlier in this file and the right one - clamping marked a mismatched
exchange valid and hid the only evidence a disagreement existed. The cost here
is that every subframe in the superframe is lost, including the ones that fit.
So the link would have exchanged its bytes at every point of every rung, the
wire rate would have looked plausible, and the payload would have been zero,
with an oversize counter on the far end as the only sign.

After the fix the same walk leaves one byte of margin at every length. That
byte is the driver's strictly-less test, documented in `linktable_board.py`
since 2026-12-02 as a property of the test rather than of the wire.

### What was changed

- **`X8H7_REGION_BYTES(exch)` in the driver's header**, used at all four
  sites. One definition, because four statements of one rule is what drifted.
  Patch 0022 regenerated from the real post-0021 source, now 230 insertions
  across 22 hunks; the module builds at 48066 bytes.
- **`write_len` in `tools/linktable_board.py`** budgets from
  `size - 4 - 4` where it budgeted from `size - 4`, and `wire_per` is the
  exchange length rather than the exchange plus two.
- **`tools/linkpair.py` gained the pair that was missing when it was needed**:
  the region at the fallback, computed by each end's own route. It reports 248
  from both. Planted the other way - the check word taken back out of the
  driver's macro - it refuses.

### The gate could not have caught it, and now can

`linkpair` reported "both ends agree" on seven constants while this was in the
tree, because the region was not one of them. Every constant agreed and the
arrangement built from them did not. The lesson is the same one this file has
recorded about word lists and about value scans: **a comparison is evidence
only about the quantities it was given**, and a derived quantity has to be
compared as well as its terms.

### And the comparison found a wrong answer in its own arithmetic

When the region pair was first added it printed `coprocessor 248  host 256` -
the right verdict through a wrong figure. `evaluate` in `linkpair.py` split an
expression at the **first** operator and nested the rest to the right, so
`a - b - c` meant `a - (b - c)`. With both subtracted terms equal to 4 that is
`a` exactly, so the host side read as the full length.

Nothing in either tree had two same-level subtractions until the region macro
did, which is why a parser whose docstring says it declines rather than
guesses had been guessing undetected. It now splits at the **last** top-level
operator, lowest precedence first, and the selftest carries thirteen
arithmetic cases with no tree in them - including `256 - 4 - 4 = 248`,
`100 - 4 * 5 = 80` and `(256) - (4) = 252`, the last because the outer
characters of that expression are parentheses and are not a pair.

### Also changed in the same pass, for the aligned ladder

- **The ladders end at 65536 rather than 65532.** The old top was the largest
  whole number of words that left room for a check field outside the length.
  Rows in `sweep_log.csv` carrying 65532 were taken with a different
  arrangement on the wire and are not the same point.
- **`WIRE_EXTRA` is 0.** Kept as a name rather than deleted, so the rows taken
  at 2 have something in the tree that says what the 2 was.
- **`--sizes burst` is retired and refuses by name.** The matched ladder
  `[308, 1052, 4152, 16428, 65532]` existed to hold the controller's burst
  still while the length moved; every length in both default ladders is a
  whole number of 32-word bursts now, so there is nothing left for it to hold.
  A line out of a shell history would otherwise sweep the round lengths while
  the operator believed otherwise.
- **The `burst` column is in bytes, and that is what shows the word width.**
  The controller's search returns 32 words at 256 bytes whether a word is one
  byte or four. Only the byte figure distinguishes them: **128 means the
  32-bit width took, and 32 means it did not.** The pre-change figures are
  kept as selftest cases so a row written before today can still be explained
  by the current file - 6 at 256, 2 at 512, 27 at 1024, 6 at 4096 and 16384,
  31 at 65532.

## 2026-12-04 - the word change on hardware, and the length negotiation it broke

Firmware 0.1.7 and driver patch 0022 deployed together. The link runs at
32-bit words with the check field inside the transferred length, and the
fallback measures clean at all six bus clocks. Lengths above the fallback
cannot be established, for a reason that turns out to be the point of the
day: **the negotiation only ever worked because the coprocessor's mismatch
detector was dead.**

### Why a version number was spent

0.1.6 and 0.1.7 cannot talk to each other at all - the word width, the check
field's position and its polynomial all differ - so two images that cannot be
paired must not report the same version, whatever a digest could tell apart
afterwards. This is not the bump the standing rule reserves for the image that
carries the slow core clocks; 24 MHz and below are still unswept.

### Five unit errors, and the hardware found the ones the compiler could not

The four found on the host a day earlier were all inside one tree. These
needed the board.

| where | the figure | what it did |
|---|---|---|
| the engines' burst length | a literal `1` | in bytes, not elements. `1 % 4 != 0`, so `dma_config` was refused, `configure_dma` returned `-EIO`, and the part came up with nothing armed |
| `arm->len` | `exchange_words - 1` | fed to the transfer-size register (words, right) AND to the engine reload (bytes, four times short) |
| the `exch` verb | the host's byte count | passed to a call whose own comment says it takes words |
| the `exch` reply | `max`, `fallback` | printed from word-counted constants beside an `in_force` in bytes |
| the `wire` verb | `payload_bytes`, `declared_cap` | the region without the check word: 252 where it is 248, 65532 where it is 65528 |

**The burst one is the instructive failure.** It left the part running, in
Zephyr's idle thread, with every fault status register at zero, raising no
request and driving nothing. The controller read 252 zero bytes every
exchange and reported a check field of `00000000`. That number is what cracked
it: CRC-32/MPEG-2 over 252 zero bytes is `0x7065399A`, computed on the host
against the published algorithm, and it is exactly what the driver said it
expected. So the received buffer was not corrupt - it was empty, and the
question changed from "which parameter is wrong" to "why is the far end
silent".

**And the renaming guard has a hole worth naming.** Renaming
`x8h7x_exchange_size` to `x8h7x_exchange_words` made the linker enumerate four
callers. `arm->len` is a struct field, so no link step could name it and it
survived that pass; it was found by reading the arming function. It is
`arm->len_words` now, with the byte conversion done once and named.

### What the fallback measures, and the burst is the proof the width took

480 MHz core, 256 bytes, six bus clocks, 1.5 s a point:

| requested clock, MHz | payload bytes a second | check errors of exchanges |
|---:|---:|---|
| 6.25 | 501,653 | 0 of 3,145 |
| 8.33 | 618,993 | 0 of 3,878 |
| 10.0 | 696,997 | 0 of 4,367 |
| 12.5 | 789,668 | 0 of 4,947 |
| 16.67 | 941,984 | 0 of 5,901 |
| 25.0 | **1,142,203** | **0 of 7,155** |

*Measured as:* payload bytes the controller's driver counted, divided by the
timed window; errors as the driver's own `crc_errors` over `crc_checked`.

Two things in that table. The `burst` column reads **128 bytes** where it read
6 at this length, and 128 is only reachable at a 32-bit word - the
controller's search returns 32 either way and only the byte figure
distinguishes the widths, so that column is the proof the width took. And
**25 MHz is clean**, where this exact cell was the bimodal one on 2026-12-03:
623 of 2179 bad, then 0 of 2260, then 625 of 2090. One run is not a
resolution of that, but it is the first clean one.

### The check field fires in both directions, which it had never been seen to do

Three things about it changed at once - offset, width and polynomial - so a
zero error count proved nothing. Both halves are now seen to count:

- **The controller's half** counted 13,492 bad exchanges during the deploy
  window, when the coprocessor's check unit was compiled out and appended
  nothing. Its computed value was confirmed by hand against the published
  algorithm over the bytes actually received.
- **The coprocessor's half** counted 31 bad blocks when the two ends were
  deliberately put at different lengths. It had counted none before that
  morning, for the reason below.

And the fallback round trip: a length written on the controller alone made
both ends return to 256 unaided, with `size_reverts` moving on each and no
reset. That path failed on 2026-12-03 and is the one this change touches most.

### The finding: the negotiation depended on a broken detector

Both the setup of the coprocessor's check unit and its error counting were
guarded on `X8H7_CHECK_FIELD == X8H7_CHECK_FIELD_CRC16` while
`X8H7_CHECK_FIELD_CRC32` was selected. The two failed differently and that is
why both survived:

- With the **setup** compiled out the unit was off, the controller saw a check
  word of zero, and the link did not work at all. Loud.
- With the **counting** compiled out the unit was on and correct - the
  registers show a 32-bit check, polynomial `0x04C11DB7`, `CRC33_17` set and
  both init patterns all-ones - and the only consequence was that
  `check_errors` could not leave zero.

Repairing the counting is correct and it stopped the length negotiation
working, because of what the flag is wired to:

```c
if (bad) {
        check_dropped_n++;
        /* A failed check is the signal the fallback runs on.
         * It is what a length mismatch looks like from here */
        xchg_note_invalid();
```

**The coprocessor's retreat to the fallback is driven by the check-error
flag.** With the flag never read, a length mismatch was invisible to this end:
it applied a commanded length and sat there indefinitely while the controller
caught up. That is the only reason the two-ended switch ever completed, and it
is why `shared/x8h7_xchg.c` can say the apply "beat the controller's switch"
at 480 MHz - there was nothing to beat.

With the detector working, the measured sequence is:

```
  verb: exch 512     coprocessor size_reverts 6 -> 7    it applied and retreated
  write 512 on host  controller size_reverts 17 -> 18   crc_errors +8, the limit
```

Each end retreats correctly, and each retreats because the other has not yet
moved. Eight invalid exchanges is the limit on both ends and a mismatched link
produces exchanges faster than a working one, so the window is about two
milliseconds at a 12.5 MHz bus.

**Moving both writes onto the board was not enough, and the reason is
ordering.** `tools/linktable_board.py` gained `--establish`, which issues the
command and writes the module parameter as consecutive statements in one
process - microseconds apart instead of a network shell apart. Two orderings
were tried and both fail:

- Parameter first, or immediately after enqueueing the command: writing to the
  byte pipe only ENQUEUES, so the command itself goes out at the NEW length to
  a coprocessor still on the old one and is never received.
- After the reply arrives - the reply is deliberately clocked at the old
  length, so it is the signal the command landed - the coprocessor applies at
  the next arming and still retreats before the parameter write takes effect.

So the ordering cannot be fixed from the host. **The negotiation needs the
gating that `shared/x8h7_xchg.c` records three failed attempts at**, and the
record of those attempts is worth re-reading before a fourth: waiting on the
incoming ring alone armed engines past a slot, parking deadlocked, and
refusing the producer still lost to the idle run at 120 MHz.

**The recommendation is the mechanism the tree already documents for the
arena re-divide**: the coprocessor holds its flow-control line from the moment
it applies a new length until it has seen one valid exchange at that length.
The controller honors that line without a bound since driver patch 0019, so it
waits rather than clocking mismatched exchanges, and the window stops existing
rather than being raced. Not attempted here.

### What this leaves

- The fallback works at every bus clock, including the one outside both
  datasheets, with no check errors.
- Every length above it is unreachable until the gating lands, so the sweep
  stands at six points of a 486-point envelope.
- `sweep_log.csv` and the five rung tables from before the change are under
  `docs/archive-20261204-byte-words/`, with a note on why they are not
  comparable.

## 2026-12-04, later - the settling window, and the fault behind it

A commanded length now comes into force on both ends, which it had not done
since the word change. The length then fails under traffic, which is a
different fault and is open.

### The flow-line hold was the wrong mechanism, and it deadlocks

The recommendation written earlier the same day was for the coprocessor to
hold its flow-control line from applying a new length until it had seen one
valid exchange at that length. That cannot work, and the reason is worth
keeping: the line tells the controller not to send, and the thing being waited
for is an exchange FROM the controller at the new length. Hold the line until
one arrives and none can. `shared/x8h7_xchg.c` already records the same
deadlock from an earlier attempt to park while waiting for the rings to drain.

So the window is **forgiven rather than prevented**. `X8H7X_SETTLE_LIMIT` is
256 invalid exchanges, forgiven immediately after a length comes into force,
ended early by the first exchange that passes its check field and spent one
at a time otherwise - so a length nothing ever answers at still retreats to
the fallback, it just takes the window first. Counted in exchanges rather than
time because this layer is platform-free standard C with a host selftest and
has no clock.

### The path that was actually reverting every length

Gating `x8h7x_note_invalid` was not enough, and the counters said so: across
one switch the window forgave 101 failures and the coprocessor retreated
anyway. The revert was coming from somewhere that never passed through it.

```
  stalls                  +119   of 140 exchanges in the switch
  settle_forgiven         +101
  check_errors             +16
  size_reverts              +1
```

`x8h7_slave.c`'s stall recovery called `x8h7x_fallback` **directly**:

```c
/* A STOPPED EXCHANGE MEANS THE LENGTH IS WRONG, so go to the fallback. */
```

True, and during a switch it means something else: the other end has not
followed yet. The two are the same observation with different causes, and
nothing can tell them apart except knowing a change is in progress. It goes
through `x8h7x_note_stopped` now, which forgives a stop while the window is
open and spends one of it. Outside the window one stop is still enough - a
stop is the peripheral reporting that the two counts differ, not weak
evidence, so it does not wait for a run of eight.

### What that fixed, measured

Before, every length above the fallback:

```
  SKIPPED: this end reads 256 after being set to 512
```

After, from the board where both writes are consecutive statements:

```
  ESTABLISH want=512 host=512 co=512
```

Both ends at a commanded length, with 67 invalid exchanges forgiven across the
switch. That is the first time since the word change.

### The fault behind it, and it is open

512 bytes does not survive traffic. Both ends reach it; three seconds of
writes later the controller has reverted to 256 and the coprocessor's check
errors have climbed into the thousands.

```
  controller length before the traffic: 512
  controller length after  the traffic: 256
  coprocessor check_errors                4086
```

**It fails its check field, not its arming.** `short_exchanges` stayed at 2
throughout, so the exchanges are completing at the length they were armed for
and the bytes inside them disagree. Both ends compute over the same 508 bytes
with the same polynomial, so a disagreement means the wire is not carrying
what one of them put there.

What is ruled out by reading, at 512 bytes:

| | |
|---|---|
| the region arithmetic | 512 - 4 - 4 = 504 on both ends |
| the armed count | 127 words, and the engine moves 508 bytes, confirmed in `NDTR` |
| the check extent | 508 bytes both ends, field in the last word |
| the burst | 512 is a whole number of 128, so the maximum burst |
| the arena | slots are carved for the ceiling, 65536 bytes each |

So the arrangement is consistent on paper at 512 and the fallback is clean at
every bus clock. The difference between them is the thing to find, and the
next step is a dump of one failing 512-byte exchange rather than more
reasoning - the per-transfer dump exists for this and costs 326 ms a round
trip, which is why it has to be turned on for one second and off again.

**The archived sweeps carried all nine lengths at this rung**, with 8-bit
words and the check field outside the length, so whatever this is arrived with
the word change. That is the strongest single clue available and it is
recorded here rather than acted on.

## 2026-12-04, third pass - the check field above the fallback, diagnosed

Every exchange longer than 256 bytes fails its check field. Not most, not
under load - **all of them, from the first one, at every bus clock**. The
fallback is clean in the same runs. Four observations below, and together they
say where the fault is.

### One: the failure rate is 100% and the boundary is exactly 256 bytes

The controller sampled locally every 100 ms after a switch to 512, with no
traffic on the link at all:

```
t_ms     length   crc_err    checked    reverts
0        512      13879      648242     48
100      512      13881      648244     48
200      512      13884      648247     48
300      256      13886      648249     49
400      256      13886      648251     49
...
2400     256      13886      648299     49
```

*Measured as:* the controller's own `crc_errors` and `crc_checked` module
parameters, read from the board, one sample per 100 ms.

Every exchange at 512 is checked and every one fails - `checked` and
`crc_errors` advance by the same amount. Eight failures reach the idle limit
and it retreats at t=300 ms, after which `crc_errors` stops dead while
`checked` keeps climbing at about 25 exchanges a second. So the fallback has a
0% failure rate and 512 has 100%, in one capture, seconds apart.

384 bytes behaves identically. So the boundary is not "long lengths": it is
immediately above the fallback.

### Two: it is not a clock or a timing margin

| length | 6.25 MHz | 12.5 MHz |
|---:|---|---|
| 256 | establishes, 0 errors | establishes, 0 errors |
| 384 | establishes, then 100% | establishes, then 100% |
| 512 | establishes, then 100% | establishes, then 100% |
| 1024 | establishes, then 100% | establishes, then 100% |

Halving the bus clock changes nothing, which rules out anything that is a
matter of keeping up.

### Three: the mismatch is the SAME every exchange

```
x8h7: exchange check field 1BF5B987 does not match 6B90801D computed over 508 bytes
x8h7: exchange check field 1BF5B987 does not match 6B90801D computed over 508 bytes
x8h7: exchange check field 1BF5B987 does not match 6B90801D computed over 508 bytes
```

Identical values, exchange after exchange. Corruption from noise or a late
engine would vary. This is systematic.

Both ends agree about the extent, incidentally: the controller says it
computed over 508 bytes, which is 512 less the check word, and the
coprocessor arms 127 words for the same 508.

### Four: the check word position holds payload, as readable characters

At 384 bytes:

```
x8h7: exchange check field 39353120 does not match 57E1CDD2 computed over 380 bytes
```

`39 35 31 20` is ASCII `"951 "`. The coprocessor's verb replies are plain
key-and-value text, so what sits where the check word belongs is a fragment of
the coprocessor's own announcement - digits and a space.

**This is the signature patch 0022 was written to remove.** Its own comment
records the old arrangement failing the same way: "the received field came back
as 0000 in seven of eight logged errors and twice as readable text out of the
coprocessor's own announcement." Moving the field inside the transferred
length fixed it at the fallback and not above it.

### What that adds up to

The coprocessor's check word is **not landing in the last word of the
transfer** once the exchange is longer than the fallback. Payload occupies
that position instead, so the controller reads payload, computes a correct
check over the body, and they disagree - every time, identically.

256 bytes is 64 words at a 32-bit word, which is **exactly the controller's
hardware queue depth** (`fifo_size` is 64 in `spi-imx.c`). It is the last
length whose whole transfer fits the queue in one load and needs no refill
part way through. Every length that fails needs one.

So the arrangement under suspicion is the one patch 0022 introduced: arm the
engines for N-1 words and let the peripheral append the Nth from its check
register. That holds while the controller moves the exchange in a single
queue load and stops holding when the transfer is chunked.

### What is ruled out, by reading and by measurement

| | |
|---|---|
| the region arithmetic | 512 - 4 - 4 = 504 on both ends, checked in the registers |
| the extent of the check | 508 bytes both ends, stated in the controller's own message |
| the armed count | 127 words, and `NDTR` was read counting down from it |
| the burst | every length in the ladder is a whole number of 128 bytes, so all take the maximum |
| the arena | slots carved for the ceiling, 65536 bytes each, confirmed in RAM |
| the clock | identical behavior at 6.25 and 12.5 MHz |
| noise | the mismatch is bit-identical across exchanges |

### The next step, and the remedy to weigh

A dump of one failing exchange would settle the mechanism outright, and the
per-transfer dump exists for it. It produced nothing in two attempts here: the
first time because the link was dead and there were no exchanges to dump, and
the second because turning it on - about 326 ms an exchange - slowed the link
enough that the byte pipe handed back a reply to a different request, which
also exposed a loose string test in the board-side establish that read
`sizes_refused` as a refusal. That test is fixed; the dump is not yet proved
to work.

**The remedy to weigh, if the append is confirmed to be the cause:** have the
coprocessor place the check word in the buffer itself and arm the full N
words, so the field's position is decided by the buffer rather than by the
bus peripheral's append. The arithmetic can stay in silicon: this part has a
check calculation unit separate from the bus, so what changes is which
peripheral computes the value and who writes it down - not hardware for
software.

**What is not in doubt:** the fallback carries traffic at every bus clock in
the table with no check errors, including 25 MHz, and the whole envelope above
it is unreachable until this is closed.

## 2026-12-04, fourth pass - the check field moved to the part's own check unit, attempted and not landed

On branch `software-check-word`, not on `main`, because it does not carry the
link. `main` still holds the image that does, and the board is running it.

**The branch name is a misnomer, and so was the wording in this entry.** Both
said "software check word", which reads as though a processor started doing
arithmetic a peripheral had been doing. It does not. There are three separate
check computations in this system and only one of them has ever been ours:

| what it covers | coprocessor | controller |
|---|---|---|
| the exchange, CRC-32/MPEG-2 | silicon, both before and after this change - the bus peripheral's own unit before, the part's separate check unit after | our table, `x8h7_crc_table`, because the application processor has no such unit available to it |
| the application frame, CRC-16/CCITT-FALSE | our table, `linkf_crc_table` in `shared/linkframe.c`, untouched by any of this | our table, the same algorithm |
| the superframe header | `size` exclusive-ored with 0x5555, four bytes, not a check value at all | the same |

So on this end the exchange check was computed by hardware before and is
computed by hardware after. What actually moved is **which peripheral computes
it and who places the result**: the bus unit used to append the word itself,
from a register, after the memory-access engine had read everything else -
which is why the engine was armed one word short and why the whole arrangement
depended on the controller's queue depth. Now the value comes from the
part's check calculation unit and code writes it into the last word of the
buffer, so the engine moves every word and the position is decided by the
buffer.

The branch keeps its name because commits reference it; the name is wrong and
this table is the correction.

### What it does, and why that shape

The coprocessor computes the field itself and writes it into the buffer, the
way the controller always has, so **both ends transfer the whole length** and
neither depends on the controller's queue depth. That removes the asymmetry
the earlier diagnosis pointed at: `arm->len_words` is the full exchange, the
short test compares against it, and the receive region subtracts the check
word like the build side does.

**It needs no pass over the data bit by bit and no table.** This part has a
check calculation unit of its own, at `0x58024C00`, independent of the bus
peripheral, and its reset configuration already is the link's algorithm: a
32-bit polynomial of `0x04C11DB7`, an all-ones start, no reflection either
side. One store per four bytes. A 64 KB exchange is 16384 writes rather than
half a million bit operations.

Each word is byte-swapped on the way in with `__REV`, one instruction, because
the unit takes the most significant byte of a written word first and the
buffer is little-endian.

### Three faults found and fixed on the way, all real

**The first build ran with no length in force.** `build_into(0)` was called
BEFORE `x8h7x_init`, so `exchange_words` was zero. The old builder survived
that by luck - its region came out as `(uint16_t)(0 - 4 - 4)`, which is 65528,
and a 65536-byte slot holds it. The check field subtracts in 32 bits, where
the same zero gives 4294967292, and reading that many bytes raised a bus
fault:

```
current mode: Handler BusFault
xPSR: 0x21000005   BFAR: 0x24080000
```

`0x24080000` is one byte past the end of this part's main RAM. Fixed by
initializing the state first, plus a guard in `check_write` that counts a
refusal rather than wrapping - reported as `check_refused`, zero on a healthy
build.

**The idle re-arm invalidated the field.** The completion handler writes a
zero-payload header into the slot that just went out, which is what stops a
superframe being clocked twice. With the field living in the buffer it covers
that header, so the slot then carried a field describing the PREVIOUS header.
The asymmetry named the path: 2617 bad exchanges at the controller against 3
at this end - this end always received a correct field and never sent one -
and the 60 that did arrive were the ones where the producer had rebuilt the
slot. The handler recomputes the field now.

**The unit cannot be shared between contexts.** It holds one running value and
that value cannot be saved or restored: the data register is write-to-feed, so
a half-finished computation cannot be stacked and resumed. The slave thread
computes a field when it builds and when it verifies; the completion handler
computes one when it frees a slot, and it preempts the thread. `check_over`
holds interrupts off for the whole computation now - about 250 cycles at the
fallback and 65000 at the ceiling, which at a 32 MHz core is two milliseconds
against an exchange that takes forty-two at a 12.5 MHz bus.

### Why it is on a branch

After all three, the controller still refuses what this end sends: a stable
mismatch, new values each flash but constant within a run, at the fallback
length where the hardware append had been clean for millions of exchanges.

What is established and should not be re-derived:

| | |
|---|---|
| the algorithm agrees | the unit's result register held `0x0A719409` for an empty 256-byte superframe, which is what the controller computes for the same bytes and what a host computation of CRC-32/MPEG-2 gives in straight buffer order |
| the unit is configured right | `CR` reads 0, so a 32-bit polynomial with no reversal; `INIT` reads `0xFFFFFFFF`; `RCC_AHB4ENR` bit 19 is set |
| the bus unit is off | `CRCEN` clear in `CFG1`, `TSIZE` 64 rather than 63 |
| nothing faults | thread mode, every fault status register zero |
| arming is fine | `arm_failures` 0, `check_refused` 0, 1217 completions |
| the direction | this end accepts what it receives; the controller refuses what this end sends |

So both ends compute the same function and the content they compute it over
differs. The remaining candidates are that the bytes the unit reads are not
the bytes the engine sends - which would point at the uncached outgoing arena
or at which slot is armed against which is written - and that needs the
per-transfer dump, which is still not proved to work.

**Stopping here is the rule rather than a preference.** Five flash cycles went
into this pass, and "a flash cycle is not a debugging tool" is a standing
constraint on this bench for exactly the reason it was reached: the next step
is reading, not another image.

### The frame layer's own check, asked about during this work

Whether `shared/linkframe.c`'s table-driven check could use the same hardware
unit. It could be configured for it - the unit takes a 7, 8, 16 or 32-bit
polynomial, so a 16-bit `0x1021` with an all-ones start and no reversal is
exactly what that layer computes. **It should not, and this pass is why.**

- **One register, and it cannot be shared.** The exchange check already uses
  the unit from two contexts and has to hold interrupts off to do it. Adding a
  third caller in a different layer makes that lock span the frame layer too,
  or invites exactly the corruption that cost a flash cycle above.
- **The gain is small on a cost already paid down.** The table is measured at
  four times the bit-serial rate - 2.1 ms a megabyte against 8.4. The unit
  would take bytes one store at a time for a byte-wise polynomial, so call it
  twice the table at best, and the frame layer is no longer the dominant
  per-byte cost.
- **It would end that file's portability.** `linkframe.c` is platform-free
  standard C with a host selftest that rebuilds the table from the polynomial
  and compares all 256 entries. A peripheral in there needs a conditional or a
  callback, and the selftest that guards it stops being able to run on the
  host.

If it is ever wanted, the shape that keeps those three properties is an
optional accelerator hook the firmware fills in, left empty on the host - and
only once the exchange check has stopped sharing the unit across contexts.

## 2026-12-04, fifth pass - the check field agrees, found by reading rather than guessing

The check field agrees at both ends now, with the coprocessor's value coming
from the part's own check calculation unit rather than from the bus
peripheral. The fault was a byte-reversal instruction that should not have
been there, and it was found by reading two things instead of reasoning about
them.

### What the vendor's documentation actually says

The API page offered for the check unit was the STM32U5 reference and it timed
out twice, so the authority used instead was the vendor's own driver for THIS
part, on disk, which the firmware already compiles against. Three answers came
out of it:

- **The input and output reverse modes are BIT reversals, not byte swaps.**
  `/*!< Input Data bit reversal done by byte / half-word / word */`. So no
  configuration of the unit can reorder bytes, and any byte ordering has to be
  done by the code feeding it. (Confirmed independently against the published
  API text for the same functions.)
- **A 32-bit write is processed most significant byte first.** Not stated in
  the header, but stated unmistakably by `CRC_Handle_8`, which exists to
  compute a value over a caller's byte array:

```c
hcrc->Instance->DR = ((uint32_t)pBuffer[4U * i] << 24U) |
                     ((uint32_t)pBuffer[(4U * i) + 1U] << 16U) |
                     ((uint32_t)pBuffer[(4U * i) + 2U] << 8U)  |
                     (uint32_t)pBuffer[(4U * i) + 3U];
```

  `pBuffer[0]` goes to bits 31:24, so index order is most-significant first.
- **Resetting the unit reloads the initial value.** "If Programmable Initial
  CRC value feature is available, also set the Data Register to the value
  stored in the CRC_INIT register."

### And what the controller's own loop says

The order the controller computes in is not in any datasheet - it is in patch
0022, and reading it is what settled this:

```c
for (w = 0; w < words; w++) {
  const uint8_t *p = data + (w * 4u);
  for (k = 3; k >= 0; k--) {
    crc = (crc << 8) ^ x8h7_crc_table[(uint8_t)((crc >> 24) ^ p[k])];
  }
}
```

`k` runs 3 down to 0, so the controller feeds `p[3], p[2], p[1], p[0]` -
backwards within each word. That driver even refuses to attach unless its word
walk **differs** from a straight walk, which is as explicit as a convention gets.

### The two reversals cancel, and reversing again undid it

A little-endian load of `p[0..3]` already places `p[3]` in the most
significant byte, and the unit takes the most significant byte first. **An
untouched word is therefore fed `p[3], p[2], p[1], p[0]` - exactly the
controller's order.** The `__REV` that was in there produced the straight
walk instead: a perfectly correct check value for the wrong convention.

Computed on the host over an empty 256-byte superframe body before the line
was changed:

| feed | value | agrees with the controller |
|---|---|---|
| the controller's own loop | `D9ED8812` | - |
| the unit, word fed untouched | `D9ED8812` | yes |
| the unit, word fed through `__REV` | `0A719409` | no |

`0A719409` is the value that had been read out of the unit's result register
on the board, which is why the earlier guess that the controller walked
straight looked supported - it was the coprocessor's own wrong answer being
mistaken for agreement.

### Measured after the change

With the reversal removed, read off the part over the debug port:

```
check_dropped / check_errors / check_refused / eot_n
  00000002  00000002  00000000  00000635      2 bad in 1589 completions
the unit's result register        d9ed8812    the value the controller wants
slot 1, header then last word     00 00 55 55 ... d9ed8812
```

And at the controller, over three seconds: **errors +0 while 60 exchanges were
checked**, against a total that had been climbing on every single exchange
before. The log lines still quoting a mismatch are older than the image.

So the check field agrees in both directions, with this end's value computed
by its own check unit and placed in the buffer by code, both ends transferring
the whole length, and nothing depending on the controller's queue depth.

### What is still wrong, and why this stays on a branch

No peripheral answers a verb. Both `0x0A`, the byte pipe, and `0x09`, which is
a different path through the driver, time out - so it is not the byte pipe
alone. The transport underneath is clean: exchanges complete, the checks pass
at both ends, `arm_failures` and `check_refused` are zero, and the consumer
runs often enough to have counted its two check errors.

What the outgoing slots show is that replies are being **built** and are going out
empty: slot 0 holds payload bytes behind a header declaring zero, which is the
completion handler's "declare nothing" write over a slot whose reply had
already been clocked. Whether a reply ever reaches the controller with its
payload still declared is the open question, and the next thing to read is the
coprocessor's own feed counters - which need either a working verb or a debug
read of the statistics structure, the latter being the one available.

`main` keeps the image that carries the link, and the board is running it. The
move to the part's own check unit is on `software-check-word` - a branch whose
name misdescribes it, see the table in the fourth-pass entry above - with the
check field working and the verb layer not.

### The lesson, which is the same one this file keeps recording

Both faults in this pass were conventions written down somewhere in the tree
or in the vendor's own code, and both were guessed at instead. The byte order
of a multi-byte write is in `CRC_Handle_8`; the order the other end walks its
words is in patch 0022's inner loop with a `for (k = 3; k >= 0; k--)` that
says it outright. Reading two functions would have cost minutes and replaced
four flash cycles.

## 2026-12-04, sixth pass - why no verb answered, and a theory disproven

The branch answers verbs now. The cause was the sixth words-as-bytes error of
the day, and finding it also disproved the theory the branch was built on.

### The fault: a cache invalidate measured in the wrong unit

```c
sys_cache_data_invd_range(rx_slot_at[done], ROUND_UP(done_len, XCHG_LINE));
```

`done_len` comes off the peripheral's transfer-size register and counts **words**.
`sys_cache_data_invd_range` takes **bytes**. At the 256-byte fallback that
invalidated 64 bytes of 256 - a quarter - so everything past the first 64
bytes was read from whatever the cache still held.

**It is pre-existing, and it hid behind two accidents.** While the bus
peripheral computed the check field, no code on this core read the incoming
buffer in order to verify it; and the only payloads ever exercised were verb
requests of eight bytes, which live inside the first 64. Move the field's
computation onto this core and it suddenly covers all 252 bytes of the body,
stale tail included.

Fixed by multiplying by the word size before rounding to a cache line.

### The triage that found it, and the control that mattered

The counters separate three faults, and reading them in order is what pointed
at the buffer rather than at the wire:

| | |
|---|---|
| `feed_bytes` 0, `feed_frames` 0 | no payload reached the subframe walker |
| `rx_oversize` 0, `rx_dropped` 0, `short_exchanges` 0 | not refused, not short |
| `arm_failures` 0, `check_refused` 0 | armed correctly, every field computed |
| `bus_stats.check_errors` 2677, `superframes` 0 | every header rejected |

The header rejections looked like the fault and were not. **The control
settled it:** on the image that works, `feed_bytes` was 16 after 338
exchanges - so an idle link naturally feeds almost nothing, and a header check
error on every idle exchange is normal, because the controller sends a
zero-filled buffer when it has nothing to say and a zero header fails its own
exclusive-or test. Without that control the 2677 would have been chased for
hours.

**And one measurement of mine was worthless for a reason worth writing down.**
The earlier "errors +0 over 60 exchanges" that was taken as proof the check
field agreed was taken on an IDLE link, where every byte is zero - and a check
over all zeros is invariant under any byte permutation and under any amount of
staleness. It could not have failed. Driving real requests through the same
image took the coprocessor's failure rate from 4 in 958 to **367 in 726**,
about half, which is what exposed the stale tail. A check field has to be
validated against content that is not order-invariant.

### Measured after the fix

```
gate: PASS   whoami answered: appid 'portenta-x8-m7 fw 0.1.7'
exchanges 440   short_exchanges 0   arm_failures 0
check_errors 0  check_dropped 0     check_refused 0
feed_bytes 56   feed_frames 7
```

So at the fallback the branch is now as clean as the image on `main`, with the
check field computed by this part's own check unit and placed in the buffer,
both ends transferring the whole length.

### The theory the branch was built on is disproven

The branch exists because every length above 256 bytes failed its check on
every exchange, and 256 bytes is exactly the controller's hardware queue depth
at a 32-bit word - which pointed at the bus peripheral appending the field
after the memory-access engine, an arrangement that could only hold while the
whole exchange moved in one queue load.

**With the append gone, lengths above the fallback still fail.** The whole
ladder from 512 upwards is refused, each one with the coprocessor retreating.
So the queue depth was a coincidence of where the boundary sat, not the
mechanism.

What 512 does now, which is different and better:

| | before the branch | on the branch |
|---|---|---|
| establishing | both ends reach it | both ends reach it |
| payload | none, every exchange failed | **flows** - `feed_bytes` and `feed_frames` both move |
| check errors | 100% of exchanges | **14 of 86, about one in six** |
| outcome | reverts | reverts, after 71 forgiven |

So it went from total to intermittent. A one-in-six failure rate that is
content-dependent is a different kind of fault from a structural one, and it
is where the next session should start - with the knowledge that an idle link
cannot test it.

### State

`main` carries the image that has soaked; the branch `software-check-word` now
passes the gate and is four commits. Lengths above the fallback are unreached
on both.

## 2026-12-04, seventh pass - the one in six at 512 was an artifact, and what is really wrong

The "one in six" does not exist. At a steady 512 bytes the controller refuses
**every** exchange, as it always did; the 16% came from averaging the
coprocessor's counters across a window that was mostly running at 256 after
the revert. Two measurement mistakes produced it and both are worth recording,
because each one manufactured a clean-looking result out of nothing.

### Mistake one: driving zeros

A check value over all-zero content is invariant under any byte permutation
and under any amount of stale cache. `head -c N /dev/zero > /dev/x8h7_ui`
therefore cannot fail a check, and a run built on it reads as a pass. The
earlier "errors +0 over 60 exchanges" was exactly that.

### Mistake two: driving nothing at all

Rewritten to use `/dev/urandom`, the same experiment reported 0.0% at every
length and clock - and the giveaway was `fed 8`, eight bytes, which is one
verb request and no traffic at all. The byte pipe is root-only, the write loop
ran without elevation, and `|| true` swallowed every refusal. Added a guard
that prints `DROVE NO TRAFFIC, result meaningless` when the far end's fed-byte
count does not move. A silent no-traffic run prints the same zero error rate
a working link prints, so the guard is what makes that readable.

**And the reason it drove nothing is itself the finding.** The length does not
hold: after establishing 512 both ends return to 256 within about 300 ms, and
writes sized for 512 then exceed what a 256-byte exchange carries and are
dropped silently by the controller's own packing rule.

### What a steady 512 actually does

Sampled at the controller every 100 ms, after the cache fix and after the
single-writer fix:

```
t_ms     length   crc_err    checked    reverts
0        512      21436      782153     85
100      512      21438      782155     85      every exchange fails
200      512      21440      782157     85
300      512      21443      782160     86      eight failures, it reverts
400      256      21443      782162     86      and stops failing
```

100%, not 16%.

### The real fault, read out of the coprocessor's own buffer

Dumping an outgoing slot after a 512-byte attempt and checking it against
itself on the host. Every non-zero byte, first dump:

```
2:55  3:55            the header
252..255: D9ED8812    the check for a 256-byte exchange
508..511: 4D1E17FF    the check for a 512-byte exchange
```

**Two check words in one slot, each individually correct for its own extent.**
The check's offset is the last word of the transfer, so it depends on the
length - and `build_into` and the completion path were both writing it, having
read that length at different moments across a change. Clocked at 512, the
controller computes over a body that carries the 252-word in the middle of it,
gets zero - a check over data followed by its own check always does - and
refuses. Every exchange.

Fixed by making the arming the only writer, since `arm_exchange` holds both
the slot about to be clocked and the length it will be clocked at, with no
moment in between for either to change.

**That removed the second word and did not fix 512.** The second dump:

```
slot 0  non-zero: 2:55 3:55 508:10 509:56 510:E9 511:D3
        word at 508 = D3E95610   matches NO extent of this slot's own bytes
        correct over 508         = 4D1E17FF
```

So one check word now, in the right place, with a value computed over a body
that is no longer there. And slot 1, which carries the wire verb's reply as
readable text from offset 4, still has a correct 252-extent word sitting at
252 - a slot armed at 256 and later at 512 keeps the old word inside the new
body, and `build_into`'s tail clear rewrites the body after a check has been
placed in it.

### The structural conclusion, which is the useful part

**A check field whose offset depends on a mutable length, written into a
buffer that other code rewrites, cannot be made correct by moving the
writer.** It needs the write to be the last thing that touches the slot before
the engine reads it, and nothing may touch the slot afterwards - and this
transport has a producer that builds into slots, a completion handler that
re-declares them empty, and a length that changes under both.

**The hardware append has none of that hazard**, and that is an argument the
earlier diagnosis missed: the bus peripheral computes over exactly the bytes
it shifts, at exactly the armed length, with no buffer offset to get wrong and
no window in which the body can change underneath a value already written. Its
own defect - needing the engine armed one word short - is a different and
smaller problem.

**And the original question is settled in the negative.** Lengths above the
fallback were never failing because of the hardware append: with the append
gone they still fail. So the branch's premise is disproven, the append is the
better arrangement on the evidence, and the above-the-fallback fault is a
third thing that neither arrangement explains.

### What to do with the branch

It is six commits and it works at the fallback. On the evidence above the
right move is probably to take the four genuine bug fixes it contains - the
engine burst length, the armed length in words, the two compiled-out check
guards, and the cache invalidate length - onto `main` **without** the change of
who computes the field, and leave the bus peripheral doing it. Three of those
four are faults in `main` today.

The cache invalidate one matters most: `main` invalidates a quarter of each
incoming slot, which is harmless only because nothing on that core reads past
the first 64 bytes of a received exchange.

## 2026-12-04, eighth pass - seven rungs that are not an envelope, and the gate that now says so

### What was run, and what it is worth

The park rate was fixed first. `rungs.py`'s sweep step passed no `--safe-hz`,
so every rung parked between groups at `linktable.py`'s 25 MHz default - the
rate where the length is commanded and where the verb traffic before and after
a sweep runs. At the 32 MHz rung a 25 MHz bus had measured 625 bad check
fields out of 2090 at the fallback, so a third of the exchanges carrying the
length command were being discarded there, and every rung below it is slower
still. Every rung now parks at **6.25 MHz**, the slowest rate the sweep
drives: slower is monotonically safer on this axis, and the park carries no
measurement, because each timed point sets its own clock and restores the park
when it is done. One rate for the whole series rather than a table per rung,
since there was no measured data below 32 MHz from which such a table could
have been built.

`establish()` was passing the module-level `SAFE_HZ` as the board script's
`--clocks` argument, whose only job on that path is to name the rate already
in force. With `--safe-hz` lowered it named a rate the link was not at. It
takes the run's park rate now.

Then seven rungs were swept at the fallback: 480, 240, 120, 64, 32, 24 and
16 MHz, six bus clocks each, 42 points in `sweep_log.csv`.

**They are not an envelope, and the eighth pass exists because of how long it
took to say so.** Every one of those rungs is six points at one exchange
length, because no length above 256 bytes would establish. The sweep tool
reported that correctly - `SKIPPED`, eight times a rung - and the tables it
wrote still read as rung measurements. **Nothing but the row count
distinguishes one of them from the real thing.** It was caught by comparison
against `docs/measured/sweeps/coreclock-60mhz.md`: the same board,
2026-12-01, five lengths from 256 to 65532 bytes, zero check errors in all
thirty cells. The capability is not hypothetical and its absence is a
regression.

### What the fallback-only rungs do establish

The floor of the fallback across the core clocks, which was the open question
below 64 MHz:

| core clock | the fallback at six bus clocks |
|---|---|
| 480, 240, 120, 64 MHz | clean - 0 bad at every bus clock |
| **32 MHz** | **clean - 0 of 2869 at a 25 MHz bus**, against 625 of 2090 archived |
| 24 MHz | 68 of 1691 bad at 6.25 MHz rising to 2237 of 4046 at 25 MHz |
| 16 MHz | 92% to 98% of checks bad at every bus clock; no load verb answers |
| 8, 4 MHz | unflashed |

**32 MHz is sorted.** It was recorded on 2026-12-02 as the second kind of
failure - a healthy wire declaring nothing - and it now carries the fallback
clean at every bus clock. Nothing about that rung changed; what changed is the
four unit faults folded into `main` earlier the same day.

**24 MHz is the degradation edge and it is coherent.** The coprocessor's own
busy figure reaches 99.9% at a 10 MHz bus and no load verb answers above it,
so the check errors climbing with bus clock are that saturation rather than
anything about the wire.

**16 MHz produces faster exchanges than 24 MHz and that is the tell.** 539 us
at a 6.25 MHz bus against 888 us one rung up, because a failing link produces
exchanges faster than a working one - each end re-requests what it did not
get. The microsecond and megabyte columns for that rung are counting bytes
that were discarded, which is why the check count sits beside them.

A stable oddity, unexplained: **exactly 5 bad checks at a 6.25 MHz bus on the
32 MHz rung**, both before the word change (5 of 1354) and after (5 of 1786).
A count that does not move with the sample size is not a rate.

### The gate

`tools/linklen.py`. It walks the ladder from the fallback to the ceiling and
requires three things of each length:

- the length **establishes** - both ends read it back;
- traffic **flows** at it - a nonzero transfer count, because a length that
  establishes and carries nothing has proven the command path and not the
  link;
- the check field is **clean** - zero bad out of a **nonzero checked count**.
  A checked count of zero satisfies a comparison against zero errors while
  proving nothing was examined, which is the same trap that made three runs
  on 2026-12-04 report a clean link while it was broken.

It runs at 64 MHz or above and refuses below that itself, because the length
axis belongs to the code while the rungs measure what the silicon carries - a
failure at 16 MHz would name the wrong thing. Its record is keyed on the
**firmware version**, not the image digest: every rung in a core-clock series
is a separate build differing only in a clock divider, so keying on the digest
would demand the gate at every rung, including the rungs where it must refuse.
The digest that passed is recorded beside the version, and a different build
of the same version is reported as such rather than silently covered by it.

`tools/linktable.py` refuses with **exit 4** and writes no row when the
running firmware has no recorded pass. There is no flag to skip it. Proved
both ways rather than assumed: the selftest plants seven failures the link
really had and refuses each, 15 of 15 checks; then on hardware at 64 MHz the
gate failed 8 of 9 lengths by name, recorded the failure, and the next
`linktable.py` run refused with exit 4 and appended nothing.

```
  256    ok    911 transfers, 0 of 911 checks bad
  512    FAILED did not establish: the coprocessor reads 256 after being told 512
  ...
  65536  FAILED did not establish: the coprocessor reads 256 after being told 65536
```

### What is open

The negotiation, and it is now the only thing worth a flash. Each end retreats
to the fallback before the other can follow. The coprocessor's settling window
exists for exactly this window and the counters read `settles 0`,
`settle_forgiven 0`, `sizes_taken 0` - so on the evidence so far the
coprocessor is not taking the staged length at all, which would mean the
window never arms rather than that it is too short. The driver's own tolerance
is `X8H7_IDLE_LIMIT 8`, with no settling window on that side; whether the
asymmetry is the fault is not yet established.

### And a sentinel read as a value, which cost one of the seven tables

Two of the seven rungs wrote to the same file. `measured_unknown-clock.md`
was the 24 MHz table and then the 16 MHz run overwrote it, and the twelve rows
those two runs appended to `sweep_log.csv` carried an **empty core clock**, so
nothing in the permanent record said which rung they came from.

`core_mhz()` picks the clock out of the rows and refuses when they disagree,
which is right - two clocks in one file means the sweep spanned a reflash. It
filtered on truthiness:

```python
seen = {r.get("co_cpu_hz") for r in rows if r.get("co_cpu_hz")}
```

The board writes `co_cpu_hz=-1` when the coprocessor did not answer inside
the window - `read_int_opt` in `tools/linktable_board.py`, whose own comment
says a counter the driver does not publish is -1 because "zero is a reading
and has to stay available to mean one". **-1 is truthy.** So a rung where some
points answered and some did not gave `{24000000, -1}`, a set of two, and was
refused as a disagreement. That is the ordinary case at a slow core clock,
which is exactly where it fired.

**The same file had the rule right twelve hundred lines away.** The Conditions
table filters `> 0` and its comment already says "a -1 is the board reporting
that it could not read the field". That is why one run printed
`| coprocessor core clock, MHz | 16 |` inside a file whose own name said the
clock was unknown - two readings of one field, in one document, disagreeing.

Fixed to the `> 0` filter, with four selftest cases: a point whose clock could
not be read no longer unnames the rung, every row of that run carries the
clock, a run where no point reported it is still unnamed, and two real clocks
are still refused with a sentinel among them. 72 checks to 76.

**The readings themselves were never lost**, because the raw board output is
kept per rung. The twelve rows were repaired in place from it - `core_mhz` and
the `-unknown` suffix on `run_id`, the only two columns derived from it, with
every other column verified byte-identical afterwards - and the surviving
table is named `measured_16MHz.md` for the rung its own Conditions block
reports. **The 24 MHz markdown is gone**; its six points are in the log.

The class is the one this link keeps producing: a quantity that was a correct
number in the wrong role. Eleven of those on 2026-12-04 were right numbers in
the wrong unit; this is a sentinel in the wrong set.

## 2026-12-04, ninth pass - the negotiation was never broken; the stall detector was destroying every exchange longer than one controller queue load

### Two hypotheses, both wrong, both disproven by measurement

**The driver has no settling window and the coprocessor does.** The
coprocessor forgives up to 256 invalid exchanges after a length comes into
force; the driver clears its idle run in the setter and then reverts after
eight. That asymmetry is real and looked like the fault. **It is not.** The
driver's log puts the order beyond doubt:

```
[45753.044590] x8h7: exchange_bytes now 512
[45753.403418] x8h7: exchange check field 55F72363 does not match 11FF19FB computed over 508 bytes, discarded
... eight of them ...
[45755.667368] x8h7: 8 exchanges carried nothing valid at 512 bytes, falling back to 256
```

The driver moved to 512 and then received eight **complete** 512-byte
exchanges, each with a parseable header and a check computed over the right
extent, every one of them wrong. Reverting after that is the detector working
correctly. **The negotiation delivered the length to both ends; what failed
was every exchange at it.**

**`dma_reload` is being called on a channel nothing ever stops.** There is no
`dma_stop` anywhere in the transport. Read rather than assumed, in the Zephyr
tree this board builds against: `dma_stm32_reload` calls
`dma_stm32_disable_stream` first and returns `-EBUSY` if it cannot, then sets
the length as `size / stream->src_size`. So the stream is disabled before the
count is written, the byte-to-item conversion is the driver's own, and
`arm_failures` was 0 throughout. Not the fault either.

### The counter that would have named it was incremented and published nowhere

`spi_spurious_n` counted overrun, underrun, frame error and mode fault as one
number, cleared all four flags, and appeared in no verb. So the one reading
that separates an engine fault from a length disagreement could not be taken
from the link at all. Split into four, published, and with the magnitude of
the first short exchange latched - the LAST one describes the recovery thrash,
not the exchange that broke.

One commanded length later:

```
short_exchanges 9     spi_udr 9     spi_ovr 0     spi_fre 0     spi_modf 0
first_short_armed_words 63   first_short_moved_words 1   first_short_in_force_words 64
```

Every short exchange is a transmit **underrun**. And the first one happened
while the length in force was still **64 words - the fallback** - armed
correctly for 63 and having moved **one word**. One word moved with a correct
count and a valid address is a stream disabled from underneath a live
transfer, not an engine that could not keep up.

### What was actually wrong

`stall_classify` samples the peripheral's remaining-frame count twice, 200
microseconds apart, and calls an unchanged count a stopped exchange - then
re-arms, and a re-arm is a `dma_reload`, which disables the stream. An
unchanged count has two causes and they want opposite treatment:

- the controller **abandoned** the exchange, chip select released partway, and
  the peripheral is stranded armed for frames that will never arrive. Re-arming
  is the recovery.
- the controller **paused** mid-exchange, chip select still asserted, because
  it has clocked everything its queue held and is refilling. Re-arming stops
  the transmit engine while the controller is still clocking: the peripheral
  underruns, and the controller receives a tail this side never sent with a
  check field computed over a different extent.

**Only the second is reachable above the fallback, and that is why 256 bytes
was the only length that worked.** The controller's queue is 64 words -
`fifo_size` for this part in `spi-imx.c` - so a 256-byte exchange is exactly
one load, clocked end to end with no pause. There is no instant at which a
partial count can sit still, so that path could never see one. Every longer
length is two or more loads and has a refill pause inside every exchange.

`stalls` was 76655 against about 70000 exchanges, so this path was running on
essentially every exchange and re-arming each time. At the fallback the window
in which that lands inside a live transfer is vanishingly small. At twice the
length it is not.

**The repair is one test: chip select.** A paused transfer still has it
asserted, an abandoned one does not. Asserted, the stall is left alone and
`stall_paused` counts it.

### What it bought

| | before | after |
|---|---|---|
| lengths that establish | 256 only | **256 to 32768** |
| `spi_udr` over a length change | 9 | **0** |
| `short_exchanges` | 9 | **0** |
| `size_reverts` | 1 per attempt | **0** |
| check errors at 512 | 8 of 8 exchanges | **0 of 903** |

`tools/linklen.py` now passes 8 of 8 from the fallback to 32768 bytes, every
one with zero bad checks, and `stall_paused` climbs into the hundreds while
`short_exchanges` stays at zero - which is the refill pause being waited out
rather than turned into an underrun.

### Still open: the ceiling, and a type change that is not the fix

**65536 bytes is the one length that still refuses**, and the cause is known:
at 16384 words the length is 65536 **bytes**, one past what 16 bits hold, so
`x8h7_exchange_bytes` returns 0 and the verb reports a length of zero. The
negotiation counts words precisely so the ceiling is expressible;
`tools/linkcheck.py` already asserts the pair - the ceiling is past 16 bits of
bytes and the same length in words still fits.

**Widening that accessor alone is NOT the fix.** Changing its return and its
three holders in `main.c` to 32 bits produced an image that answered no verb
at all: no reply to `whoami`, with zero check errors and zero resyncs, so
nothing was arriving rather than arriving corrupt. The cause was not found and
the change was reverted rather than left in the tree. The ceiling needs a pass
that follows every byte-valued length through both trees.

Until then `tools/linklen.py --sizes 256,...,32768` records the pass for the
ladder that works, and the full ladder is left failing on purpose so the
ceiling cannot be forgotten.

### And one defect introduced here, worth keeping

The first version of the instrumentation added **eleven lines** to the `wire`
verb. That reply is built in one 1024-byte frame and refused whole with
`LINKV_S_TOO_BIG`, and the report was already close to the limit - so the verb
answered cleanly straight after a flash and **refused later in the same
session, once the counters had grown enough digits.** The symptom reads as a
dead link: `establish` reported "the coprocessor reads None after being told
512" for every length. Trimmed to the three lines that cannot be inferred -
`spi_ovr`, `spi_udr`, `stall_paused`. The accessors for the rest remain, and a
verb of their own is where they belong. A report that outgrows its frame is a
verb that stops answering as a function of how long the link has been up.

## 2026-12-04, tenth pass - the ceiling, and a narrow type that had been hiding a startup underflow

The whole ladder establishes and carries clean traffic now, 256 bytes to
**65536**, nine of nine with zero bad checks. What stood in the way was two
faults stacked so that each hid the other.

### The first fault: a byte count in sixteen bits

At 16384 words the length is 65536 **bytes**, one past what 16 bits hold, so
`x8h7_exchange_bytes` returned 0 and the exch verb reported a length of zero.
The host read that back, saw it was not the length it asked for, and refused
the change. `tools/linkcheck.py` has asserted the governing pair all along:
the ceiling is past 16 bits of bytes, and the same length in words still fits,
which is why the negotiation counts words.

**The controller was never the problem**, checked separately before touching
the firmware: writing 65536 to the driver's parameter is accepted, and 65528
and 65532 are correctly refused as not multiples of 128. No
`spi_max_transfer_size` ceiling intervenes.

### The second fault: the widening crashed the part before the link started

Widening that accessor and its three holders produced an image that answered
no verb at all - twice, reproducibly - with zero check errors and zero
resyncs on the controller's decoder. Read from the controller side, which is
the half that was still working: **zero transfers in two seconds**, and the
last two lines of the kernel log were

```
x8h7: exchange check field 00000000 does not match 7065399A computed over 252 bytes
```

`0x7065399A` is the check over 252 zero bytes. The coprocessor clocked an
empty exchange with a zero check field and then stopped: the part came up
idle and never armed.

The cause is two lines of the transport's startup, in this order:

```c
	(void)build_into(0);
	x8h7x_init(&xchg, &first);
```

**`build_into` runs one line before the transport is initialized**, so
`x8h7x_exchange_words` still reports 0 and the builder computes
`region = 0 - X8H7_HDR_BYTES - X8H7_CHECK_BYTES`.

- In **16 bits** that underflow wraps to **65528**, which is a plausible
  region, and because a slot is exactly 65536 bytes the `memset` of it stayed
  inside the arena. Harmless, and invisible.
- In **32 bits** it is **4294967288**, and the `memset` runs off the end of
  the arena before anything is armed.

So the narrow type was containing a real underflow by accident, and the
build order the comment defends - "BUILD BEFORE ARMING", because the
controller may clock an exchange the moment the peripheral is armed and
`x8h7x_init` is what arms it - guarantees that underflow happens at every
startup.

**This is the fault docs/MEASURED.md already recorded as fixed.** The seventh
pass of 2026-12-04 says `build_into(0)` before `x8h7x_init` gave "length 0 →
`0-4` in 32 bits → BusFault, `BFAR=0x24080000`. Fixed order + a counted
guard." The order was never changed and no guard was added; what changed was
that the types went narrow, and the fault stopped being visible. **A fix
written down as done is not looked at again**, so this one was read as closed
for a day and was reached twice more by the work that followed.

### The repair

An explicit guard rather than a type's width, because the startup call really
does have no length yet and refusing it is the correct answer:

```c
	if (in_force < (uint32_t)(X8H7_HDR_BYTES + X8H7_CHECK_BYTES)) {
		build_unsized_n++;
		x8h7_write_header(tx_slot_at[which], 0u);
		return 0u;
	}
```

The slots are zeroed bss, so a header declaring no payload is a complete and
correct empty superframe for that one call. `build_unsized` is published and
reads **1** on a running part - the startup call and nothing else, which is
what says the guard is doing the job it was added for rather than sitting
there.

`build_into`'s own byte lengths are 32-bit now too. In 16 bits they were
right at the ceiling by the same canceling overflow - `0 - 8` wrapping to
65528 is exactly the correct region for a 65536-byte exchange - and a number
that comes out right because two overflows cancel is not a number to build on.

### Where the ladder stands

```
  256    ok    903 transfers, 0 of 903 checks bad
  512    ok    ...
  ...
  32768  ok     11 transfers, 0 of 11 checks bad
  65536  ok      5 transfers, 0 of 6 checks bad
linklen: PASS. 9 of 9 lengths established and carried clean traffic.
```

`tools/linktable.py` will now take a real multi-length sweep: its gate has a
recorded pass for the whole ladder at 64 MHz. **The seven rungs already in
`sweep_log.csv` remain fallback-only and are not an envelope** - they were
taken before any of this and the entry for the eighth pass says so.

### The margin that is now written down

The `wire` verb's reply is 883 bytes against a 1016-byte cap, so about 130
remain. That number is in the source beside the format string, because adding
eleven diagnostic lines at once earlier the same day made the verb refuse
itself whole with `LINKV_S_TOO_BIG` - and only once the counters had grown
enough digits, so it answered cleanly after a flash and stopped later in the
same session.

## 2026-12-04, eleventh pass - the residual underruns are one transition, and they are the ratio of the two lengths

The ~4% short exchanges left after the stall repair are not a rate and not a
link fault. They are a single transition, they reproduce exactly, and their
count is the ratio of the length being left to the length being taken.

### What they are not

Measured with the coprocessor's counters differenced across a driven window,
which is the only number a repair can be held to - the lifetime ratio
describes the session, not the link:

| driven traffic, 2 s per length | exchanges | short | underruns |
|---:|---:|---:|---:|
| 256 | 4551 | **0** | 0 |
| 1024 | 1513 | **0** | 0 |
| 4096 | 429 | **0** | 0 |
| 16384 | 134 | **0** | 0 |
| 32768 | 83 | **0** | 0 |
| 65536 | 61 | **0** | 0 |

Steady traffic at every length on the ladder is clean. So is an idle link - 30
seconds with no reader on the byte pipe, 6 exchanges, zero short - and so is
every upward length change.

**Three of those measurements were worthless and had to be redone.** The first
bracketed window put the `establish` call OUTSIDE the before-and-after
readings, so the one event that produces these was the one event not being
counted, and four lengths reported clean while the lifetime counter doubled
underneath. A window that excludes the thing being measured reports zero and
reads as a result.

### What they are

| transition | old / new | short exchanges |
|---|---:|---:|
| 65536 -> 256 | 256 | 201, 200 |
| 65536 -> 512 | 128 | 111 |
| 32768 -> 256 | 128 | 0 |
| every upward change | - | 0 |
| idle, and traffic at any length | - | 0 |

**The count is the ratio.** Dropping from 65536 to 256 is a ratio of 256 and
costs about 201 short exchanges plus the 23 that completed - 224 armings
against a predicted 256. Dropping to 512 is a ratio of 128 and costs 111 plus
30 - 141 against a predicted 128.

The mechanism follows from that arithmetic. The controller clocks one
65536-byte transfer as a single chip-select assertion, about 42 milliseconds
at a 12.5 MHz bus. The coprocessor takes the new short length one arming after
it answers the exch verb, which lands INSIDE that assertion - so it completes
a 256-byte chunk, re-arms, completes another, and goes round about
`old / new` times before the controller's one long transfer ends. The first
chunk is valid and closes the settling window; the rest are short, and the
transmit engine underruns on each because the slot it is re-armed with has
already been clocked.

**32768 -> 256 reads 0 and that is a timing margin rather than a different
mechanism.** Its in-flight transfer is half as long, so the apply more often
lands after the transfer has ended. Expect it to show the behavior
occasionally.

### Why this is not being repaired today

It is bounded, it recovers with nothing lost, and it is a cost paid once per
downward change rather than per exchange:

- `size_reverts` **0** across every one of these transitions - neither end
  abandons the length;
- `arm_failures` 0, `rx_dropped` 0, `rx_oversize` 0, `spi_ovr` 0;
- the establish reports **ok** every time, and `tools/linklen.py` passes 9 of
  9 from the fallback to 65536 with zero bad checks;
- the payload is not lost. The controller's long transfer fails its check and
  is discarded, and the driver reissues it at the new length.

The cost is one long transfer's wire time and about 200 wasted armings, on a
step that a sweep takes once when it returns to the fallback.

### The repair, identified and scoped, not applied

**Do not apply a staged length while chip select is asserted.** The
coprocessor would then take the new length at a real boundary instead of in
the middle of the controller's transfer, and the transition would cost one
exchange rather than `old / new`. It is the same discriminator that fixed the
stall path earlier today, and it is already proved to work on this part.

What stopped it being done here: the apply lives in `shared/x8h7_xchg.c`,
which is platform-free by design and compiled for both ends with host
selftests over it, so it cannot read a pin. Threading "the controller is
mid-transfer" into that layer changes its interface and its selftests, which
is a larger change than the behavior currently justifies. Recorded so the
next person reaches for the right change rather than rediscovering the
measurement.

## 2026-12-04, twelfth pass - the envelope, nine rungs by nine lengths by six bus clocks

The deliverable Stage B step 9 asked for. The old log was erased first: every
row in it was taken at the 256-byte fallback, so it measured one length and
read as an envelope. 318 rows now, one table per rung.

### The envelope

| core clock | points of 54 | checks bad | what it carries |
|---:|---:|---|---|
| **480 MHz** | 54 | 0 of 67278 | the whole ladder, 256 to 65536, clean |
| **240 MHz** | 54 | 0 of 64539 | the whole ladder, clean |
| **120 MHz** | 54 | 0 of 55061 | the whole ladder, clean |
| **64 MHz** | 54 | 0 of 45172 | the whole ladder, clean |
| **32 MHz** | 54 | 3 of 32368 | the whole ladder, 0.009% |
| **24 MHz** | 35 | 7689 of 18591, 41% | eight of nine lengths; 4096 unreachable |
| **16 MHz** | 6 | 20820 of 24824, 84% | the fallback only, and badly |
| **8 MHz** | 6 | 19705 of 22415, 88% | the fallback only, and badly |
| **4 MHz** | 0 | - | nothing. Zero transfers, no verb answers |

**32 MHz is the slowest core clock that carries every length at every bus
clock.** That is the headline number and it is four rungs below where this
work started.

**24 MHz is the degradation edge.** It establishes eight of the nine lengths -
256, 512, 1024, 2048, 8192, 16384, 32768 and 65536 - and loses 4096 alone,
which is a gap in the middle of the ladder rather than a ceiling. Two in five
exchanges fail their check there and are **discarded**, so it carries traffic
at the cost of losing two fifths of it rather than refusing the length.

**NOTHING IS RETRIED, and this sentence said it was until 2026-12-05.** There
is no retransmission anywhere in this link. A failed check drops the superframe
before its header is parsed and counts it; the outgoing slot is freed the
instant it is clocked, before and regardless of what the far end made of it;
and no acknowledgment ever travels back, so neither end can learn that a
particular exchange was lost. The rung keeps carrying traffic because the
writer keeps writing new data, not because anything resends the old. Two in
five exchanges failing is therefore two fifths of the payload gone, which is a
different statement from the one this line used to make.

**16 and 8 MHz are the same shape as each other.** Both answer `whoami`, both
report their clock, both establish the fallback at all six bus clocks, and
both fail about six exchanges in seven. They declare a capability and then
cannot honor it, which is the condition the announcement fields exist to make
visible.

**4 MHz is the other kind of failure.** The gate does not answer at all -
`crc_errors=0, resyncs=0`, so nothing reaches the host decoder - and the
controller counts **zero transfers** while correctly parked at the 256-byte
fallback, with `x8h7_h7_pkt_get: timeout expired` in the kernel log. The
coprocessor does not service the bus at that clock. Reverted, and the board
left on 480 MHz.

### What this measures that the four archived rungs did not

Those were taken with 8-bit words, the check field two bytes past the
transferred length, and a controller burst that varied with the length. Every
length here takes the controller's largest burst - 128 bytes - because the
check field moved inside the transferred length and a word became four bytes,
so the length axis is now the only thing varying along a row.

### Two faults found by running it, both in the recording rather than the link

**A stale boot default cost the 32 MHz rung two gate attempts.** Each sweep
ended by restoring `BOOT_DEFAULT = 1024`, describing a driver that booted at
1024 - which driver patch 0021 retired in favor of the fallback. The step had
always FAILED while no length above the fallback could be established, so it
printed COULD NOT and left the link at 256, which happened to be right. The
moment the length axis worked it succeeded, and every reflash then booted a
coprocessor at 256 against a controller at 1024. At a 32 MHz core with the
6.3 MHz park those mismatched exchanges are **3.2 seconds apart**, so the
driver needs about 26 seconds to reach its eight-strike revert while
`m7load gate` waits 2. Nothing about it was the rung: re-gating after the
driver retreated passed first time. Now ends at the fallback, with two
selftests on it.

**The 8 MHz run recorded six rows that no point could name.** The core clock
rides on a coprocessor verb reply sampled around each timed point, and at that
rung not one reply arrived under load - so every row went into the log with
the column empty and the table was named `measured_unknown-clock.md`. The verb
answers perfectly well when the link is idle, which `m7load gate` had just
proved, so the clock is now read ONCE before any traffic and used when the
rows say nothing. A run-start reading that disagrees with the rows still names
neither, because that means the part was reflashed under the run. Four
selftest cases, 78 to 82.

The six rows were repaired in place from the rung the tool had already gated -
`core_mhz` and the `-unknown` suffix on `run_id`, the only two columns derived
from the per-point reading, with every other column verified byte-identical -
and the table renamed. **Its own Conditions block still reads "coprocessor
core clock | not reported by this image"**, which is true of that run and is
left as it was rather than edited into agreement with the filename.

### A known gap in the tables, not in the link

Every rung has `n/a` in the two coprocessor-sourced tables at **256 and 512
bytes on the 6.25 MHz bus only**, and never at 1024 or above. It is identical
at a 480 MHz core and a 32 MHz one, so the coprocessor's speed is not in it.

`ask_coprocessor` does ONE `os.read` of the byte pipe. The reply is about 880
bytes and the pipe delivers it in chunks of `length - 8`: 248 bytes at a
256-byte exchange, 504 at 512, 1016 at 1024. The two fields the sampler needs,
`isr_us` and `thread_us`, are fields 18 and 19 of about 45, so a single chunk
at 256 cannot hold them and at 512 the boundary falls beside them - which is
why the slowest bus, where chunks arrive too far apart to coalesce before the
read is serviced, is the one that loses them.

The transfer, rate and check columns for those same points are present and
clean. **It was left alone deliberately during the sweep**, because changing
the sampler between rungs would make the finished rungs incomparable with the
remaining ones. The repair is to loop the read until the reply is complete or
the deadline expires.

## 2026-12-04, thirteenth pass - the sampler reads until the pipe goes quiet

`ask_coprocessor` in `tools/linktable_board.py` took a single `os.read` and
returned whatever had arrived. The reply is about 880 bytes and the byte pipe
hands it over one exchange's payload at a time - `length - 8`, so 248 bytes at
a 256-byte exchange, 504 at 512, 1016 at 1024 and above - and the fields the
caller needs span the whole report, `exchanges` on the first line and
`isr_us` eighteenth of about forty-five. One read at the two shortest lengths
could return the first chunk alone, which loses them, so the differencing was
skipped and the cell printed `n/a`.

It now reads in a loop: the first read waits the full `seconds` for the round
trip, and each read after it waits only `quiet` - 0.25 s - because a reply
already arriving continues at one chunk per exchange, which is sub-millisecond
at every rate this link runs. Silence for that long means the reply is
complete.

**Not by parsing the frame header**, which would be exact and would put a
second implementation of the frame layout on the board for the host's tested
one to drift from. A quiet period needs no knowledge of the format, and a
window set too short truncates the reply and prints `n/a` - the same answer as
before rather than a wrong number.

**Measured, at the two points that had never reported:** 256 and 512 bytes on
the 6.25 MHz bus now read 4.3% coprocessor load and 0.0 dropped, where both
read `n/a` in all eight rung tables. 1024 and 65536 at 25 MHz still read 12.9%
and 15.8%, so nothing that already worked changed. The cost is two extra quiet
windows per point, about 27 seconds on a 54-point rung.

**The eight tables in the tree still carry the gap**, because they were taken
before this. Only the coprocessor-load and dropped-exchange columns at 256 and
512 on the slowest bus are affected; every rate, timing and check figure in
them was never touched by the sampler. Refilling them means reflashing each
rung, so it is a re-sweep rather than a patch, and the envelope's conclusions
do not depend on those cells.

## 2026-12-04, fourteenth pass - the envelope re-swept with the sampler fixed

The eight rungs that had rows were swept again, the 317 pre-fix rows removed
from the log by run id, and every table rewritten. 351 rows now, all taken
with `ask_coprocessor` reading until the byte pipe goes quiet.

| core clock | points | checks bad | the whole ladder? |
|---:|---:|---|---|
| **480 MHz** | 54 | 0 of 67144 | yes, clean |
| **240 MHz** | 54 | 0 of 64364 | yes, clean |
| **120 MHz** | 54 | 0 of 54989 | yes, clean |
| **64 MHz** | 54 | 0 of 45060 | yes, clean |
| **32 MHz** | 54 | 9 of 32281, 0.03% | yes |
| **24 MHz** | 69 over two sweeps | 15925 of 43835, 36% | no - varies, see below |
| **16 MHz** | 6 | 20239 of 23166, 87% | the fallback only |
| **8 MHz** | 6 | 17334 of 18953, 91% | the fallback only |
| **4 MHz** | 0 | - | nothing; produced no row to re-sweep |

The conclusions of the twelfth pass stand unchanged: **32 MHz is the slowest
core clock that carries every length at every bus clock**, 24 MHz is the
degradation edge, 16 and 8 declare the fallback and then fail most of it, and
4 MHz does not service the bus.

### The gap is closed on six rungs and is the RUNG on the other two

256 and 512 bytes at 6.25 MHz now report the coprocessor's load and its
dropped count on 480, 240, 120, 64, 32 and 24 MHz - 95.7% at the top rung,
where all eight tables previously read `n/a`.

**16 and 8 MHz still read `n/a` there, and that is not the sampler.** Their
coprocessor row is `n/a` at nearly every bus clock, not only the slowest,
because those rungs fail 87% and 91% of their exchanges and the verb round
trip the sampler depends on does not survive that. A rung that cannot answer
a question is a different thing from a reader that threw the answer away.

### 24 MHz is not reproducible point for point, and that is the finding

Three sweeps of it produced **35, 29 and 40** points. The stable rungs gave
exactly 54 every time. So its entry is a range rather than a figure, and
which lengths it carries moves between sweeps - the earlier pass recorded
4096 as the one unreachable length, which was true of that sweep rather than
of the rung.

Both post-fix sweeps of it are kept in the log on purpose. The csv is the
record ACROSS runs and the markdown is one run, so two runs of a rung that
varies is what that split is for.

### Two defects this exposed, one fixed and one left visible

**A guard stopped the 24 MHz table being replaced, correctly, and silently as
far as the operator was concerned.** `linktable.py` refuses to let a short run
overwrite a longer table, because a two-point check destroyed a thirty-point
reference sweep on 2026-12-01. The re-sweep came back with 29 points against
the stale table's 35, so it appended its rows and left the table alone - and
the only sign was the absence of a line nobody was looking for.

`tools/rungs.py` passes `--force-results` now, and the reasoning is what makes
it safe rather than the flag: that driver always sweeps the full ladder, so a
short result is a rung degrading and its new table is the current truth about
it. The guard stays in force for anything run by hand, and a selftest asserts
the ladder is never a subset, because that assumption is the only thing
holding the argument up.

**A negative idle percentage, left in the table rather than clamped.**
`measured_16MHz.md` reports **-129.5%** of the coprocessor left idle at a
12.5 MHz bus. The figure is differenced from two counter reads bracketing the
window, and on a rung failing most of its exchanges the busy time attributed
to the window can exceed it. Clamping it would put a plausible number where
there is no measurement; it is left as it is, with this entry as the
explanation. The cell is on a rung that fails 87% of its checks, so nothing
rests on it.

### Also fixed by this pass, without being aimed at

The 32 MHz rung gated **first time**, where it had failed twice before. That
was the stale `BOOT_DEFAULT = 1024` of the twelfth pass: every sweep now ends
at the fallback, so a reflash boots both ends into the same length.

## 2026-12-04, fifteenth pass - the negative idle percentage

`measured_16MHz.md` published **-129.5 percent of the Cortex-M7 left idle**,
and `measured_24MHz.md` carried five more negative cells. A fraction of a
core's time cannot be negative, so the figure was not a reading.

### Where it came from

`co_pct` is the coprocessor's busy microseconds per exchange **it serviced**,
divided by the controller's microseconds per **transfer**:

```
co_us_per_xfer = co_thread_us / co_exchanges      # the coprocessor's count
co_pct         = co_us_per_xfer / us_per_xfer     # the controller's period
co_idle        = 100 - co_pct
```

Those two denominators count different populations, and on a healthy link
that does not matter because they are the same number. On a rung failing most
of its exchanges it matters completely: the coprocessor COMPLETES few while
the controller CLOCKS many, so the numerator is inflated by the ratio between
them and the quotient passes 100.

Dividing by the coprocessor's own exchange count rather than by the window is
deliberate and still right - the window is widened by two verb round trips by
a varying amount, which read as 7% to 97% across the long lengths before it
was changed. The defect is not the divisor, it is that nothing checked the
result was a fraction.

### The repair, and why not the two obvious ones

**Floored at zero, with the points named underneath.** A core whose busy time
per serviced exchange meets or exceeds the controller's exchange period has no
idle time, and that much the figure does establish. What it does not establish
is how far past 100 the load truly is, so the computed load is printed under
the table as its own number rather than folded into the grid:

```
| 256 | n/a | n/a | 0.0 | n/a | n/a | n/a |
**A `0.0` above is a core with no idle time left, not a core doing nothing.**
- 256 bytes at 10.0 MHz: 195.1% computed load
```

**Not published as the negative.** It reads as a measurement and there is no
quantity it measures.

**Not dropped to `n/a`.** That column is already full of `n/a` at the two
slowest rungs because the verb the sampler needs does not survive them. An
`n/a` here would be read as one of those, so a reader would conclude nobody
had asked the question - when what happened is that the core answered and had
no headroom left.

Four selftest cases, 82 to 86: no cell in a results file carries a negative
percent, an oversubscribed core reads 0.0, the computed load is named under
the table, and a core with headroom is untouched by the floor.

### Both tables regenerated on hardware

24 MHz and 16 MHz were the only two affected - the mechanism needs a rung that
fails most of its exchanges - and both were re-swept. No negative cell remains
in any of the eight tables. 16 MHz now names one oversubscribed point at
195.1% computed load, and 24 MHz one at 109.4%.

### One run per rung, and the envelope as it now stands

| core clock | rows | points the table counts | checks bad |
|---:|---:|---:|---|
| 480 | 54 | 54 | 0 of 67144 |
| 240 | 54 | 54 | 0 of 64364 |
| 120 | 54 | 54 | 0 of 54989 |
| 64 | 54 | 54 | 0 of 45060 |
| 32 | 54 | 54 | 9 of 32281, 0.03% |
| **24** | 34 | **31** | 7871 of 18860, 42% |
| **16** | 6 | 6 | 18498 of 23268, 80% |
| 8 | 6 | 6 | 17334 of 18953, 91% |

The degraded rungs had been swept more than once, 24 MHz four times, and every
sweep appended - so the log carried three runs of it and two of 16 MHz while
each table described only the newest. **The log holds one run per rung now**,
the newest, which is the run its table describes. 75 rows of earlier sweeps
were dropped, checked rung by rung so that none could lose every row and none
could keep fewer rows than its table claims.

**24 MHz keeps 34 rows against 31 points in its table, and the difference is
a reading.** Three of its points - 512 bytes at 8.33 MHz, 1024 and 2048 at
6.25 - completed no transfer at all: they carry an empty transfer count and
zero microseconds. The table counts points that produced a figure, so it
leaves them out; the log keeps them, because a length and clock that was
attempted and moved nothing is the shape of the boundary rather than a gap in
it.

**What the repeats showed, kept here since the rows are gone.** The stable
rungs returned exactly 54 points on every sweep. 24 MHz returned **35, 29, 40
and 34**, and which lengths it carried moved with them - the twelfth pass
named 4096 as its one unreachable length, which was true of that sweep rather
than of the rung. Its entry is a range and the figures above are one sample
from it.

## 2026-12-04, sixteenth pass - 0.1.8, and a bounded pause that was tried and withdrawn

The version moves to **0.1.8**, which is the bump the standing rule reserved
for the image that carries the link at the slow core clocks. The criterion and
the reasoning are in the block above `FW_VERSION` in `m7/src/main.c`; the
measurement is `sweep_log.csv` and the eight rung tables.

**The gate reset proved itself.** `length_gate.csv` is keyed on the version
rather than the image digest, so the bump invalidated the pass. A sweep was
attempted immediately and refused:

```
linktable: REFUSED. The length axis has no recorded pass for fw '0.1.8'.
    Run this first, at 64 MHz or above:
```

That is the whole point of keying it there: new code re-proves the length axis
before any figure taken from it is believed.

### The deadlock

Running the gate on 0.1.8, all nine lengths passed with zero bad checks and
then the **return to the fallback from 65536 bytes failed**: no reply to the
exch verb, and the link never came back. Read from the controller, which was
the half still working: `exchange_bytes` 256, and `transfers` **frozen** - no
delta at all over two seconds.

So the coprocessor was left armed for 16383 words while the controller clocked
64, chip select asserted on a transfer that can never complete. Nothing
completes, so no completion arrives to arm the next exchange, and neither
end's idle run can advance because advancing it needs an exchange to finish.
Recovered by a reflash.

**The chip-select test of the ninth pass is what leaves it there.** It returns
"paused, leave it alone" for as long as chip select is asserted, with no
bound - and the stall thread's own comment says why that matters: "WITHOUT
THIS THE LINK WOULD STOP FOR GOOD. Nothing else arms the engine." A pause the
controller will end is right to wait out. A pause nothing will end is this.

### The bounded fix, and why it is not in the tree

Tried: count consecutive paused passes and, past eight of them - the thread
polls every 50 ms, so about 400 ms, where a queue refill is microseconds -
treat it as stranded and recover anyway.

**It cost the ceiling its establishment.** With the bound in place, 65536
bytes stopped establishing at all, three attempts out of three, with
`stall_stranded` reaching 204. The bound fires during a legitimate length
change, where a frozen count with chip select asserted is exactly the expected
cost and the settling window exists to ride it out - and each firing spends a
settle credit through `x8h7x_note_stopped`, so 261 of the window's 256 were
spent and the length reverted before the controller could follow.

Withdrawn rather than shipped. The configuration in the tree passed the
nine-length gate twice with zero bad checks at every length; the bounded one
could not establish the top length at all.

**What a real fix has to separate**, which neither version does: a frozen
count during a switch the other end will complete in milliseconds, from a
frozen count after the other end has already settled somewhere else. Both look
identical to the coprocessor. Suppressing the recovery while the settling
window is open does not work either, because in a true strand no event ever
spends the window, so it never closes and the wait is unbounded again. The
discriminator probably has to come from the controller - which knows what
length it is clocking - rather than from this end guessing.

### The hazard as it ships: intermittent, and NOT cleanly clock-ordered

Counted rather than characterized, because the first two observations
suggested a clean "the fast rung loses" story and the next one contradicted
it. Every occurrence is the same transition - the return from 65536 bytes to
the fallback - and every one needed a reflash:

| core clock | the return failed | the return worked |
|---:|---:|---:|
| 480 MHz | 3 (two gate runs, one sweep) | 1 sweep |
| 240 MHz | 1 sweep | - |
| 120 MHz | - | 2 sweeps |
| 64 MHz | 1 sweep | 1 gate run, 1 sweep |
| 32 and below | - | every sweep |

So it is a **race, more frequent at the fast rungs and not confined to
them** - 64 MHz both failed and passed it within half an hour, on the same
image. A clock-ordered explanation does not survive that, and the honest
statement is that the window this lands in is short and the core clock only
shifts the odds.

**It costs no data.** `tools/linktable.py` restores the fallback as its last
act and writes the log rows and the table afterwards, so a rung whose return
deadlocked still recorded its 54 points - which is why the 480 and 240 tables
in this tree are complete despite both having hit it.

**The gate is run at 64 MHz**, which `tools/linklen.py` recommends in its own
refusal message, and the 0.1.8 pass in `length_gate.csv` was taken there. The
480 MHz failure is in that file too rather than being quietly replaced: a gate
whose result depends on which rung it ran at is worth leaving visible.

### The envelope on 0.1.8, every row taken on this version

All nine rungs rebuilt, flashed and swept again after the bump, the pre-0.1.8
rows dropped, and one run kept per rung - the newest, which is the one its
table describes.

| core clock | points | checks bad | establishes |
|---:|---:|---|---|
| 480 | 54 | 0 of 67198 | all nine lengths |
| 240 | 54 | 0 of 64271 | all nine lengths |
| 120 | 54 | 0 of 55053 | all nine lengths |
| 64 | 54 | 0 of 45085 | all nine lengths |
| **32** | **50** | 9 of 28095, 0.03% | all nine; four points lost at 1024 bytes |
| 24 | 33 | 7043 of 17286, 41% | eight of nine |
| 16 | 6 | 19104 of 23851, 80% | the fallback |
| 8 | 6 | 19131 of 21121, 91% | the fallback |
| 4 | 0 | - | nothing; no verb answers |

**32 MHz returned 50 points where the pre-bump sweep returned 54**, and the
four it lost were all at 1024 bytes rather than at a length it could not
reach. Nothing in 0.1.8 touches that; the rung is simply not reproducible
point for point, which 24 MHz has been saying all day at 29, 33, 34, 35 and
40. The four fast rungs return 54 every single sweep.

So the envelope's boundary is a band rather than a line: **everything at and
above 64 MHz is solid, 32 MHz establishes the whole ladder and drops a few
points of it, and 24 and below degrade in the order their clocks suggest.**
Each markdown is one sweep and says so in its own header; the figures above
are the sample in `sweep_log.csv`.

## 2026-12-05, seventeenth pass - 0.1.9, the wedge closed and the bound made right

The hazard the sixteenth pass shipped with is fixed, and the fix is the one
the sixteenth pass said would be needed: the discriminator comes from
whether the controller is making progress rather than from this end guessing
at a level.

### What the fault was

Returning from 65536 bytes to the fallback, the coprocessor was left armed
for 16383 words while the controller clocked 64. Nothing completes, so no
completion arrives to arm the next exchange, and neither end's recovery can
advance because advancing it needs an exchange to finish. The cure was a
person reflashing the part.

**The chip-select test is what left it there**, returning "paused, leave it
alone" for as long as the line was asserted, with no bound. That verdict is
right while the controller refills its queue and wrong for a pause it will
never end - and the level is identical in both cases, so no reading of it
can tell them apart.

### The fix: the bound is progress, not time

A refill pause ends by itself, so the question is not how long the pause has
lasted but **whether the outstanding-frame count has moved since the last
poll**. Those polls are 50 milliseconds apart where a queue refill is
microseconds, so a count frozen across consecutive polls has stopped
whatever the level says. Eight consecutive frozen polls - 400 milliseconds -
is the bound, and a pause the controller will end is still waited out
without one, which is the property that had to survive.

The chip-select level is still read and still counted in `stall_paused`,
because which shape a frozen count has is worth knowing. It no longer
decides anything.

### Why the withdrawn attempt failed, which was not its bound

The bounded version of the sixteenth pass used this same eight. What was
wrong with it was calling `x8h7x_note_stopped` on **every firing**. That
function spends a credit from the settling window; the frozen condition
recurs on every poll for as long as the controller has not followed a length
change; so all 256 credits went inside one switch - 261 were counted - the
length reverted before the controller could follow, and 65536 bytes stopped
establishing three attempts out of three.

So the verdict is now **one per run, not one per poll**. A stop re-arms and
asks for a clock, which is free and is what a switch in progress needs, and
the length is only abandoned after 64 consecutive recoveries have produced no
valid exchange. The first valid exchange resets the run, exactly as it closes
the settling window.

### And it can no longer need a reflash

If no length this end chooses restores exchanges for about thirty seconds,
the part restarts with `BOOTEPOCH_REASON_WEDGE` in a register the reset does
not clear, and `whoami` reports it. A commanded hold is exempt, as it is for
the mute limit, because back pressure has no deadline. This is the last
resort and the measurement below is that it was never reached.

### Measured, 480 MHz, eleven full length ladders

`tools/linklen.py` run eleven times on one flash of 0.1.9. The ladder ends
by returning from 65536 bytes to the fallback, which is the transition that
wedged.

| | |
|---|---|
| ladders run | 11 |
| **passed** | **11 of 11**, nine of nine lengths every time |
| bad checks | 0, at every length of every run |
| exchanges | 42952 |
| length changes (`settles`) | 99 |
| `short_exchanges` | 0 |
| `size_reverts` | 0 |
| `stall_frozen` | 1190 |
| `stall_giveup` | 1 |
| restart reason | none recorded, so the part never rebooted |

**0.1.8 failed this same return 3 times in 4 at this same rung.** Eleven
consecutive passes against that rate is about one chance in four million, so
the transition is fixed rather than lucky.

`stall_frozen 1190` over 99 length changes is the repair working, about
twelve frozen stretches a change, each re-armed with the length kept.
`size_reverts 0` is the number that separates this from the withdrawn
attempt: **no length was abandoned at all.** `stall_giveup 1` is the
escalation firing once in 99 changes, and it cost nothing - it landed while
the link was already at the fallback, which is why no revert was counted.

**The backstop was never reached.** `restart` reads "no reason recorded" after
twelve minutes and eleven ladders, so every repair was the primary path.
A last resort that has never fired is also a last resort that has not been
tested on hardware, and that is stated rather than claimed otherwise.

### What this does not change, and one thing it leaves open

`spi_udr` reached 363 over 42952 exchanges. Transmit underruns are not new
and 0.1.8 had them; with `short_exchanges 0` and no bad check at any length,
none of them reached the data. Whether re-arming after a frozen count is
itself producing some of them is open and is a question about cost rather
than correctness.

**The sweep log and the eight rung tables are still 0.1.8.** Every row in
`sweep_log.csv` and every `measured_<N>MHz.md` was taken on the previous
version, so the envelope is one version behind the firmware until a re-sweep
is run. The length gate has a 0.1.9 pass, so a sweep is permitted; nothing
has been swept.

### A false clean found in the gate while using it, and NOT fixed

`linklen.attest_lookup` selects the last row for a version whose `result` is
`pass` and never looks at which lengths that row covered. So a one-length
run - `--sizes 65536`, which is the natural way to exercise one transition
repeatedly - records a pass that **shadows the nine-length pass** and makes
`tools/linktable.py` report "the length axis was proven on this build" on the
strength of a single length. That is the shape this tree keeps paying for: a
list-based check that is evidence only about the entries it holds.

It was avoided here by running the full ladder eleven times instead, which is
why the trials above are ladders rather than single transitions. The defect
is in the gate, is not fixed, and is recorded so the next person reaching for
`--sizes` on the real attestation file knows what it does.

## 2026-12-05, eighteenth pass - the single-cell peak is gone, and no instrument was built to find that out

The open item asked for the core's own `DWT_LSUCNT` - "one firmware field, no
probe" - to settle a cell of the length-by-clock grid costing three to eight
times its neighbors. **The field was not built, because the peak is not there
any more.**

### Why the data already held the answer

The peak was recorded when the controller's burst was a factorization accident
of the transferred length. `spi-imx.c` picks its water mark as the largest
value from 32 down that divides the transfer, and the transfer was then the
exchange plus two - so the burst ranged from **2 at 512 bytes to 31 at 65532**
across the ladder, and 512's two-byte burst was the worst case reachable.

The word-unit change retired exactly that. The transferred length is now a
whole number of 32-word bursts at every length, so the water mark is always
the largest one. **That removed the dominant term in the peak's recorded
cause-space without anybody looking for the peak.**

### The test, on rows already in the log

`sweep_log.csv`, every row taken on the current arrangement:

| | |
|---|---|
| rows | 358 |
| `burst` values present | **128, and nothing else** |
| cells with a clock neighbor each side | 237 |
| cells deviating 1.5x or more from the mean of their two neighbors | **0** |
| largest deviation anywhere | **1.26x**, 256 bytes at 8 MHz core |

The peak was three to eight times. The largest thing in the current data is
1.26 times, at the shortest length on one of the degraded rungs, which is
where ordinary noise lives.

**The first form of this test was biased and said 1.8x five times over.** It
compared each cell against the median of every other cell at that length -
but time falls as the clock rises, so the slowest clock sits above that median
on every row by construction. All five "findings" were the 6.30 MHz column of
different lengths, which is the trend and not a peak. Comparing against the
two ADJACENT clocks brackets the trend instead of ignoring it, and is also the
comparison the original observation used: "three to eight times its
neighbors". The biased form is recorded because its output looked like a
result.

### What this does and does not establish

**Does:** no cell of the nine lengths by six bus clocks, on any of the eight
core-clock rungs swept since the word-unit change, shows anything like the
peak. The water-mark accident it lived in is gone and is gone by construction
rather than by luck.

**Does not:** prove no (length, clock) pair anywhere could show one. The peak
moved with the length - 12.5 MHz at 16384 bytes, 10.0 MHz at 16428 - and
**16428 is no longer a length this project sweeps.** It was part of
`SIZES_BURST`, the ladder of odd lengths chosen to reach a high burst around
the old problem, and that ladder was retired when every length started
reaching the largest burst. So the claim is about the current ladder, which is
the ladder the envelope is measured on.

**The instrument stays unbuilt and the reason is written beside the item.**
`DWT_LSUCNT` would have cost a flash and a firmware field to measure a thing
that had already stopped happening; the standing rule that a flash is not a
debugging tool is what caught it - settle it from a counter the running image
already publishes, and the `burst` column already published it.

## 2026-12-05, nineteenth pass - 0.1.10 at 32 MHz, against the two versions before it

The same rung, swept three times on three versions. The window scales with the
core clock now, so 0.1.9 and 0.1.10 drove about fifteen times the traffic of
0.1.8 at the same rung and **only the rates are comparable**; the counts are
not.

| | 0.1.8 | 0.1.9 | 0.1.10 |
|---|---:|---:|---:|
| points of 54 | 50 | 52 | 47 |
| window a point | 1.5 s | 30 s | 30 s |
| checks | 28095 | 590399 | **415961** |
| bad checks | 9 | 737 | **157** |
| **bad rate** | **0.0320%** | **0.1248%** | **0.0377%** |

**0.1.10 restores 0.1.8's error rate while measuring fifteen times as much
traffic.** 0.0377% against 0.0320% is the same number for this purpose - the
difference is two bad checks' worth of rounding at this sample size - and the
wedge fix is kept. That is what the version was for.

### Where the errors are, which is the part that matters

| fw | lengths carrying errors |
|---|---|
| 0.1.8 | 256 (one cell), 512 (one cell) |
| 0.1.9 | 256 (all six clocks), **512 (four clocks, worst 1.405%)** |
| 0.1.10 | **256 only.** 1024 through 65536 are clean at every clock |

0.1.9's regression was concentrated at 512 bytes - two controller queue loads,
so exactly one refill pause sitting mid-exchange - and 0.1.10 has no errors at
any length above 256.

### WHAT THIS DOES NOT PROVE, and it is the specific claim one would want

**512 bytes did not run on 0.1.10.** Its first point aborted and the length
was abandoned, so the run carries no 512-byte data at all. The regression was
worst exactly there, so **this sweep does not demonstrate that 512 is fixed** -
it demonstrates that nothing above 256 is broken, which is weaker. The
argument that 512 is fixed rests on the mechanism and on the ladder gate,
where 512 established and carried clean traffic on 0.1.10 at 480 MHz, not on
this rung. A 32 MHz re-sweep that gets 512 to run is owed.

### The aborts, which cost four points and are not check errors

Two points ended `write_failed [Errno 90] Message too long`, which is
`EMSGSIZE` from the byte pipe refusing a write:

- 512 bytes at 6.25 MHz, which lost all six of that length's points
- 1024 bytes at 12.5 MHz, which lost the three above it

The driver sizes what it will accept from the exchange length in force, so a
write refused as too long means the host's view of that length and the
driver's disagreed at that instant. That is the establishment race surfacing
as a refused write rather than as a corrupt exchange - which is the better of
the two outcomes and still costs the point. 1024 has been the flakiest length
on this rung across all three versions: 2 points, then 4, then 4.

### A NEW observation, and not the peak closed in the pass above

One cell stands out in the error rates, reproducibly across two versions:

| 256 bytes | 6.3 | 8.4 | 10.0 | **12.5** | 16.7 | 25.0 MHz |
|---|---:|---:|---:|---:|---:|---:|
| 0.1.9 | 0.024% | 0.029% | 0.016% | **0.099%** | 0.021% | 0.004% |
| 0.1.10 | 0.027% | 0.012% | 0.027% | **0.249%** | 0.013% | 0.014% |

**256 bytes at 12.5 MHz is ten to twenty times its neighbors in CHECK ERRORS**,
on both versions. The pass above closed a single-cell peak in TIMING, measured
as microseconds an exchange, and that closure stands - this is a different
quantity on a different axis and must not be folded into it. It is recorded
here as an observation with two runs behind it and no explanation.

## 2026-12-05, twentieth pass - 512 bytes at 32 MHz is decided by code layout

Chasing the transmit underruns at 512 bytes and a 12.5 MHz bus produced a
fix, and then refuted it. The refutation is the result.

### The defect, measured against the version that did not have it

| | window | bad of checked |
|---|---|---|
| 0.1.8 | 1.5 s | **0 of 1454** |
| 0.1.10 | 1.5 s | 4, 10, 16, 35, 47 of about 1400 - **0.28% to 3.29%** |
| 0.1.10 | 30 s | **0.94% to 2.85%**, five runs |

**The longer window was ruled out first**, because it was the obvious
explanation and the 0.1.8 reading had only 1454 checks behind it. At the same
1.5 seconds 0.1.8 is clean and 0.1.10 is not, so the regression is real and
not an artifact of measuring twenty times as much.

**The stall path is not the cause.** `stall_frozen` and `stall_stranded` were
FLAT across all five of the long runs, so the verdict never fired. The
signature is one event in three counters - a transmit underrun, a short
exchange and a check error, agreeing within a percent each run - which places
the cost in the arming rather than in the recovery.

### The explanation that looked conclusive

0.1.10 cleared two stall-path statics inside `arm_exchange`, between the
transfer size and the enable. Nothing else touches those lines between polls
of the idle thread 50 milliseconds apart, so they are cold on every arming -
two cache line fills from a 32 MHz bus inside the one window that function's
own comment says must not be widened, because a reconfiguration that does not
finish before the controller's next falling edge opens the next exchange with
an unarmed engine.

Removing them, and recovering the invalidation by comparing the ARMED count
in `stall_reason` instead:

    512 B, 12.5 MHz, 1.5 s     0 of 1456, 0 of 1454, 0 of 1457, 0 of 1455
    512 B, 12.5 MHz, 30 s      0.038%, 0.035%, 0.000%

Against 0.1.10's 0.94% to 2.85%. A seventy-fold improvement, four clean short
runs, and a mechanism that reads correctly.

### And then the control refuted it

A second build with **those stores still removed**, differing only in whether
two diagnostic counters increment on every poll past the limit or once on the
crossing - a change inside the idle thread that cannot touch the arming path
at all:

| image | the only difference | 512 B, 12.5 MHz, 30 s |
|---|---|---|
| `5ae2cd02` | stores out of the arming window | **0.017%, 0.028%, 0.038%, 0.035%, 0.000%** |
| `978331c5` | and the counters moved into an `if` | **0.813%, 0.900%, 1.215%** |

**Each is reproducible.** `5ae2cd02` was measured, replaced by `978331c5`,
and then re-flashed and measured again - clean both times, with the dirty
image in between. So this is not drift, not temperature, and not the board
settling.

### What that means

**The underrun rate at 512 bytes and 32 MHz is controlled by code layout.**
The timing margin is thin enough that where the compiler places the hot path -
instruction cache lines, branch alignment - moves the rate by thirty times.
Two builds of the same logic straddle the defect.

Three consequences, and the second is the uncomfortable one:

- **512 bytes is the length that would show this.** 128 words is two
  controller queue loads, so it is the shortest exchange with a refill pause
  in the middle of it, and the only one where the pause lands in a short
  exchange rather than being amortized.
- **Both causal stories this project has told about 512 are suspect.** The one
  for 0.1.9 survives on counter evidence of its own - 533 short exchanges with
  `stall_frozen` actually firing - and the one above does not survive at all.
  A fix measured on one image and believed on its improvement alone is a
  layout lottery, and this is the second time today a plausible chain was
  believed before it was tested.
- **It revives `DWT_LSUCNT`, for a different reason than it was retired.**
  The single-cell TIMING peak that counter was first asked for is gone, closed
  earlier today against the burst column. A layout-sensitive load-store stall
  is precisely what the same counter measures, so the instrument is wanted
  again and the item in `NEXT.md` says so rather than pointing at the closed
  one.

### State left on the bench

0.1.11 carries both changes, neither claimed as a fix: the stores are out of
the arming window because cold-line stores do not belong in a window that
races the controller's falling edge, and the frozen counters increment once
per crossing because counting every poll past the limit reported 296 where 24
short exchanges had happened - a loop count wearing another unit, which is the
`flow_us` defect again.

The board runs `978331c5`, which is the image the committed source builds, and
**that is the dirtier of the two at about 0.9%**. Leaving the cleaner image on
the board would have left the tree describing something else. 512 bytes at
32 MHz is open.

## 2026-12-05, twenty-second pass - the classifier read a register out of its window, and the debug port does not have to reset the part

Two results, and the second corrects a belief this file established.

### The stall classifier: `remaining == 0` was the wrong test for finished

`stall_reason` treated an outstanding-frame count of zero as "already
finished" and anything between zero and the armed count as "part of an
exchange arrived and then the clock stopped". **The floor is one, not zero**,
and this project had already measured that twice without the two readings
being joined up:

| configuration | TSIZE | CTSIZE read |
|---|---|---|
| 8-bit frames, 2026 era | 256 | **1** - this file, line 1188 |
| 32-bit words, today | 63 | **1** |

The last frame is the check unit's and never passes the memory-access engine,
which is what the armed length being one less than the transferred length has
always meant. So every poll of an idle link fell through the test and declared
a stop.

**AND THE MANUAL SAYS IT CANNOT BE READ BETWEEN TRANSFERS AT ALL.** `SR.CTSIZE`
is "Number of data frames remaining in TSIZE"; `CR2.TSIZE` is "Number of data
at current transfer". Both describe the CURRENT transfer, and nothing reloads
CTSIZE when TSIZE is written. The vendor's own driver never reads it - zero
occurrences in 2600 lines of `stm32h7xx_hal_spi.c` - and decides "in progress"
from `CR1.CSTART`, a controller-mode bit this peripheral never sets.

Two other candidate discriminators were measured out before settling on the
floor:

- **chip-select level**: reads asserted on essentially every poll of an idle
  link.
- **chip-select edges**: a healthy 512-byte exchange was measured at **22.7
  releases**, so "an edge since arming" is always true. 668839 edges against
  29464 exchanges.

### What the one-line fix did, at a 32 MHz core

`first <= 1u` in place of `first == 0u`:

| | before | after |
|---|---|---|
| idle link `stalls` | 987 of 1020 exchanges | **0** |
| restarts on an idle link | every few minutes | **none** |
| 512 B at 12.5 MHz | 0.94% to 2.85% | **0.000, 0.014, 0.000, 0.000%** |
| 256 B | 0.249% worst | 0.019% |
| 1024 B | - | 0.000% |
| 65536 B | - | **0.000%**, `size_reverts 0` |
| underruns | hundreds | **9 in 191152 exchanges** |

`stalls 0` across all of it: the classifier never fired once, idle or loaded.

**AND IT GIVES THE LAYOUT CORRELATION A MECHANISM, which retires the claim
that 512 bytes was decided by code layout.** Under load the misfire was
smaller but present: +80 stalls alongside 146 bad checks, about two damaged
exchanges each, and each stall re-arms - which calls `dma_reload`, disables
the stream under a live transfer, and is the documented way to produce exactly
this signature. Layout changed how often a poll landed in the bogus state.
Remove the misfire and both numbers go to zero.

### 8 MHz is a real limit, not this defect

512 bytes established and then reverted three times. At the fallback,
**40517 bad checks of 41763 completions - 97%** - and the link completes about
one exchange a minute, which is why no verb answers inside its two-second
timeout. `stalls 0` and `stall_frozen 0` throughout, so the classifier is not
implicated. The recorded envelope had 8 MHz failing 91%; this is that, not an
improvement and not a regression.

### The debug port does not have to reset the part

**This file says it does**, under the entry where counters read zero and a
diagnosis was built on them: "They read zero because attaching resets the
core." That was true of the invocation used and is **not a property of the
debug port**.

The vendor's `openocd_script-imx_gpio.cfg` ends with `init` / `targets` /
**`reset halt`**, and drives the reset pin through `reset_config srst_only
srst_push_pull`. Two changes and nothing else - `reset_config none`, and drop
`reset halt`:

```
0x24040d30 (nss_edges_n)     362863  then  362869
0x24040d14 (eot_n)            41763  then   41764
```

Non-zero, and MOVING. A reset would have zeroed both. Nothing was halted
either: a Cortex-M7 serves debug memory reads through its own bus access port
while the core runs, which matters twice over here because this file also
records a running core that could not be halted at all.

**Why it is worth having.** The link is the channel that breaks, and every
counter this firmware publishes is read through a verb, so the whole
diagnostic surface disappears with the thing being diagnosed. At 8 MHz that
happened: no verb answered, and the 97% figure above was read out of memory
instead. `tools/m7peek.py` and `tools/openocd_peek.cfg` are that channel.

**Addresses are not hardcoded in it, deliberately.** The counters are
`static`, so a different image moves them, and an address from one build read
against another returns a plausible number from the wrong variable. The tool
takes `--addr` and tells the caller to get them from `nm` on the ELF of the
image that is actually running.

## 2026-12-05, evening: a flash carrying two unit and width fixes, and the ELF kept so the debug port can be used

Flashed from commit `3c99f60`, built Dec 5 2026 17:24:47, still `fw 0.1.11` -
the version moves on a met criterion and this is not one. Built, flashed,
verified, gated and confirmed by `tools/rungs.py 480 --no-sweep`; `--no-sweep`
so no row entered `sweep_log.csv`, which is checked and did not move.

Gates run by hand first: `tools/linkcheck.py` 87 checks passed, exit 0;
`tools/linkpair.py` both ends agree on all fourteen paired constants. The
coprocessor build and the simulated-target build both compile.

**Fix one: the status announcement was sending words under a byte-valued
key.** `X8H7X_EXCHANGE_MAX` counts words, and `links_add_u32` sent it raw
where the driver sends that key in bytes. Before, from the `proto` verb on
one link with one ceiling:

```
peer_exchange_max 65536      <- the driver, in bytes
pkg exchange_max  16384      <- this end, in words
```

After the flash:

```
peer_exchange_max 65536
pkg exchange_max  65536
```

The constant is now `X8H7X_EXCHANGE_MAX_WORDS`, which made the compiler walk
all thirteen uses. It was the third site of that one confusion - the arena
carve and the `wire` verb's two reported figures had each been found and fixed
separately, and each pass corrected the sites it opened.

**Fix two: `fill_total` was printed through a 32-bit cast of a 64-bit
counter.** It is the only measure of how many bytes this side produced, and
the host sizes every loss against it. At the ceiling this link carries about
1.5 MB a second, so the cast wrapped after roughly forty-five minutes of
saturated traffic. Read back after the flash, armed and then disarmed:

```
fill_bytes 240  ... fill_total 0
fill_bytes 0    ... fill_total 4630726
```

**And `tests/linkframe/` compiles again.** It still named
`X8H7X_EXCHANGE_BYTES`, renamed to `..._WORDS` when the length moved to
words, so the simulated-target selftest had been unbuildable since - the whole
no-hardware half of this project's verification, with nothing saying so. It
now prints every exchange constant in words AND in bytes on adjacent lines,
which is what would have shown fix one by reading the output. **It still
cannot RUN here**: `qemu-system-arm` is not installed in the build distro, and
a native build additionally needs the tightly-coupled-memory section
attributes to degrade off-target.

**The ELF is kept, which is the point of flashing now.** The missing
measurement on `docs/returnpath.md`'s open question is the coprocessor's own
counters bracketed around a capture window, and no verb can take it because a
verb is link traffic inside the window being measured. `tools/m7peek.py` can,
and needs `nm` on the ELF of the running image. Both are outside the
repository, beside the signing material:

```
bin/x8images/m7-480-bd53fb8.elf     1158916 bytes
bin/x8images/m7-480-bd53fb8.bin       48240 bytes
  raw image sha256 0b24f580a314a61e621a9879fa04226fa9383a19fb0013633f72f74b9f0f6dd4
```

Addresses resolved out of it, and read back off the running part through the
debug port with no reset and no halt:

```
address             first       second    moved
0x24040cf8              0            0        0   check_errors_n
0x24040d04          19328        19328        0   dwt_arm_n
0x24040db4              0            0        0   spi_udr_n
0x24040dc4              0            0        0   stall_paused_n
```

`dwt_arm_n` non-zero at a plausible value is the address set being right.
**Nothing moved because nothing was happening** - the controller owns the
clock and had nothing to send, so no exchange occurred in those two seconds.
That is the state this tool reports as "up but idle", and it is the correct
reading here rather than a failure: a fresh boot with `check_errors_n`,
`spi_udr_n` and `stall_paused_n` all at zero. Sampling it under load is the
next measurement and needs no further flash.

## 2026-12-05 - the slave-select interrupt removed, and 480 MHz unchanged by it

Firmware 0.1.11, raw image sha256
`3323718e1f7c1cb195af7a459db3e5f9106f9853f24d4d668e40f660133a0d30`, flashed at
the 480 MHz rung and confirmed. `X8H7_NSS_COUNT` is 0, so the edge interrupt
is never configured and the handler is not in the image. The pin stays an
input.

**It is off on the wire, not merely in the source.** The `dwt` verb reports a
word where every other field is a number, so a host tool that parses
`name value` pairs sees the field as absent rather than zero:

```
arm_n 19          lsu_tot 2077      nss_edges off
arm_cyc_tot 27245 lsu_max 142       last_armed 0
arm_cyc_max 1535  lsu_sat 0         cpu_hz 480000000
```

**The exchange rate did not move, and that is the result.** One cell,
480 MHz core, 256-byte exchange, 12.50 MHz link, five runs of thirty seconds
through `tools/linkcell.py`, which records nothing:

```
 length     MHz   armings   cyc/arm   cyc max  lsu/arm  lsu max     sat    bad/checked    bad %
    256   12.50     98866    1391.7      1559   107.84      147       0      0/98828      0.000
    256   12.50     99180    1391.8      1559   107.89      147       0      0/99142      0.000
    256   12.50     99043    1391.7      1559   107.84      147       0      0/99004      0.000
    256   12.50     98716    1391.8      1559   107.87      147       0      0/98676      0.000
    256   12.50     99060    1391.8      1559   107.85      147       0      0/99020      0.000
```

98866 armings in 30 s is **303.5 us an exchange**, against the **304.679 us**
recorded for the same cell on 2026-12-04 with the interrupt present - 0.4%
apart, and the five runs here spread 0.5% among themselves. Zero bad checks
in 494670.

**So 196500 interrupts a second were coming out of idle, not out of
throughput.** The controller owns the clock and sets the pace; the
coprocessor was keeping up with the edge load at 480 MHz and the rate was
never the thing it limited. What the removal returns is 13% to 40% of the
core at this rung, from 210880 edges a second at 300 to 900 cycles each.

**That arithmetic is also why 32 MHz is the rung this change was made for.**
The edge rate inside a transfer is set by the link clock alone:
12.5 MHz / 32 bits is 390625 words a second, one negation each, so 117M to
352M cycles a second of handler. At 32 MHz the core has 32M, and the 54%
transfer duty cycle gives it at most a 1.85x recovery factor in the gaps - a
net shortfall of 2x to 6x. **The core could not service the interrupt at the
rate the wire produced it**, whatever else is also wrong at that rung.

### The return path is unchanged, which eliminates the interrupt as its cause

`tools/linkfill.py --ladder 256,512,1024,65536 --seconds 5`, same tool and
same 240-byte fill as the armed ladder in `docs/returnpath.md`:

```
  length    fill   received      lost  breaks  reverts  bad_rx     udr
     256     240    3789526         0       0        0       0       0
     512     240    3674799     19680       1        1      82      39
    1024     240    3696159      7920       1        1      32       0
   65536     240    3005520    494799       1        1    2062     360
```

Three of three non-fallback rungs reverted during the capture, one revert
each, and 0 check errors across the four length changes. **256 is still a
clean control.** The pre-fix table reverted 5 of 5, 8 of 8 and 5 of 5 on
three runs. Nothing about the collapse moved.

### The symbol addresses moved, and the stale set would have read clean

`tools/m7peek.py` resolves counters by name out of the ELF, and the two
counters that sat above the removed one each slid down sixteen bytes:

```
                   3c99f60      c42ea87
check_errors_n    24040cf8     24040cf8
dwt_arm_n         24040d04     24040d04
eot_n             24040d14     24040d14
nss_edges_n       24040d30     (absent)
spi_udr_n         24040db4     24040da4
stall_paused_n    24040dc4     24040db4
```

**The new `stall_paused_n` is exactly where the old `spi_udr_n` was.** Reusing
the previous address set against this image would have read one counter under
the other's name, and because both are normally zero the substitution would
have reported a clean link rather than an error. The ELF is kept beside the
signing material for that reason:

```
bin/x8images/m7-480-28073af.elf     1157272 bytes
bin/x8images/m7-480-28073af.bin       48180 bytes
```

## 2026-12-06 - the word rate, measured, and a cycles-per-edge estimate retired

### The edge cost was 300 to 900 cycles by inference and 104 by measurement

**The inference was wrong and the board had already refuted it.** The figure
came from counting the group handler's thirteen blocking peripheral reads and
eight writes per edge and assuming a peripheral read is expensive. The core's
own trace unit says otherwise: `lsu/arm` is about 108 stall cycles across
roughly 58 peripheral accesses in the arming path, near two extra cycles each.

And the conclusion drawn from it - that at 32 MHz "the core could not service
the interrupt at the rate the wire produced it", a two to sixfold shortfall -
is contradicted by `sweep_log.csv`. At a 32 MHz core, on fw 0.1.8 through
0.1.10, **every one of which configured that interrupt**:

```
    256 bytes  checked   571680  bad    246
    512 bytes  checked   182010  bad    657
   1024 bytes  checked    82238  bad      0
   2048 bytes  checked    99790  bad      0
   4096 bytes  checked    50676  bad      0
   8192 bytes  checked    25543  bad      0
  16384 bytes  checked    12837  bad      0
  32768 bytes  checked     6445  bad      0
  65536 bytes  checked     3236  bad      0
```

Nine lengths carried, zero check errors from 1024 up. The handler was
affordable at 32 MHz, and the arithmetic that said it could not be was built
on an assumed cost rather than a measured one.

### The word rate is a slope, and it fits a two-term model across five rungs

Exchange time against length, so the fixed per-transfer cost differences out.
One link clock, 12.5 MHz, host-to-coprocessor:

```
 core MHz   measured us/word   model: 3.126 us + 104 cycles
      480              3.343                         3.343
      240              3.563                         3.560
      120              4.019                         3.994
       64              4.743                         4.753
       32              6.380                         6.380
```

Within 0.6% at every rung. Two numbers come out of it:

**A wire floor of 3.126 us a word**, against 2.56 us of actual data - 32 bits
at 12.5 MHz. So **0.57 us a word, 18% of the wire time, is per-burst
overhead**, and the only per-word event on the wire is the chip-select pulse
and the turnaround framing it. `kernel/spi-imx/` is the patch for that.

**And 104 core cycles charged per word.** That is the figure the 300-to-900
estimate has to live inside, and it does not fit.

### Removing the interrupt moved the slope by 3 cycles, not by 104

Same two lengths, same clock, `tools/linkcell.py`, which records nothing:

```
  with the interrupt   (sweep, fw 0.1.8, -Os)        6.380 us/word
  without it           (linkcell, fw 0.1.11, -Os)    6.282 us/word
  without it, plus the arming and library fixes      5.769 us/word
```

**The handler's share cannot be cleanly separated from that first step**: the
before figure comes from the sweep's own timer and the after figure from an
arming count over wall time, on firmware differing in more than the handler.
What is solid is the 104 total and that about 85 cycles a word survive every
fix made since - which at 32 MHz is 2.64 us of 5.769, **46% of the per-word
time**, and is now the dominant unexplained term at the slow rungs.

### What the three fixes bought, at a 32 MHz core

One access per peripheral register instead of one per bit; the engine start
that a reload had already done, removed; and `CONFIG_SPEED_OPTIMIZATIONS`, so
picolibc stops compiling its one-byte-an-iteration string routines.

```
                        before     after
  arming path         1350 cyc    695 cyc
  lsu/arm                  103        25
  build, fallback       55.6 us   32.1 us
  per-word slope        6.282 us  5.769 us
  fallback exchange    597.8 us  531.1 us
  check errors                0   0 of ~113000
```

Image 48204 to 55644 bytes, in a 1024 KB bank.

**The `memset` fix was in the wrong layer twice before it was right.** A
hand-written word-wide fill was compiled back into two `memset` calls by the
loop-distribute-patterns pass - which is the compiler saying the fix belongs
in `memset`. The cause is one Kconfig default: `-Os` defines
`__OPTIMIZE_SIZE__`, which is the macro picolibc tests. `memset` is now
sixteen bytes an iteration through paired double-word stores.

**And the per-byte build cost had been attributed to the frame check twice** -
once as bit-serial, then as the table lookup after the first was withdrawn.
Both were reached by asking what, among the code already in mind, costs four
cycles a byte. A byte loop in the C library was in mind neither time.
`docs/returnpath.md` carries the withdrawal.

### The settling window, and a fix withdrawn before it was flashed

Per applied length change, generator off, 512 bytes to the ceiling:

```
    settles            +9
    settle_forgiven    +9      -> 1.00 of the 256-exchange window per change
```

**One credit of 256, and it does not vary with length.** The window closes on
the first valid exchange, so 255 of 256 is never spent establishing anything.

A clean establish, generator off, by length:

```
  length   short exchanges per change   transmit underruns
     512                            0                    0
    1024                            0                    0
    2048                            0                    0
    4096                            0                    0
   65536                        105.5                   91
```

That table is why the obvious repair for the accounting fault below was not
made: calling `x8h7x_note_stopped` from the short-exchange path would have
retreated the ceiling on every establish, because `note_stopped` skips the
eight-run and the window is already closed when those 105 arrive.

### Short exchanges advance no recovery counter, in three agreeing counters

```
check_errors     1873     the handler, on the hardware CRCERR flag
short_exchanges  1873     the library, comparing the transfer registers
check_dropped       1     the thread's bad-check branch
```

The completion handler returns on the short path before it stores the check
result, so the slot never reaches the thread and `x8h7x_note_invalid` is
never called for it. Every check error was also short; exactly one was not,
and that one was handled correctly. Full chain in `docs/returnpath.md`.

### Return-path load at the fallback is clean, and the tail clear is not it

Thirty seconds at 256 bytes with the generator armed and no length change of
any kind: **17496 exchanges, 4195360 bytes, 0 lost, 0 short, 0 check errors,
0 underruns.** Every error counter frozen.

And at 512 bytes, varying only the tail that `build_into` clears:

```
 length  fill  region  tail   bad_rx  udr  reverts  bld us/x
    512   240     504   264       15   12        1      32.4
    512   500     504     4       15   12        1      31.8
```

A 66-fold change in the tail moved nothing.

## 2026-12-06 - the runtime core clock works, and `PLL1DIVR` is gated by `PLL1ON`

The runtime core-clock change is flashed, confirmed and working in both
directions. What it cost to get there was three attempts at one register, and
the first of them took the link down and needed the debug port.

### The three attempts, and what the register did each time

The booted divider is P=Q=R=2, which reads as `PLL1DIVR = 0x01010277` - the
field holds the divider minus one, and `DIVN1` in the low nine bits is 119 for
a multiplier of 120. Each attempt wrote `LL_RCC_PLL1_SetP`, `SetQ` and `SetR`
with 4, for 240 MHz:

| attempt | the loop while writing | `PLL1DIVR` afterwards | cost |
|---|---|---|---:|
| 1 | enabled and locked, outputs live | unchanged, `0x01010277` | **hard fault** |
| 2 | enabled, `DIVP1EN`/`DIVQ1EN`/`DIVR1EN` cleared | unchanged, `0x01010277` | 442 cycles |
| 3 | **stopped** | **accepted, `0x03030677`** | ~3800 cycles |

**The field is gated by `PLL1ON`, not by the output enables.** Gating the three
outputs off while the loop ran was worth measuring and did not work; the
register still held the booted value with `RCC_PLLCFGR` reading `0x01FF0008`
afterwards, the enables back on. The vendor header's one line beside the
setter - "this API shall be called only when PLL1 is disabled" - is correct
about this field. It had been discounted because the identical sentence sits
beside `SetM` and `SetN`, which feed the loop and plainly do require it, so it
read as one sentence copied across five setters.

**What the first attempt cost, and the rule it bought.** The sequence took the
write on trust and lowered the flash wait states for the rate it believed it
had reached. `FLASH_ACR` held one wait state against a bus still running at
240 MHz, the next instruction fetched from flash was not an instruction, and
the core ended in a hard fault - `CFSR` `IACCVIOL` and `IBUSERR`, `HFSR`
`FORCED` and `VECTTBL`, `ICSR` VECTACTIVE 3 - with the link dead. **Never
derive a clock-dependent setting from the rate that was requested; derive it
from the divider read back.** The sequence now reads `PLL1DIVR` after writing
it and refuses, reporting `divp_refused`, if it did not take.

### Two defects in the diagnostics, found because the first fault was unreadable

- **The counters were in `.bss`, so they were erased by the event they
  diagnosed.** After the restart they read exactly as before the first
  attempt, and three different accounts fit the readings. The counters and a
  step breadcrumb now live in a section the startup code does not clear,
  behind a magic word that **moves whenever the step numbers do** - otherwise a
  stale trace is read against a new table. Placement was verified by section
  address, not by `nm`, which marks both `b`.
- **The fault left the `RCC` hardware semaphore taken.** `HSEM_R3` read
  `0x80000300` - locked, owner field 3, which is this core - and that domain is
  not reset by a processor reset, so every later boot inherited it.
  `x8h7_coreclock_init` now releases it unconditionally; the hardware ignores
  a release from a core that does not hold it.

### Three registers captured from inside the masked window

The second attempt's conclusion was sound and its proof was an inference: the
registers read afterwards showed the output enables back on, which proves the
re-enable took effect and says nothing about whether the disable ever did. The
sequence masks interrupts and holds the only vantage point there is, so it now
takes the readings itself. For 480 to 240:

```
clk_cr_off       0x0000c025    PLL1ON and PLL1RDY both clear - the loop stopped
clk_divr_written 0x03030677    the divider accepted while it was stopped
clk_cr_on        0x0300c025    the lock returned
```

Those were predicted before the run and matched exactly, which is what makes
the mechanism measured rather than inferred.

### Both directions, four changes, no faults

| from | to | status | cycles |
|---:|---:|---|---:|
| 480 | 240 | ok | 3798 |
| 240 | 480 | ok | 3926 |
| 480 | 120 | ok | 3664 |
| 120 | 480 | ok | ~3700 |

`clk_step 18` (done) and `clk_faults 0` on every one, with the link reporting
0 short exchanges, 0 arm failures, 0 dropped and 0 check errors at each rung.
The re-lock is nearly the whole cost - the refused attempt that stopped no
loop spent 442 cycles - and it is spent with interrupts masked, about 15
microseconds at 240 MHz, which is under one exchange at the fallback length.

**Stopping the loop opens a door instead of closing one.** Every rung this
image reaches shares one operating point, so only the output divider differs
between them and the re-lock buys those rungs nothing in itself. The two rungs
that need a multiplier of 32 - 64 MHz and 4 MHz - need the multiplier written,
which needs precisely this stop-write-restart. Adding them is a change to
`x8h7_clk_plan` and the write, not to the shape of the sequence.

### 32 MHz reached at runtime, which is not the same operating point as the rung

**A correction first, because this entry was nearly written against a stale
claim.** The session's working notes still described 32 MHz as the second kind
of failure - a healthy wire declaring nothing, unswept and open. That text was
superseded on 2026-12-04 and `docs/PLAN.md` has said so since: 32 MHz carries
the whole ladder, 54 of 54 points, 9 of 32281 checks bad, and is the slowest
core clock that carries every length at every bus clock. **The build-time rung
was already sorted; nothing below contradicts it.**

What is new is that the rung is now reachable without reflashing, and that it
arrives clean:

```
clk_hz 32000000      clk_hclk_hz 16000000      clk_divp 30
exchanges 70         short_exchanges 0         arm_failures 0
rx_dropped 0         stalls 0                  check_errors 0
spi_ovr 0            spi_udr 0                 cpu_hz 32000000
```

**A runtime rung and a build-time rung of the same name are different
operating points, and that is the thing to carry forward.** They differ in
more than the rate:

- **The voltage scale.** A runtime descent keeps the scale the image booted
  into for 480 MHz, so the part is over-volted for 32 MHz. A build-time
  32 MHz image has the clock driver select a lower scale.
- **The flash wait states**, for the same reason: the runtime path lowers them
  from the peak it passed through, a cold start sets them from the target.
- **The bus prescalers**, which stay at the `/2` the 480 MHz tree uses, so
  `HCLK` is 16 MHz here. A 32 MHz overlay is free to choose otherwise.

So a figure taken at a runtime rung and a figure taken at the build-time rung
of the same name are not interchangeable, and a sweep that mixes them is
sweeping voltage scale and prescalers as well without recording either. The
useful consequence runs the other way: **the runtime path holds those three
constant across every rung**, which makes it the better instrument for the
envelope rather than merely a convenience, and it is the reason one image
serving every rung was worth building.

Not entered in `sweep_log.csv` or any `measured_<N>MHz.md`. These are
diagnostic runs at a new operating point, and the envelope tables describe the
build-time rungs.

### The announcement was reporting a frozen clock

`shared/whoami_app.c` formatted the core clock once at initialization, behind
a comment in `whoami_app.h` asserting the rate was fixed when the image was
built. So the part served a change to 240 MHz and went on announcing 480.
**The announcement is what labels a capture**, so every row taken from it would
have carried the wrong clock - every microsecond in that report was converted
at 240 and a reader would have divided by 480. It now carries both, because
neither derives from the other:

```
core clock 32 MHz       live, from sys_clock_hw_cycles_per_sec()
boot clock 480 MHz      what it booted at, and the ceiling
```

Done with an optional hook, so a target that cannot re-clock itself leaves it
unset and emits exactly the one line it always did. Both labels are ten
characters, which is the limit; the grammar is fixed columns rather than
whitespace, which is what permits a label containing a space and keeps
`core clock` from colliding with the identity specification's own `core`.

### A rung that kills the link can now be left

The command that would bring the part back is carried by the link the change
might kill, so a rung that stops answering could not be left without a
debug-port reset. `clk <mhz> --hold <seconds>` applies the rung with a
deadline and the part returns to the booted rate by itself unless
`clk --keep` arrives - the same shape as the firmware update path's stage,
try and confirm, with the untouched state as the automatic outcome.

Measured: a 240 MHz trial with a 20-second deadline expired and returned on
its own, `clk_auto_reverts 1` and `clk_trial_armed 0`, back at 480 with
`clk_faults 0`. Renewing is free - asking for the rate already in force takes
the early return and only re-arms the deadline, confirmed by `clk_changes`
staying at 3 across a renew.

### The silicon revision, read over the debug port rather than guessed

`stm32h7xx_ll_utils.c` defines the loop's output ceiling as 836 MHz for a part
with three power domains, which this one has, and this board runs the loop at
960 MHz. Read without resetting the part:

```
0x5c001000   0x20036450    DEV_ID 0x450, REV_ID 0x2003
0x1ff1e880   0x00000800    2048 KiB of flash
```

`REV_ID 0x2003` is revision V, which is the revision rated for a 480 MHz core
and a 960 MHz loop - so the 836 MHz constant is the figure for the revisions
before it and this operating point is in specification. `DEV_ID 0x450` also
confirms that the wait-state bands used by `LL_SetFlashLatency` on this part
are the 70, 140 and 240 MHz set for voltage scale 1, whose top entry is
exactly the `HCLK` this board runs at 480 MHz.

There is no low-layer accessor for either field - the low-layer header carries
only trace and freeze helpers - and no precedent in the tree for the core
reading that address, which is why the debug port took the reading instead of
new firmware. The part also carries a 96-bit unique identifier; it is a
per-die serial number and is deliberately not recorded here.

### Two measurements taken while the instrumentation was being added

**The `wire` reply is 39 bytes from its limit: 977 bytes against a 1016-byte
buffer.** It returns `LINKV_S_TOO_BIG` rather than truncating, so one more
counter does not corrupt the reply, it removes it, and the primary instrument
for every link measurement stops answering. Six fields added for the recovery
investigation were written there first and moved to `stats`, which has most of
a kilobyte free.

**The controller clocks an all-zero header when it has nothing to send, and
every one of them feeds the revert detector.** First reading of the
failing-header capture, on an otherwise idle link at the fallback:

```
bad_hdr 37 -> 44 -> 47        climbing, about three per verb round trip
bad_hdr_first 0x00000000      all zeros
bad_hdr_last  0x00000000      all zeros
bad_hdr_first_words 63        the fallback, so this is the length in force
idle_run_max 5                against X8H7X_IDLE_LIMIT of 8
```

The header is `size` followed by `size` exclusive-ored with `0x5555`, so an
all-zero header fails its own check by construction: a size of zero needs a
check of `0x5555`. Each one lands in the header-parse failure branch and
advances `x8h7x_note_invalid`. The run stops at 5 only because verb traffic
calls `x8h7x_note_valid` and resets it.

**This is a candidate mechanism for the unexplained reverts and it is not
confirmed.** `docs/returnpath.md` records 512 through 4096 establishing with
zero short exchanges and zero underruns and then reverting under generator
load, with no mechanism found. The generator drives coprocessor-to-host, so
the controller has nothing to send, so it clocks zeros continuously, so eight
consecutive invalid exchanges arrive with nothing to reset the run - and a
working length is abandoned. That would also explain why the fault is specific
to the return path.

Its falsifier, to run before believing it: at 1024 with the generator on and
the controller quiet, `bad_hdr` should climb at the exchange rate and
`idle_run_max` should reach 8 immediately before each revert, one revert per
eight idle exchanges. If reverts track something else, this is not it. At the
fallback a revert is a no-op - the library returns early when already there -
which is why this has been invisible.

The decision it raises is open: either the driver writes `0x5555` as the check
for a zero size, or this end reads an all-zero header as nothing to say rather
than as invalid. The first is a patch in `kernel/x8h7/`, the second is
firmware.

## 2026-12-06 - 32 MHz re-swept on 0.1.11, and the voltage scale read

`measured_32MHz.md` is rewritten from this run. Commanded to the rung over the
link rather than built for it, which is the first rung table taken that way.

    python tools/linklen.py --host <board>
    python tools/x8link.py clk 32 --host <board>
    python tools/linktable.py --host <board> --sizes fine --safe-hz 6300000 \
        --force-results --raw <scratch>/raw32.txt

Gates first, all on the image that took the sweep: `linkcheck` 87 checks,
`linkpair` both ends agreed, and `linklen` 9 of 9 lengths established and
carried clean traffic. The last one mattered: `length_gate.csv` already held a
pass for fw 0.1.11, but for image `c5ba84b2...`, and the running image is
`6a42b41c...`. The sweep would have accepted that with a warning - the gate
reports a pass on another build of the same version as its own answer - and a
0.1.11 from 2026-12-05 differs from this one by the whole runtime-clock path,
not by a clock divider. Re-run, so the attestation names the image.

### 0.1.10 built for the rung against 0.1.11 commanded to it

| | 0.1.10, built | 0.1.11, commanded |
|---|---:|---:|
| points of 54 | 45 | **48** |
| lengths carried | 256, 1024-65536 | **256-32768** |
| checks | 415961 | **1224530** |
| bad checks | 157 | **0** |
| dropped, reverts, control errors | 0 | 0 |
| wire MB/s, 32768 B at 25 MHz | 0.733 | **1.374** |
| us an exchange, 32768 B at 25 MHz | 44691 | **23843** |
| coprocessor die, C | 40.0 to 41.9 | 39.96 to 42.53 |

**Not one bad check in 1.22 million, against 157 in 416 thousand**, and the
wire rate roughly doubled at every length. Both halves are the firmware
between the two versions; the rung, the bus prescaler, the burst, the check
policy and the window are the same, and the voltage scale is now known to be
the same as well.

**Two things it closes.** 512 bytes ran at all six clocks, which the
nineteenth pass recorded as owed - on 0.1.10 its first point aborted
`EMSGSIZE` and the length was abandoned, and the 0.1.9 regression had been
worst exactly there. And the 256-byte peak at 12.5 MHz is gone: 0 of 99220
where 0.1.10 read 115 of 46174, 0.249%, ten to twenty times its neighbors on
two consecutive versions. 256 is clean at every clock now.

### What it costs: the top of the ladder

65536 was SKIPPED - "the coprocessor stopped answering at 65536: no reply to
verb 0x12 within 2.0s". 0.1.10 carried it at all six clocks, so this is a
loss, not a limit newly discovered.

The part said why, which is the part worth keeping. Its restart reason read
`could not announce a waiting reply` - `BOOTEPOCH_REASON_MUTE`, set by
`mute_restart` in `x8h7_slave.c:2722` after `X8H7_MUTE_LIMIT` 200 passes
holding a reply it cannot signal. So the coprocessor diagnosed itself, left
the reason in a register the reset does not clear, and restarted; the sweep
read the silence, recorded SKIPPED and went on. That is the designed path
working, and it is also the only reason the cause is known at all.

**It did not contaminate the table.** All 48 recorded rows carry
`co_cpu_hz=32000000`, and the reset - which returns the part to its booted 480
MHz - happened at the last length, after every recorded point. The conditions
block reports one core clock because the set of values seen has one member.

### The voltage scale, measured, because source cannot answer it

Asked on the bench: why run the higher scale at the lower clock when it is
uncalled for. Read off the running part with `tools/m7peek.py`, which does not
halt it, at the boot rate and again at the commanded rung:

| | `PWR_D3CR` | `SYSCFG_PWRCR` |
|---|---|---|
| 480 MHz, booted | `0x0000E000` | `0x00000081` |
| 32 MHz, commanded | `0x0000E000` | `0x00000081` |

`VOS` `0b11` with `VOSRDY` set, `ODEN` 1. **Scale 0, overdrive, at both
rates, byte-identical.** The firmware contains no regulator write - the only
`LL_PWR_*` calls in `m7/src` are backup-domain access in `bootepoch.c` - so
there is nothing that could have moved it.

**And a natively built rung sits in the same place**, which is why the table
above compares die temperatures at all. Zephyr v4.5.0's
`optimize_regulator_voltage_scale(uint32_t sysclk_freq)` takes the frequency
and never reads it; its body sets the top scale unconditionally, and its own
comments say "Needs some smart work to configure properly" and "Must be done
in accordance to the Maximum allowed frequency vs `VOS`". On this line it
cannot
even do that much: `stm32h7xx_ll_pwr.h:196` has

```c
#if defined (SYSCFG_PWRCR_ODEN) /* STM32H74xxx and STM32H75xxx lines */
#define LL_PWR_REGU_VOLTAGE_SCALE0      (PWR_D3CR_VOS_0 | PWR_D3CR_VOS_1)
```

so SCALE0 and SCALE1 are the same `D3CR` encoding and the overdrive
difference lives in `SYSCFG_PWRCR.ODEN`, which that call does not touch. It
rewrites what `prepare_regulator_voltage_scale` already set. The scale this
board runs is whichever `prepare_` chose, and with `power-supply = "ldo"` at
`arduino_portenta_x8-common.dtsi:81` that is the `ODEN` branch: overdrive.

**So of the three quantities a frequency change owns, two scale and one does
not.** The clock moves, the wait states move - `clk_waitstates` reads 0 at
this rung, correct for a 16 MHz bus - and the voltage does not move at any
rate, in any image, built or commanded.

`docs/coreclock-runtime.md:200` justified leaving it by saying Zephyr "calls
`optimize_regulator_voltage_scale()` for the rate the image was built at, so
the boot voltage scale already covers the image's maximum frequency." The
conclusion holds and the premise does not: the rate is passed and discarded.
The same section's claim that lowering the scale is "an optimization, not a
capability, and nothing here depends on it" is the one to retire - the rung
ladder exists to find how little core this link needs, and every power figure
behind "32 MHz is enough" is currently taken at the 480 MHz operating point.

### Corrections this run forced

- **Two predictions registered before the sweep were falsified.** The
  coprocessor die was predicted to read higher than the built rung's because
  of the voltage scale; it reads 39.96 to 42.53 against 40.0 to 41.9, the same
  within a sweep's spread, because there is no scale difference to cause one.
  And the 12.5 MHz check-error peak was predicted to reappear; it is gone.
- **`co_overruns` in the raw capture is not an overrun.** It maps to the
  firmware's `tx_empty` - an exchange armed with nothing built, so it carried
  an empty superframe - and the column in `sweep_log.csv` is `co_empty`. It
  tracks the
  exchange count at every length because the sweep drives one direction and
  the coprocessor has nothing to send back, which is correct and is what an
  empty frame is for. The raw key keeps a name the firmware stopped using, and
  reading that file without the mapping in `linktable.py:1885` invites exactly
  the misreading it caused here.
- **`measured_<N>MHz.md` now records how the rung was reached**, and the
  voltage scale with the registers behind it, because a commanded rung and a
  built one were previously indistinguishable in the file.

### Unexplained, and unexplainable: the application processor rebooted

The first `linklen` run died with its secure shell session reset. `who -b`
put the boot three minutes earlier, so the host had restarted, which also
reset the coprocessor through `x8h7-resync` at boot and returned its clock to
480 MHz.

No record survives. `/sys/fs/pstore/` does not exist, `journalctl
--list-boots` is empty so the journal is volatile, and `/proc/sys/kernel/panic`
is 5 - a panic reboots in five seconds and leaves precisely this. `dmesg`
shows no oops this boot. `tools/x8pstore.py` exists for this case and its
backend is not enabled in the running image, so the next one will be as
unreadable as this one.

---

## 2026-12-07 - the new image in p3, driver 0023, a data partition, and a persistent store that survives a reboot

### The image came out as ostree, and why

The first build of the day produced an ostree sysroot: `boot` and `ostree` at
the top level of the root filesystem and no `/boot/Image`. The two-bank chain
boots a plain root, so that image was not written. The cause was the build
directory's `conf/auto.conf`, which carries `DISTRO ?= "lmp"` and had been
rewritten on 2026-12-02 by an environment setup that named no distribution.
Every image up to 2026-11-29 had been `lmp-base`. The build host's
`local.conf` now assigns `DISTRO = "lmp-base"` outright, which outranks that
weak default; this is on the build host only, not in this repository.

The rebuild was checked from inside before writing: a plain root with its own
`/boot/Image-6.1.24-lmp-xeno4`, the chip-select hold patch present in that
kernel, the persistent store (pstore) modules, the 0022 driver and the
coprocessor reflash hold.

**A first check of the kernel reported the hold patch absent, wrongly.** It
dumped `/boot/Image`, which is a symbolic link, so it searched the link and
not the kernel. The real file carries `fsl,spi-ss-hold`.

### Written into p3 and confirmed

`x8bank.py write` could not stage its file: `/home/fio` is owned by root in
images built from this tree. A staging file created beforehand and owned by
the login user got past it; the tool or the image needs fixing so that is not
needed. `e2fsck` clean, grown to 3.9 GB, activated, booted on trial.

The first boot from p3 left the coprocessor silent - every version read timed
out - because the driver's load arguments come from the configuration bundle,
not from the image. After the bundle was restored and the board rebooted it
answered `portenta-x8-m7 0.1.11`, unreprogrammed, and `linklen` passed all
nine lengths from 256 to 65536 with no bad checks. p3 confirmed.

### Driver 0023, and a reset in the middle of installing it

The interrupt-driven flow wait was rebuilt against the running kernel and
installed with `kernel/deploy_x8h7_modules.py`. **The board reset partway
through the module swap.** The deploy tool never reboots, so the reset was
not asked for; the files were already in place, so the board came up on the
new driver. No record of the lead-up survives - which is what the persistent
store below now changes.

Afterwards all nine installed modules matched the build by hash, and after a
`linklen` pass:

```
flow_irq      52
flow_pause    30
flow_wakes    340      /proc/interrupts: 340 edges on x8h7-flow
flow_recheck  0
crc_checked   3573
crc_errors    1
```

Every wake came from an edge and the 100 ms recheck never fired. The single
check error happened outside the gate's own traffic and is not explained.

**Open, and not a link fault:** at the 256-byte fallback with the check field
on, the controller's statistics read 256 bytes a transfer, where the deploy
tool's description expects 258. The check field is demonstrably active, so
either those statistics exclude the two check bytes or the description is
wrong.

### The chip-select hold, tried and reverted

See `kernel/spi-imx/README.md`. Baseline with the hold off: **3.098 us a
word** at a 480 MHz core and a 12.5 MHz link. With `fsl,spi-ss-hold` set in
p3's own device tree, every transfer failed with `I/O Error in DMA TX` and the
coprocessor went silent. The original blob is back and the link answers. The
prediction was not tested; the patch as written does not run.

### The data partition, and /data in both banks

Partition 4 had no filesystem signature; a few kilobytes of leftovers sat in
it from before the repartition. The board has no `mkfs`, so a 256 MiB ext4
image labeled `data`, with a 64 MiB journal, was made off the board, written
to the start of the partition, verified by hash and grown with `resize2fs` to
6.1 GB. The journal is sized at creation because the board has no `tune2fs`
to add one afterwards.

Both banks mount it at `/data` by label with `nofail`, from `tools/fstab`, so
a missing partition cannot stop a boot. Proved on p3 by a reboot; p2 has the
same file and has not booted with it.

### A persistent store that survives a reboot

`pstore_blk` owns whatever block device it is given, and partition 4 now
carries a shared filesystem, so the store is a 2 MB file, `/data/pstore.img`,
attached as a loop device by `tools/x8-pstore` from `x8-pstore.service`.
`best_effort=y` is required, since no flash driver here can write at panic
time; the kernel says so on attach:

```
pstore_blk: attached /dev/loop0 (2097152) (no dedicated panic_write!)
```

Proved with a marker in each of the two record types, a reboot, and a look:

```
x8-pstore: archived 2 record(s) to /data/pstore/20261207T020941Z
console-pstore_blk-0   37551 bytes   ends at  [ 531.812471] x8-pstore-probe kmsg ...
pmsg-pstore_blk-0         36 bytes   x8-pstore-probe pmsg ...
```

The script archives records itself because `systemd-pstore.service` runs
before `/data` is mounted and before this backend registers, so it always
finds the store empty.

**What this cannot record is a panic.** `tools/x8pstore.py` takes the other
route - a memory-backed store placed by a device tree overlay - which does
survive a panic's warm reset, and is written but not installed. **Only one
backend registers at a time**, so installing that overlay would make
`pstore_blk` fail to load and `x8-pstore.service` report failed. The two need
a decision between them, not both.

All three - the table, the script and its unit - are now items in
`tools/x8state.py`, so a bank written from a fresh image gets them back with
the rest of the bundle.

---

## 2026-12-07 - one DMA burst per transmit refill: 11.6% more throughput, short of the prediction

`kernel/spi-imx/0002-burst-one-dma-refill-at-a-time-when-asked.patch`,
replacing the chip-select hold of `0001`, which `install_kernel_extras.py`
now takes out of the kernel build. The kernel was rebuilt with `0002`, and
the compiled image carries the property string `fsl,spi-dma-long-burst` and
not `fsl,spi-ss-hold`.

**Deployed through the spare bank.** p3 was cloned onto p2 with
`x8bank.py clone-bank`. Only p2's kernel was replaced, with its previous
kernel kept beside it as `.pre-0002-20261207`, and p2 was activated on
trial. It booted the new kernel, hash `ba51eafa...`, with the link
answering. The property was then added to p2's own device tree with
`fdtput`; the original stays beside it as `.pre-longburst-20261207`, and
`dtc` showed one added line. After a second boot p2 was confirmed. p3 still
holds the previous kernel and device tree.

**A gate failure first, with the property absent.** The first
`tools/linklen.py` on the new kernel failed at 65536: the coprocessor
stopped answering, with no bad check and no resync. That coprocessor had
been up for hours. Reset over the debug port (`openocd ... -c "reset run"`,
flash untouched), the same gate passed all nine lengths. Both rows are in
`length_gate.csv`. This is the intermittent 65536 loss already open, not
the kernel: with the property absent, `0002`'s code does not run.

**The burst field, read from the controller while the link ran**
(`ECSPIx_CONREG` at `0x30840008`, mapped through `/dev/mem`, about 2.5
million reads over 30 s during a 16384-byte run):

```
property absent   BURST_LENGTH   31  (   32 bits)  2558566 reads   99.9%
                  BURST_LENGTH    0  (    1 bits)     1885 reads    0.1%
property set      BURST_LENGTH 1023  ( 1024 bits)  2519075 reads   99.9%
                  BURST_LENGTH    0  (    1 bits)     2022 reads    0.1%
                  BURST_LENGTH   31  (   32 bits)      204 reads    0.0%
```

**Timing**, `tools/linkcell.py`, 480 MHz core, 12.5 MHz link, five runs of
30 s per length, the coprocessor reset before each length. Exchanges per
run:

```
property absent   4096:  8974 8973 8973 8974 8973    16384: 2318 2318 2317 2317 2317
property set      4096: 10008 10002 10006 10004 10009 16384: 2588 2588 2588 2588 2587
```

That is 3.343 against 2.998 ms at 4096 bytes and 12.946 against 11.593 ms
at 16384, so **3.126 against 2.798 us a word** from the slope. No bad check
in 56,134 with the property absent or in 62,648 with it set. `linklen`
passed all nine lengths with the property set.

**The prediction was about 2.58 us a word and the result is 2.798.** The
reading, its falsifiers and why it is untested are in
`kernel/spi-imx/README.md` under "The test for 0002, and its falsifier".
In short: about 7.6 us of idle remains per 32-word burst, plausibly the
SDMA script's refill under the ERR009165 workaround, which a longer burst
does not shorten.

Kept out of `sweep_log.csv` and the `measured_<N>MHz.md` files, which are
the envelope's record. This compares one cell two ways, and the envelope
needs re-sweeping on this kernel with the property set.

### The coprocessor loader's record was lost, and rebuilt from a read-back

The last five rows of `length_gate.csv` have no image digest, starting at
17:07 Pacific on 2026-12-06. The sweep tools read the digest from
`tools/m7load.py`'s state in `/var/lib/x8m7`: `current.json`, the
confirmed image's record; `previous.bin`, a copy of that image, which a
later flash reverts to; and `journal`, the append-only history of every
flash. That directory lives in the root filesystem, so it belongs to one
bank.

**The new image in p3 never had it.** The bundle restored the revert
script and its unit, which created the directory empty at 01:06 UTC, but
the bundle carries no state. The only copy was in the previous system's
root filesystem in p2, and **`x8bank.py clone-bank` overwrote p2 the same
morning** without anyone checking it for state the new image lacked. The
journal's history before 2026-12-07 is gone.

What was rebuilt, from evidence:

```
openocd ... -c "dump_image /tmp/x8m7-readback.bin 0x08000000 62524"
f2651ee84a69bd0345dc9cc549307d88f81cf61dff115b330186450573e87fb2
```

That is the digest of the last recorded gate pass (2026-12-06 16:09) and
of `build/vos-scale.bin`, 62,524 bytes. That file is now `previous.bin`,
and `current.json` records it, with a `gate` field saying it was
reconstructed from a read-back rather than confirmed by the gate. The
journal begins with a line saying its earlier history was lost and where.
This was done in p2, the running bank; p3's copy is still empty.

The five empty rows are left empty. The same image very likely took them,
since nothing records a flash after 16:09, but the record that would say so
is the one that was lost.

**Moved to `/data/x8m7` the same day**, where both banks read one record:
a bank switch, a fresh image or a clone each lost it or rolled it back,
and the coprocessor's flash does not change when the i.MX changes banks.
`tools/m7load.py` names the directory once and generates the revert script
and unit from it. The unit now has `RequiresMountsFor=/data`, and the
selftest checks the paths against that one setting; three planted faults
were each refused. p2's files were copied across, compared by hash, and
the old directory removed. p3 got the same script and unit, by hash, and
its empty directory was removed.

**And the unit had never been enabled on the new image.** The bundle
copied it without an enable step, so a failed flash on that image would not
have been reverted. Installing it created the enable link in p2, and p3 had
none either. The bundle item now runs `daemon-reload` and `enable` after
restoring the file. Afterwards a gate run read the digest from the new
location and passed all nine lengths, and a new bundle,
`20261207-m7state-on-data`, verified clean.

### The gate's digest column is a sixteen-hex tail now

`length_gate.csv` had kept the full sixty-four-character digest under
`image_sha256` after `sweep_log.csv` moved to a sixteen-hex
`image_sha_tail` on 2026-12-06; that change was made in
`tools/linktable.py` alone. `tools/linklen.py` now writes the tail under
the same name, from the same `linktable.SHA_TAIL`, and compares tails when
it looks an image up. The 27 recorded digests were cut to their tails in
place, so the running image still finds its 2026-12-06 pass. A gate run
afterwards recorded `0186450573e87fb2` for the image above.

## 2026-12-07 - the chip-select level has been read inverted since the ninth pass

### The failure

The recorded 64 MHz sweep on 0.1.12 (`8b2ccafc`) finished all 54 points
clean, then reported the return from 65536 bytes to the fallback as a dead
link: "no reply to verb 0x12 within 2.0s". It was not dead. The controller's
log shows every exchange from 33805 s to 33819 s failing its check - six
consecutive counts, one per verb retry about three seconds apart - and none
failing afterward. A verb sent several minutes later answered first time.
`stalls_n`, `stall_frozen_n` and `stall_stranded_n` all read 1: one stop
declared in the whole boot, and declared through the 200-poll bound, which
is the one `stall_reason` applies while chip select reads asserted.

### Reproduced, and read while stuck

A scratch script established 65536 bytes, drove three seconds of traffic,
returned to 256 the way the sweep does, and on failure sent nothing further
and read the coprocessor over the debug port instead. Same image, 64 MHz
core, 6.3 MHz link. The second return failed:

| read while stuck | value |
|---|---|
| `SPI3_CR2.TSIZE` | 63 - armed at the NEW length |
| `SPI3_SR.CTSIZE` | 50 - thirteen words in, then frozen |
| `GPIOA_IDR` bit 15 (PA15, chip select) | **1: high, released** |
| `stall_frozen_passes` | 94, 133, 171 two seconds apart, then the stop |
| `stall_paused_n` | rising one for one with the frozen passes |

The prediction written before the run said the arming would read 16383 and
PA15 low. Both were wrong. The line was released, and every frozen poll
counted it as asserted.

### Why

`stall_reason` read `gpio_pin_get_dt(&nss) == 1` as asserted, relying on the
device tree's `GPIO_ACTIVE_LOW` to invert the level. Zephyr applies that
flag only to a pin that has been through `gpio_pin_configure`, which is what
sets the pin's bit in the port's `invert` mask (`include/zephyr/drivers/gpio.h`,
`z_impl_gpio_pin_configure` and `z_impl_gpio_port_get`). This pin is never
configured, deliberately - the call would re-mux it away from the
peripheral - so the read returned the physical level, and released read as
asserted.

**Every decision taken on this level since the ninth pass was taken on its
inverse.** That pass's "asserted, the stall is left alone" in fact left alone
released lines, which would also have suppressed the idle-link false stops of
that time; that is consistent with what it was credited with, and was not
measured as such. The sixteenth pass's wedge is consistent with a strand on a
released line read as a pause, which then had no bound; the level was not
read during it. The present two-bound
design has applied ten seconds to released lines and four hundred
milliseconds to asserted ones. Those results stand as measurements; their
explanations in terms of the level do not.

### The fix, and what it measured

`paused = (gpio_pin_get_raw(nss.port, nss.pin) == 0)` - read raw, low is
asserted. Image `4d14022e`, still 0.1.12, flashed through the loader and
confirmed.

| test | result |
|---|---|
| `tools/linklen.py`, 480 MHz, 12.5 MHz link | **9 of 9** lengths, 0 bad checks, the return to 256 included; recorded in `length_gate.csv` |
| the reproduction above, ten returns from 65536 to 256, 64 MHz | **10 of 10** returned; `stall_frozen` +1 per return, `stall_stranded` 0, `stall_paused` 0, `reverts` 0 |
| 512 bytes, 32 MHz core, 30 s each at 12.5 and 25 MHz | **0 of 65053** and **0 of 66227** checks bad, no stall, no underrun counted during traffic |

The previous image failed the same return once in two attempts. The
32 MHz cell is the one the bounds' history said was sensitive to them; it
matches 0.1.11's zero at every link clock from the 2026-12-06 sweep.

### What is still open

**Every return still strands once.** Ten returns, ten frozen stretches, each
with the peripheral part way into a 63-word arming after the controller's
last 65536-byte exchange. The repair now lands inside the four-hundred
millisecond bound, before the two-second verb timeout, so the return works -
but why the arming is thirteen words in rather than at zero is not
explained, and the repair is covering for it rather than it being gone.

**`spi_udr` and `check_errors` each rose by about 240 per return cycle on
both images**, so this fix neither caused nor cured them. They accumulate
during the 65536-byte traffic and the switches, not at 512 bytes, where
neither moved.

## 2026-12-07 - why every return strands once: a request raised mid-exchange

Both open items of the entry above have one cause, and it is not in the
length switch. Image `4d14022e`, 0.1.12, measured with scratch scripts that
record nothing in the sweep log or the gate file.

### The return costs it, the rise does not

Coprocessor counters read over the debug port and the controller's
`t_trx_n`, `crc_checked` and `crc_errors` read between every step, three
cycles at a 64 MHz core and a 6.3 MHz link:

| step | controller transfers | coprocessor completions | coprocessor check errors, underruns |
|---|---:|---:|---:|
| rise, 256 to 65536 | +27 | +27 | 0, 0 |
| 3 s of traffic at 65536 | +60 | +60 | 0, 0 |
| **return, 65536 to 256** | **+35** | **+275** | **+241, +241** |

Identical across all three cycles. 240 completions the controller never
clocked as exchanges are one 65536-byte exchange arriving at a coprocessor
already armed for 64 words: it completes, re-arms, completes again, about
240 times inside one controller transfer, each failing its check, and the
remainder is the partial arming the stall path then has to recover. This
also corrects the entry above: the 240 errors and underruns per cycle come
from the return alone, not from the traffic.

### The extra exchange, timestamped on the board

The board-side half of the switch, repeated with a timestamp, the
controller's transfer count and the request line's interrupt count at every
step:

```
    0.211 ms trx=6943547 req=5743 before write
   85.752 ms trx=6943548 req=5744 command written
  257.225 ms trx=6943550 req=5746 chunk 1, 58 bytes
  508.777 ms trx=6943551 req=5746 quiet for 0.25 s
  514.158 ms trx=6943551 req=5746 param written 256
```

The command goes out in one 65536-byte exchange (83 ms at 6.3 MHz), the
already-armed empty exchange and the reply follow, and then **one more
transfer runs inside the quarter second the board script waits for the pipe
to go quiet**, before it writes the controller's new length. Its request
edge was counted before the reply reached the reader, so it was raised while
the exchange carrying the reply was still on the wire.

### What raises it

The slave thread waits for a completion for at most `X8H7_STALL_MS`, 50 ms.
When the wait times out with the stall classifier reporting nothing wrong,
it asserts the request line if `tx_waiting()` - the guard against this side
going mute with a reply queued and the line down. `tx_waiting()` counts a
slot as waiting until the exchange carrying it COMPLETES, so a reply already
armed into the exchange being clocked still counts. A 65536-byte exchange at
6.3 MHz lasts 83 ms; the wait times out inside it; the line gets a fresh
edge for a payload that is already going out; and the controller, whose
interrupt is edge triggered, clocks once more as soon as the current
exchange ends.

### The prediction, and the test that separates it from the core clock

If that is the cause, the extra exchange depends on how long one exchange
lasts and on nothing else. A plain `wire` verb, no length change:

| exchange | link | duration | transfers after the reply |
|---:|---:|---:|---:|
| 65536 | 6.3 MHz | 83 ms | **1** |
| 32768 | 6.3 MHz | 42 ms | 0 |
| 65536 | 25 MHz | 21 ms | 0 |
| 256 | 6.3 and 25 MHz | under 1 ms | 0 |

And the return itself, at a 480 MHz core this time:

| link | returns | frozen stretches | coprocessor check errors |
|---:|---:|---:|---:|
| 25 MHz | 3 | **0** | **0** |
| 6.3 MHz | 3 | **3** | about 255 each |

So it follows the link clock and not the core clock. It is also not specific
to a length change: at any length where one exchange outlasts 50 ms, every
reply drags one unneeded exchange behind it - 83 ms of wire at 65536 bytes
and 6.3 MHz. A switch only makes it visible, because that one exchange then
runs at the old length.

### The fix this points to, not yet made

In the timeout branch, assert the request line only when no exchange is in
progress - outstanding count not strictly between one and the armed count.
The branch exists for a link with no exchange running and the line down; a
payload armed into an exchange the controller is already clocking goes out
without a new edge.

### The board restarted during this work, cause not recorded

Raising the length from 32768 straight to 65536 at 6.3 MHz, the application
processor restarted, taking the coprocessor with it (it came back at its boot
clock, 480 MHz, with its counters at zero). The archived console of the
previous boot ends at `x8h7: exchange_bytes now 65536` with nothing after
it, and the store cannot record a panic - see the entry that installed it.
`hung_task_timeout_secs` is 120 with `hung_task_panic` 1, longer than the
window the restart fell in; the runtime watchdog is off. The same rise from
256 had worked about fifteen times earlier in the session. Not reproduced,
not explained, recorded so a second occurrence has a first to be read
against.

## 2026-12-07 - no request edge while an exchange is being clocked

The fix the entry above proposed, made. In the slave thread's timeout
branch, `exchange_in_progress()` - the outstanding count strictly between
its floor of one and the armed count, the same test `stall_reason` applies -
now skips the request edge and leaves the mute count where it is. A reply
armed into the running exchange goes out in it; one queued behind it is
announced at the bottom of the pass that exchange's completion starts.

Image `26c743e0`, still 0.1.12, flashed through the loader, `linkcheck` 87
checks passed, gated and confirmed.

### The prediction, and what it measured

Written before the run: if the edge is the cause, a return from 65536 bytes
at a 6.3 MHz link takes about as many coprocessor completions as controller
transfers, with no frozen stretch and no check errors; the old image gave
about 275 completions and 241 errors per return. Five cycles of rise from
256, three seconds of traffic at 65536, and return, 480 MHz core, scratch
script, nothing recorded in the sweep log:

| step, each of 5 cycles | coprocessor completions | check errors | underruns | frozen stretches |
|---|---:|---:|---:|---:|
| rise, 256 to 65536 | +26 to +31 | 0 | 0 | 0 |
| 3 s of traffic at 65536 | +67 to +69 | 0 | 0 | 0 |
| **return, 65536 to 256** | **+33 to +34** | **0** | **0** | **0** |

The return now matches the +35 controller transfers the entry above counted
for it, and the strand is gone rather than repaired.

### What is still open: the rise from 32768 to 65536

`tools/linklen.py` at 480 MHz and a 12.5 MHz link failed on both images
today, at the same step: 256 through 32768 clean, then 65536 "did not
establish: no reply to verb 0x12 within 2.0s". On `4d14022e` the return to
256 then failed too, and the coprocessor read over the debug port while
stuck showed `CR2.TSIZE` 16383 (armed for 65536), `SR.CTSIZE` 13569 and
PA15 high - the strand above. On `26c743e0` the return succeeded and only
the rise failed. Both failures are in `length_gate.csv`. The same image
passed this gate at 06:00, so the rise fails some of the time and not
always.

The gate rises from 32768; every rise in the table above was from 256 and
none failed. The application processor restart in the entry above was also
a rise from 32768 to 65536. Two observations, one step, cause not read: no
sweep is recorded on this image until the gate passes.

## 2026-12-07 - the rise from 32768 armed a slot the new division did not have

### Reproduced, and read where it stopped

A scratch script stepped 256, 32768 with two seconds of traffic, then
65536, at a 480 MHz core and a 12.5 MHz link, sending nothing further once
a step failed. The first rise to 65536 failed: the board-side switch put
the controller at 65536, then every verb went unanswered.

One verb sent while stuck, with both ends read either side of it: the
controller's transfer count rose by one and its transfer time by 45.9 ms,
which is 65536 bytes at 12.5 MHz, and it logged an all-zero header. On the
coprocessor, `TSIZE`, `SR` and `eot_n` did not move. The peripheral was
enabled (`CR1` 0xE001) with end-of-transfer, underrun and overrun flags set
and their interrupts enabled, and interrupt 51 pending in the interrupt
controller but never taken, because the core was in a fault handler:

| register | value | reading |
|---|---|---|
| `CFSR` | 0x01000000 | `UNALIGNED`, a usage fault |
| `HFSR` | 0x40000000 | `FORCED`, escalated to hard fault |
| `CCR` | 0x00070210 | alignment trapping off, so only doubleword, multiple and exclusive accesses fault this way |
| halted at | `arch_system_halt` | Zephyr's fatal error path, with `_kernel.current` = `k_sys_work_q` |

The work queue's own doubleword loads in `status_work_fn` are of 8-byte
aligned counters, so the fault came from a pointer it followed rather than
from its own code.

### The slot table

| | 0 | 1 | 2 | 3 |
|---|---|---|---|---|
| `rx_slot_at` | 24020200 | 24030200 | 24030200 | **24038200** |
| `tx_slot_at` | 24000000 | 24010000 | 24010000 | **24018000** |

with `rx_carved_for` and `rx_stride` both 65536. Slots 0 and 1 had been
placed for the new division; 2 and 3 kept their 32768-byte places. 65536
bytes from `0x24038200` ends at `0x24048200`, 32 KB past the arena's end
at `0x24040200`, over `blk.1`, the thread objects, `slice_timeouts` and
`k_sys_work_q`. The overrun itself was not observed in memory: the words
after the arena were first taken for payload and are `blk.1`'s own
pattern, present unchanged on a link that never overran.

### Why the arming named slot 3

`x8h7x_exchange_done` fills the next arming's descriptor with the ring's
slot indices, and then `arm_or_park` applies the rise through
`recarve_for_length`. The carve resets both rings to slot 0 and places only
the new depth's slots, but the descriptor still held the old index. With
four slots at 32768 bytes that index is 3 a quarter of the time. From 256,
every slot of the division starts within the first kilobyte, so the same
mistake ends inside the arena; that is why every rise from 256 worked. The
thread-side fall already required both indices to be zero for this reason;
the rise did not.

### The fix, and what it measured

After a carve that was applied, the arming takes its indices from the
rings, which are zero. A slot index at or past the depth now parks instead
of arming, as a backstop. Image `72413911`, still 0.1.12, flashed through
the loader, `linkcheck` 87 checks passed, gated and confirmed.

Predicted before the run: five of five rises from 32768 establish with no
fault.

| test | result |
|---|---|
| 256, 32768, 65536, 256, five cycles, 12.5 MHz link | **5 of 5**; 0 check errors, stalls or reverts at any step |
| `tools/linklen.py`, 480 MHz, 12.5 MHz link | **9 of 9**, 65536 included, 0 bad checks; recorded in `length_gate.csv` |
| returns from 65536, 6.3 MHz link, three cycles | 3 of 3, +33 or +34 completions, 0 check errors, 0 frozen |

The application processor restart recorded two entries above was also a
rise from 32768 to 65536, but nothing on the coprocessor writes the
controller's memory, so this does not explain it.

## 2026-12-07 - 32 MHz re-swept on the image with both transition fixes

`docs/measured/measured_32MHz.md` is rewritten from this run and its 54 rows
are appended to `docs/measured/sweep_log.csv` as run `20261207-073950-32MHz`.

Image `72413911`, 0.1.12, with the two fixes above. Gates on this image
first: `linkcheck` 87 checks passed and `tools/linklen.py` 9 of 9 lengths
at 480 MHz. The coprocessor was reset over the debug port immediately
before, then commanded to 32 MHz over the link; it read back `cpu_hz`
32000000 at voltage scale 3, as on 2026-12-06.

    python tools/x8link.py clk 32 --host <board>
    python tools/linktable.py --host <board> --sizes fine --safe-hz 6300000 \
        --force-results --raw <scratch>/raw32.txt

### Against the 0.1.11 run at this rung

| | 0.1.11, 2026-12-06 21:41 | 0.1.12, both fixes |
|---|---:|---:|
| points of 54 | 54 | **54** |
| lengths carried | 256-65536 | **256-65536** |
| bad checks | 0 of 1297194 | **0 of 1289862** |
| dropped exchanges, reverts | 0 | 0 |
| wire megabytes a second, 32768 bytes at 25 MHz | 1.36 | 1.363 |
| microseconds per exchange, 65536 bytes at 25 MHz | 71268 | 72025 |

Every cell is within about one percent of the earlier run. That is what the
fixes predict: both act on a length change, and a sweep changes length once
per group, upward, and returned to the fallback without a revert. Traffic at
a fixed length is untouched by either.

### What the table says about the rung

- **The coprocessor is the limit above a 12.5 MHz link.** From 4096 bytes
  up it reads 0.0% idle at 12.5, 16.67 and 25 MHz, and wire throughput
  stops rising past 12.5 MHz: 1.371 megabytes a second at 32768 bytes
  whether the link is requested at 12.5 or 16.67 MHz.
- **65536 bytes costs more per exchange than its length accounts for**:
  72025 microseconds at 25 MHz against 24033 at 32768, about three times
  for twice the bytes, while the coprocessor is 33.8% to 64.0% idle. The
  note at `recarve_for_length` records that a 65536-byte division leaves
  two slots and that two slots assert back pressure on every exchange;
  that fits these numbers and was not measured in this run.

## 2026-12-07 - 4 MHz commanded: the link does not carry, and the trial's return needed a reset

The first time this rung has been reached at all; the entry that tabulated
the fallback across core clocks lists 8 and 4 MHz as unflashed, and 8 MHz has
since failed 97% of its checks at the fallback. A diagnostic, kept out of
`docs/measured/sweep_log.csv` and the `measured_<N>MHz.md` files.

Image `72413911`, 0.1.12. Coprocessor reset over the debug port, then:

    python tools/x8link.py clk 4 --hold 120 --host <board>

### At the rung

The command itself got no reply - "no reply to verb 0x19 within 2.0s", with
the controller counting 718 resyncs. Read over the debug port without a
halt:

| read | value | reading |
|---|---|---|
| `RCC_CFGR` | 0x1B | system clock from PLL1 |
| `RCC_PLL1DIVR` | N 32, P 64 | 8 MHz reference times 32 over 64: **4 MHz** |
| `RCC_D1CFGR` | 0x48 | core undivided, bus clock halved |
| `CFSR` | 0 | no fault |
| `eot_n` | 7, unchanged over 3 s | 7 completions since the reset, then none |

So the part reached the rung and kept running, and the link stopped at
once. No traffic was driven, so there is no check count for this rung.

### After the trial's deadline

The trial was given 120 seconds. Polled every 10 seconds for 240 seconds
after the command, nothing answered. Read then:

| read | value | reading |
|---|---|---|
| `RCC_PLL1DIVR` | N 120, P 2 | **480 MHz**, the boot rate |
| `CFSR`, `ICSR` | 0, 0 | no fault, nothing pending |
| `CR2.TSIZE` | 63 | armed at the 256-byte fallback |
| `eot_n`, `bad_hdr_n` | 25 then 26, 23 then 24 | across one verb from the controller |
| `bad_hdr_first`, `bad_hdr_last` | 0, 0 | the rejected headers were all zero |

Each verb the controller sent cost it one 256-byte transfer (0.46 ms at
6.3 MHz) that the coprocessor completed and rejected as an all-zero header -
the controller clocking an empty frame rather than the verb. The controller
also logged `coprocessor epoch 261, so it has restarted since this end last
heard from it`.

A debug-port reset of the coprocessor alone restored the link: `wire`
answered three seconds later at 480 MHz with 0 check errors.

### What is and is not established

- **4 MHz does not carry the link at the fallback.** Established, though
  not counted: no traffic ran.
- **The trial's return did not restore the link.** Established: the core was
  back at 480 MHz and four minutes of verbs went unanswered.
- **The return was the trial's own step back, not a restart.** Settled
  afterwards from the controller's kernel log, with no reset and no flash.
  The epoch is a boot count kept across restarts, and the controller logs
  each new one it hears:

  | time, UTC | epoch logged | what it was |
  |---|---:|---|
  | 15:54:30 | 261 | the debug-port reset before `clk 4`, heard while the link still carried |
  | 16:00:24 | 262 | the debug-port reset that restored the link, about six minutes later: 120 s of trial and 240 s of polling |

  The coprocessor then read 262 with `epoch_valid 1`. A restart during the
  trial would have taken the count to 262 and the recovery reset to 263.
  The `epoch 261` message cited above is the pre-trial reset's, so it says
  nothing about the trial. `eot_n` in the twenties does not point to a
  restart either: 7 completions at the rung plus one per verb polled
  reaches the twenties on a part that never restarted.
- **Why the coprocessor received only all-zero headers** is not
  established. The reading above, a controller holding its verbs for a
  restarted peer, is ruled out twice: there was no restart, and the
  driver's restart handling (`kernel/x8h7/0018`) only logs, warns of a
  length mismatch and re-announces; it holds nothing. Its back-pressure
  wait (`0019`) does not clock an empty frame either; it does not
  transfer at all. Two readings remain, untested: the controller clocked
  empty frames, or it clocked the verbs and the coprocessor's receive side,
  after the return from 4 MHz, delivered zeros. What the controller
  transmitted, read beside the coprocessor's receive buffer and its direct
  memory access (DMA) stream state, separates them.

## 2026-12-07 - 8 MHz commanded with a 30-second trial: the return leaves the link working

The 4 MHz entry above left the link dead after the trial's return. This
repeats the trial one rung up, to see whether the return itself is at
fault. A diagnostic, kept out of `docs/measured/sweep_log.csv` and the
`measured_<N>MHz.md` files.

Image `72413911`, 0.1.12, link at 6.3 MHz and 256 bytes. Coprocessor reset
over the debug port, then a scratch script read both ends before the
command, at the rung, and after the deadline, with no reset after the
trial:

    python tools/x8link.py clk 8 --hold 30 --host <board>

Predicted before the run: the link stops at the rung, the part returns to
480 MHz at the deadline, and the link stays dead with every verb arriving
as an all-zero header. Falsified if the link answers after the return.

### What it measured

| read | before | at 8 MHz | after the deadline |
|---|---|---|---|
| `clk 8` reply | | `clk_status ok`, `clk_hz` 8000000 | |
| `trials`, `auto_reverts`, `trial_armed` | 1, 1, 0 | 2, 1, 1 | **2, 2, 0** |
| `RCC_PLL1DIVR` | 0x01010277, 480 MHz | 0x7777EE77, 8 MHz | **0x01010277**, 480 MHz |
| `wire` | answered | answered | **answered, 3 of 3** |
| check errors, stalls, `rx_dropped`, SPI error flags | 0 | 0 | 0 |
| `CFSR`, `HFSR` | 0 | 0 | 0 |

**The prediction is falsified.** The trial stepped back on its own,
`auto_reverts` 1 to 2, and the link carried every verb after it. So a
trial's return does not by itself leave the link dead; whatever did so at
4 MHz depends on that rung.

The 8 MHz rung also answered verbs while it held. The record of 97% bad
checks at 8 MHz is a count under traffic; single verbs were all this run
sent.

`RCC_PLL1DIVR` at the rung, 0x7777EE77, decodes as `DIVN` 120 and `DIVP`,
`DIVQ` and `DIVR` all 120: an 8 MHz reference times 120, over 120, is
8 MHz, and `DIVP` 120 is the divider the reply reported. The clock code
sets all three output dividers, not only `DIVP`.

### What it shows about the 4 MHz failure

The controller's packet log, switched on for one verb after the return,
shows what a working verb looks like on the wire: one exchange carrying
the verb's header (`0C 00 59 55`), then one all-zero transmit frame per
reply frame, clocked to collect the reply. On the coprocessor that verb
moved `eot_n` by 6 and `bad_hdr_n` by 5: the empty frames that collect a
reply count as rejected headers on a healthy link.

At 4 MHz each verb moved both counters by 1. So the exchange that should
have carried the verb's header was the one the coprocessor read as all
zeros, and no reply followed it. That narrows the 4 MHz entry's open
question to that one exchange: whether the controller clocked the verb
and the coprocessor's receive side delivered zeros, or the controller
clocked zeros. Its packet log, on for the next 4 MHz attempt, decides it.

## 2026-12-07 - 4 MHz again: the controller sent the verb, and the receive stream was off

The same scratch script as the 8 MHz entry, at 4 MHz with a 30-second
trial, and the controller's packet log switched on for one verb after the
deadline. Image `72413911`, 0.1.12, link at 6.3 MHz and 256 bytes,
coprocessor reset over the debug port before the trial and again only
after every read below was taken. A diagnostic, kept out of the sweep
log.

Predicted: the link stops at the rung and stays dead after the step back.
Confirmed: `clk 4` got no reply, the trial stepped back on its own
(`auto_reverts` 2 to 3, `RCC_PLL1DIVR` back at 0x01010277), and the verb
after it got no reply. The reset afterwards restored the link at once.

### The controller sent the verb

The packet log for that verb:

```
TX: len = 256, data = [ 0C 00 59 55 0A 01 08 00 A5 5A 83 02 12 01 ...
RX: len = 256, data = [ 00 00 55 55 0A 01 E7 00 77 72 69 74 74 65 6E ...
```

The transmitted header is the verb's own, the same bytes a working verb
carries in the 8 MHz entry. So the controller did not clock an empty
frame; the coprocessor read zeros where a real header was sent. That
settles the question the 4 MHz entry left open.

The received bytes after the header are text, `written 0x3f3f7e1f`, then
`clk_cr_on`, `clk_vos 3` and more: the body of the clock command's reply,
still in the transmit buffer from before the link stopped.

### The coprocessor's receive engine

Direct memory access (DMA) controller 1, stream 1 is the receive engine
(multiplexer channel 1); stream 0 transmits.

| read | before the trial | at 4 MHz | after the deadline | after the debug verb |
|---|---|---|---|---|
| `S1CR` | 0x5415, enabled | **0x5414, disabled** | 0x5414 | 0x5414 |
| `S1NDTR` | 63 | **0** | 0 | 0 |
| `S1M0AR` | 0x24020400 | 0x24020500 | 0x24020500 | **0x24020200** |
| `DMA1_LISR` | 0x411 | 0x440 | 0x440 | 0x441 |
| `spi_ovr_n` | 0 | 3 | 3 | **62** |
| `spi_udr_n` | 0 | 4 | 4 | 4 |
| `eot_n`, `bad_hdr_n` | 8, 6 | 13, 10 | 13, 10 | 14, 11 |
| `CFSR` | 0 | 0 | 0 | 0 |

Read as follows, each from the row above it:

- **The receive stream went off at the rung and stayed off.** `S1CR`
  differs from its working value only in `EN`, and the count is zero.
  The return to 480 MHz did not change either.
- **The verb's exchange did reach the arming code.** `S1M0AR` moved to
  slot 0 across it, so `dma_reload` wrote the stream's addresses. The
  stream still read disabled with a zero count afterwards.
- **One 256-byte exchange cost 59 overruns.** That fits a stream taking
  no words: the peripheral's receive buffer fills after a few words of the
  64, and each one after that overflows it. The counter counts handler
  entries that found the overrun flag, not words, so the fit is an
  inference.
- `DMA1_LISR` bits: 0x411 is `FEIF0`, `HTIF0` and `HTIF1`; 0x440 is
  `FEIF1` and `HTIF1`; 0x441 adds `FEIF0`. `FEIF1`, a first-in first-out
  error flag on the receive stream, appears at the rung and stays set.
  No transfer-error flag on either stream at any point.
- The first two words of all four receive slots read zero at the rung and
  after; there is no baseline read of them on a working link, so this is
  not used.

At 8 MHz none of this happened: `S1CR` stayed enabled and `spi_ovr_n`
stayed 0.

### What is and is not established

- **Established:** the 4 MHz failure is the coprocessor's receive engine,
  disabled at the rung, and nothing the step back or later arming does
  turns it on again. The controller is not involved.
- **Not established:** why the stream reads disabled with a zero count
  right after a reload that wrote its address. Zephyr's
  `dma_stm32_reload` disables the stream, writes the addresses and count,
  and sets `EN` with no check of the stream's flags in `DMA1_LISR`, and
  `FEIF1` was set at every read after the rung. Whether a set flag stops
  `EN` from taking, or the stream starts and stops at once, was not read.
- **Not read:** `arm_failures`, the stream's first-in first-out control
  register `S1FCR`, and a working link's `DMA1_LISR` and slot contents to
  compare with. Read all four next time, before the reset.

## 2026-12-07 - 4 MHz a third time: the receive stream finishes with nothing clocked

The entry above, repeated with the four reads it lacked, a working-link
baseline taken first, and the DMA driver's own record of the receive
stream (`dma_stm32_streams_0`, stream 1). Image `72413911`, 0.1.12, link
at 6.3 MHz and 256 bytes, reset before the trial and only after every read.
A diagnostic, kept out of the sweep log.

Predicted: `FEIF1` clear and `arm_failures` 0 on the working link; after
the rung `FEIF1` set, the stream off, and `arm_failures` still 0. All four
held. The failure repeated exactly: no reply to `clk 4`, the trial stepped
back on its own (`auto_reverts` 3 to 4), and the verb after it got no
reply.

### Working link against the failure

| read | working, after a verb | at 4 MHz and after the step back |
|---|---|---|
| `S1CR` | 0x5415, `EN` set | 0x5414, `EN` clear |
| `S1NDTR` | 63 | 0 |
| `DMA1_LISR` | 0x411: `FEIF0`, `HTIF0`, `HTIF1` | 0x440: `FEIF1`, `HTIF1` |
| `S1FCR`, `S0FCR` | 0x21, 0x09 | 0x21, 0x09 |
| `arm_failures` | 0 | 0 |
| driver record, `busy` byte | 1 | **0** |
| first two words of each receive slot | 0 | 0 |

The driver record decodes against `struct dma_stm32_stream`: direction 2,
peripheral to memory; multiplexer channel 1; `source_periph` 1,
`hal_override` 0; `busy` at offset 10; word sizes 4 and 4; no callback.

What this changes in the entry above:

- **The leftover-flag suspect is weakened.** On the working link the
  transmit stream runs every exchange with its own first-in first-out
  error flag, `FEIF0`, set. So a set `FEIF` does not by itself stop a
  stream from starting on this part. `S1FCR` is direct mode with the flag's
  interrupt off, the same in both states.
- **The receive slots read zero on a working link too**, so the zeros
  read during the failure say nothing.

### The stream completes with no exchange clocked

Across the one verb sent after the step back, the controller's
`t_trx_n` rose by exactly 1 and the coprocessor's `eot_n` by 1. In that
one exchange the stream was already off, and `spi_ovr_n` rose by 59. Its
completion then re-armed the stream: `S1M0AR` moved from 0x24020300 to
0x24020400, and `dma_stm32_reload` sets `busy`, writes the count and sets
`EN`. Nothing was clocked after that, yet the next read, two seconds
later, found `EN` clear, the count at zero and `busy` clear.

Zephyr's driver clears `busy` in its interrupt handler on a transfer
complete, or on the branch it logs as a transfer error, and the firmware
calls no `dma_stop`. `TEIF1` was clear at every read. So after the last
reload the stream ran its 64 words to completion while no clock came
from the controller: it was fed by a request with no received data
behind it. What raises that request is not established.

### Where this leaves item 1

- **Established:** at 4 MHz the coprocessor's receive stream starts
  completing without data, and every re-arming after that does the same,
  at 480 MHz too. Each real exchange then finds it finished and overruns.
- **Not established:** what asserts the receive request. Unread so far:
  the multiplexer's channel 1 register (`DMAMUX1_C1CR`, 0x40020804), and
  whether a stream armed by hand in this state empties with nothing
  clocked, which would show the request held without an exchange.

## 2026-12-07 - the receive stream armed by hand: the peripheral's request is held with nothing to read

Both tests the entry above named, made in one debug-port attach on a
wedged link. Image `72413911`, 0.1.12, link at 6.3 MHz and 256 bytes.
Coprocessor reset, `clk 4 --hold 30`, no reply, the deadline passed and a
verb after it got no reply: the same failure as the three entries above.
Then, with the core running and nothing halted, writes to the stream's
registers through the debug port, and a coprocessor reset afterwards. A
diagnostic, kept out of the sweep log.

Predicted before the run: armed as the driver arms it, the stream empties
with the controller clocking nothing; armed with the multiplexer channel's
request routing cleared, it keeps its count.

### State before any write

| read | value | reading |
|---|---|---|
| `DMAMUX1_C1CR` | 0x3D | request 61, the SPI3 receive request; the same value the build's devicetree gives |
| `DMAMUX1_C0CR` | 0x3E | request 62, the SPI3 transmit request |
| `DMAMUX1_CSR` | 0 | no synchronization overrun |
| `SPI3_SR` | 0x00010000 | `RXP` clear, nothing in the receive buffer; `OVR` clear |
| `S1CR`, `S1NDTR` | 0x5414, 0 | off, count zero |

### What the writes did

| step | `S1CR` after | `S1NDTR` after, 8 reads |
|---|---|---|
| A: count 64, then `EN` | 0x5414, off | **0 at every read** |
| C: stream off, `DMAMUX1_C1CR` 0, count 64, `EN` | 0x5415, on | **64 at every read** |
| restore `DMAMUX1_C1CR` to 0x3D | 0x5414, off | **0 at every read** |

The controller's `t_trx_n` read 1306955 before the attach and after it.
No exchange was clocked.

Both predictions held:

- **Armed with its request routed, the stream ran 64 words to completion
  before the first read**, with nothing clocked and `RXP` clear.
- **With the routing cleared, the same arming held its count**, so
  nothing but the routed request was draining it.
- **Putting the routing back emptied it at once**, still with nothing
  clocked.

So the SPI3 receive request is asserted and held while the peripheral
reports nothing to read. After the 4 MHz rung every arming of the receive
stream is consumed by that request in the time it takes to arm it, and
the real exchange that follows finds the stream finished.

### A correction to the entry above

That entry read the driver's `busy` byte as 0 and inferred from it that
the stream had completed. In this run the byte read 1 in the same wedged
state and stayed 1 through every write. The completion is shown here
directly, by the count; the `busy` reading is not used.

### What is and is not established

- **Established:** the failure is a receive request held asserted by SPI3
  with `RXP` clear. It starts at 4 MHz, after the first overruns, and
  survives the return to 480 MHz.
- **Not established:** why the request stays asserted, and whether
  turning the peripheral's receive request off and on again, or disabling
  and re-enabling the peripheral, clears it. Both can be tried over the
  debug port on a wedged link before any firmware changes.
- **Not established either:** why 4 MHz overruns at all. At that rung the
  bus clocks are 2 MHz for the DMA controller and 1 MHz for SPI3's
  registers (`RCC_D1CFGR` and `RCC_D2CFGR` each halve), against a 6.3 MHz
  link; that is a reading of the dividers, not a measurement of what the
  engine could carry.

## 2026-12-07 - a reset of SPI3 alone clears the held request and restores the link

Three recoveries tried over the debug port on a wedged link, with the core
running, each followed by arming the receive stream by hand (count 64,
`EN`) and reading it back with nothing clocked. Image `72413911`, 0.1.12,
link at 6.3 MHz and 256 bytes. A diagnostic, kept out of the sweep log.

### How often 4 MHz wedges

Six trials of `clk 4 --hold 30` from a fresh reset today, counting the one
the first 4 MHz entry recorded: five left the link dead after the step
back. The sixth did not, and in that one `spi_ovr_n` read 0 after the
rung, where every wedged trial read 3 or more. Every trial got no reply to
`clk 4` itself.

### Switching SPI3 off and on does not clear it

| step | `S1NDTR` after arming |
|---|---|
| `SPE` cleared | **64, held**: the request drops while the peripheral is off |
| `SPE` set again | **0**: the request is back at once |
| `SPE` cleared, `RXDMAEN` cleared and set, `SPE` set | **0** |

Three verbs afterwards went unanswered and `spi_ovr_n` rose from 63 to
240. Whatever holds the request survives the peripheral's own enable bit.

### A reset of SPI3 through the clock controller does

On a second wedged link, in one attach:

1. Receive stream off; `SPI3RST` in `RCC_APB1LRSTR` set and cleared. SPI3
   then read its reset values (`CFG1` 0x00070007, `CRCPOLY` 0x107, every
   other register 0).
2. The configuration read before the reset written back with `SPE` clear:
   `CFG1` 0x005FC01F, `CFG2` 0x04000000, `IER` 0x68, `CR2` 0x3F, `CRCPOLY`
   0x04C11DB7.
3. Receive stream armed: count 64, held.
4. `CR1` back to 0xE001, `SPE` set: count **64, held**, and `SPI3_SR` 0.

Then, with no reset of the coprocessor:

| | before the writes | after |
|---|---|---|
| `wire` | no reply | **answered, 3 of 3** |
| `spi_ovr_n` | 60 | 60, no further overruns |
| `S1CR`, `S1NDTR` between exchanges | 0x5414, 0 | 0x5415, 63, as on a working link |

The firmware carried on from where it was: the replies counted 15, 21 and
27 exchanges since its start, so it had not restarted.

### What this establishes

- **The held request is inside SPI3.** Only a reset of that block clears
  it; the DMA controller and the multiplexer were not touched.
- **The rest of the firmware survives it.** With SPI3 reset and
  reconfigured and the receive stream re-armed, the link resumed on the
  same run of the firmware.
- **A firmware recovery follows from it**: when the receive stream is
  found finished with no exchange clocked, reset SPI3 through the clock
  controller, reconfigure it and re-arm. Not built.
- **Still open:** why the first overruns happen at 4 MHz at all, and
  whether any overrun at any rung leaves the request held, or only these.

## 2026-12-07 - SPI3 is reset after an overrun, and a 4 MHz trial no longer leaves the link dead

The recovery the entry above pointed to, built. Image `0958b788`, still
0.1.12. Before each arming, `arm_exchange` already cleared `SPE`, both
request enables and every flag. Now, if an overrun was seen since the last
arming - by the error branch of the interrupt handler, or still in `SR`
when the arming starts - it also resets SPI3 through `SPI3RST` and writes
back the configuration `configure_peripheral` set at start, now in
`program_peripheral`. `spi_resets` in the `dwt` verb counts it.

Flashed through the loader. `linkcheck` 87 checks passed. `tools/linklen.py`
at 480 MHz and a 12.5 MHz link: 9 of 9 lengths, 0 bad checks, recorded in
`length_gate.csv`. Gated, then confirmed after the trials below.

### The prediction, and what it measured

Written before the flash: at 4 MHz the link still stops; after the trial
steps back to 480 MHz, a verb is answered with no debug-port reset, and
`spi_resets` reads at least 1. Falsified by a verb going unanswered after
the step back with `spi_resets` above 0.

Three trials of `clk 4 --hold 30`, each from a fresh debug-port reset,
read over the debug port at each step:

| trial | `clk 4` | `spi_ovr`, `spi_udr` at the rung | `spi_resets` | receive stream after the step back | `wire` after the step back |
|---:|---|---|---:|---|---|
| 1 | no reply | 6, 6 | 4 | enabled, count 63 | **3 of 3 answered** |
| 2 | no reply | 5, 5 | 4 | enabled, count 63 | **3 of 3 answered** |
| 3 | no reply | 0, 0 | 4 | enabled, count 63 | **3 of 3 answered** |

The prediction held in all three. The earlier image, given the same trial,
left the link dead in five of six. `check_errors` stayed 0 and `CFSR` 0
throughout, and `spi_resets` did not move after the step back: the resets
all happened at the rung, and traffic at 480 MHz caused none.

### `spi_ovr` undercounts

Trial 3 took 4 resets with `spi_ovr` at 0. A reset is taken only on an
overrun, so these four were overruns `spi_ovr` did not count: it counts
only those the interrupt handler's error branch sees, and an overrun whose
flag is set when the completion arrives goes through the completion branch
and is found by the arming instead. So `spi_resets` is the better count of
overrun exchanges, and the one earlier 4 MHz trial that did not wedge
with `spi_ovr` at 0 may have overrun as well.

### Still open

- **4 MHz still does not carry the link.** The recovery restores it after
  the rung; it does not make the rung work.
- **The cost of the wider arming** after an overrun: no check error was
  counted in these trials, but at 4 MHz nothing carried traffic to show
  one.

## 2026-12-07 - back pressure at 32768 against 65536 bytes: it explains nothing at 32 MHz

The 32 MHz sweep entry above found 65536 bytes costing about three times
the time of 32768 per exchange, and pointed at the note by
`recarve_for_length`: a 65536-byte division has two slots, and two slots
assert back pressure on every exchange. Unmeasured until now. A
diagnostic, kept out of the sweep log.

Image `0958b788`, 0.1.12. Coprocessor reset before each core clock. One
`tools/linkcell.py` run of 10 seconds per cell at a 25 MHz link, two runs
per length, alternating. `wire` read either side of each run for
`exchanges` and `flow_holdoff`; the arming count is the cell tool's,
from the arming instrument.

`flow_holdoff` counts assertions of the hold line, once per hold, not
how long a hold lasts. The `exchanges` delta includes the few exchanges
that set the length up and park it again, so the ratio below is a
little low against the traffic alone.

Predicted: at 65536 bytes about one hold per exchange, at 32768 well under
one. Falsified if the two lengths show the same ratio.

| core | length, bytes | armings in 10 s | milliseconds per arming | holds | `exchanges` | holds per exchange |
|---:|---:|---:|---:|---:|---:|---:|
| 32 MHz | 32768 | 453, 452 | 22.1 | 439, 440 | 526, 525 | **0.84** |
| 32 MHz | 65536 | 172, 172 | 58.1 | 199, 199 | 246, 246 | **0.81** |
| 480 MHz | 32768 | 778, 778 | 12.9 | 1, 1 | 851, 852 | **0.001** |
| 480 MHz | 65536 | 384, 384 | 26.0 | 411, 411 | 457, 459 | **0.90** |

Milliseconds per arming is 10 seconds over the armings. The wire alone,
at 25 MHz, takes 10.5 ms for 32768 bytes and 21.0 ms for 65536. Every cell
read 0 bad checks, 0 stalls, 0 drops and 0 `spi_resets`.

### What it shows

- **At 480 MHz the prediction holds, and the cost does not.** Two slots
  hold the controller off on 90% of exchanges and four slots almost never,
  yet 65536 bytes take 26.0 ms, 2.0 times the 12.9 ms of 32768: the
  ratio of the bytes. Above the wire time, 32768 bytes cost 2.4 ms and
  65536 cost 5.0 ms: the same per byte, with holds on nearly every
  exchange at one length and almost none at the other.
- **At 32 MHz the prediction is falsified.** Both lengths hold the
  controller off on more than 80% of exchanges, and 65536 bytes still take
  2.6 times as long as 32768 (58.1 against 22.1 ms). So how often the hold
  line is asserted does not account for the extra time. Above the wire
  time, 32768 bytes cost 11.6 ms and 65536 cost 37.1 ms: 3.2 times for
  twice the bytes.

### Where the time goes: the coprocessor's own processing

The controller's timers do not separate the holds: its wait on the hold
line runs in `x8h7_pkt_send` before the timed `spi_sync`, so it is in none
of the four intervals. The coprocessor's `feed_us` and `feed_bytes` in
`wire` are its time handing received bytes to the frame parser and the
bytes handed, which is the processing a hold waits on. The same runs
repeated with those read either side, two runs per cell, identical to
within 0.1%:

| core | length, bytes | `feed_bytes` | `feed_us` | microseconds per byte | processing per arming | milliseconds per arming | wire, ms |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 32 MHz | 32768 | 14446414 | 10174592 | 0.704 | 22.5 ms | 22.1 | 10.5 |
| 32 MHz | 65536 | 10635934 | 7462864 | 0.702 | 43.4 ms | 58.1 | 21.0 |
| 480 MHz | 32768 | 25077274 | 1169456 | 0.047 | 1.5 ms | 12.9 | 10.5 |
| 480 MHz | 65536 | 24468934 | 1139263 | 0.047 | 3.0 ms | 26.0 | 21.0 |

Processing per arming is `feed_us` over the run's armings (453, 172, 779
and 384); the counters also take in the exchanges that set each run up,
so it is a little high.

- **The processing costs the same per byte at both lengths**: 0.70
  microseconds a byte at 32 MHz, 0.047 at 480 MHz. Nothing per byte grows
  with the length.
- **At 32 MHz and 32768 bytes the period is the processing**: 22.1 ms an
  arming against 22.5 ms of processing, with the 10.5 ms of wire hidden
  inside it.
- **At 32 MHz and 65536 bytes it is the processing plus most of the
  wire**: 58.1 ms against 43.4 + 21.0 = 64.4 ms if the two added in full.

That fits the hold rule. `x8h7x_rx_hold` holds the controller off below
two free slots. With four slots at 32768 bytes, one slot being processed
leaves three free, so the next transfers run during the processing; the
holds counted there come later, once received slots queue up behind it.
With two slots at 65536 bytes, one being processed leaves one free, below
two, so the controller waits out the processing before every transfer, and
the wire time adds to it. That reading uses the slot counts
and this hold rule; the overlap itself was not timed. At 480 MHz the
processing is 1.5 and 3.0 ms, so whether it overlaps hardly shows, and the
cost stays at the ratio of the bytes.

### What would change it

Not tried: more slots at 65536 bytes - a larger receive arena, or a hold
rule that lets the armed slot fill while one is processed. The comment on
`x8h7x_rx_hold` says why the threshold is two: a hold must be in force
before the exchange it is meant to stop has begun.

## 2026-12-07 - 4 MHz carries the link at a 3.125 MHz link clock: the overruns follow the link clock

Why 4 MHz overruns at all. At that rung the clock code leaves the bus
dividers where the devicetree sets them (`HPRE_DIV` in `coreclock.c`), so
`RCC_D1CFGR` and `RCC_D2CFGR` each halve: 2 MHz for the bus the DMA
controller runs on, 1 MHz for SPI3's registers. A 6.3 MHz link delivers a
32-bit word every 5.1 microseconds in each direction.

Image `0958b788`, 0.1.12, 256-byte fallback. For each link clock: a
debug-port reset, the controller's `link_hz` written, `wire` answered at
480 MHz, then `clk 4 --hold 60`, four `wire` verbs at the rung, and the
counters read over the debug port. Link clocks are as requested of the
controller. `link_hz` was put back to 6300000 at the end. A diagnostic,
kept out of the sweep log.

Predicted: if the bus clocks are the limit, some lower link clock carries
verbs at 4 MHz with no overruns. Falsified if none does.

| link clock | `clk 4` reply | verbs answered at 4 MHz | `spi_ovr`, `spi_udr`, `spi_resets` after them |
|---:|---|---:|---|
| 6.3 MHz | none | **0 of 4** | 8, 40, 8 |
| 3.125 MHz | `clk_status ok`, `clk_hz` 4000000 | **4 of 4** | 0, 0, 0 |
| 1.5625 MHz | ok | 4 of 4 | 0, 0, 0 |
| 781.25 kHz | ok | 4 of 4 | 0, 0, 0 |
| 390.625 kHz | ok | 4 of 4 | 0, 0, 0 |

`check_errors` read 0 throughout, and `RCC_PLL1DIVR` read 0x3F3F7E1F,
4 MHz, at every rung read.

### What it shows

- **The prediction held.** At a 3.125 MHz link and below, 4 MHz answers
  every verb, including the `clk 4` command itself, with no overrun and
  no underrun. At 6.3 MHz it answers none.
- **Underruns come first, and outnumber the overruns.** Straight after
  the switch at 6.3 MHz, before any verb, `spi_udr` read 4 and `spi_ovr`
  0; after four verbs, 40 and 8. The transmit side misses its words as
  well as the receive side.
- **The limit lies between 5.1 and 10.2 microseconds a word.** That is
  between 10 and 20 cycles of a 2 MHz bus to move a word each way. This
  reading takes the bus clocks as the cause because the core clock is the
  same in every row and only the link clock changed; the bus cycles per
  transfer were not measured.
- **Only verbs ran.** The rung carries single verbs at 3.125 MHz; how
  much traffic it carries there, and with how many bad checks, is not
  measured.

### What would change it

Not tried: undivided buses below the rate that needs the halving. The
divider is a devicetree constant today, so this means the clock code
choosing it per rung, with the flash wait states derived from the bus
clock that results.

## 2026-12-07 - 480, 240, 120 and 64 MHz re-swept on `0958b788`: no bad checks, about 0.8% slower

The four rungs swept again on the image that resets SPI3 after an overrun,
so the tables describe the image in use. Each rung from a debug-port reset,
then `clk` to the rung, then `tools/linktable.py --sizes fine --safe-hz
6300000`: nine lengths from 256 to 65536 bytes by six requested link
clocks, 54 points a rung. The tables are `docs/measured/measured_480MHz.md`
and its three siblings; the rows are in `sweep_log.csv`. Compared with
each rung's previous sweep, which for 480, 240 and 120 MHz was on 0.1.11:

| core | checks | bad checks | reverts | dropped | wire bytes a second, mean change over 54 cells | lowest and highest cell |
|---:|---:|---:|---:|---:|---:|---|
| 480 MHz | 97766 | 0 | 0 | 0 | -0.8% | -2.2% at 512 B, 25 MHz; +0.7% at 256 B, 8.4 MHz |
| 240 MHz | 195001 | 0 | 0 | 0 | -0.8% | -2.1% at 256 B, 12.5 MHz; +0.1% at 65536 B, 8.4 MHz |
| 120 MHz | 389648 | 0 | 0 | 0 | -0.8% | -1.8% at 512 B, 25 MHz; +0.1% at 65536 B, 8.4 MHz |
| 64 MHz | 730419 | 0 | 0 | 0 | -0.8% | -2.1% at 512 B, 25 MHz; +0.2% at 65536 B, 8.4 MHz |

- **Every point carried**, every length up to 65536 bytes at every rung,
  with no bad check, revert or dropped exchange.
- **The change is the same at every rung**, -0.8% on the mean. 32768
  bytes at a 25 MHz link went from about 13.19 to 13.42 ms an exchange at
  all four rungs alike. A cost that does not scale with the core clock is
  not the coprocessor's processing; which side it is on was not measured.
  The 64 MHz comparison is against the same version, 0.1.12, on an earlier
  image, so the change is not the version step alone.
- **65536 bytes at a 25 MHz link** took 28.5, 31.6, 37.7 and 48.5 ms an
  exchange at 480, 240, 120 and 64 MHz, where 32768 bytes took 13.4 ms at
  all four: the cost that grows as the core slows is at the two-slot
  length, as the entry on back pressure at 32768 against 65536 bytes
  found at 32 MHz.

## 2026-12-07 - the application-processor restart on a rise to 65536 bytes: not reproduced in 142 rises

The restart recorded in "why every return strands once" happened once, on
a rise from 32768 straight to 65536 bytes at a 6.3 MHz link, and left
nothing: the archived console ended at `x8h7: exchange_bytes now 65536`,
and the persistent store cannot record a panic.

### A log that survives a reset

`tools/x8-precrash` copies `/dev/kmsg`, and a line of link counters, load
and available memory every half second, to `/data/precrash/` on partition
4, each write synchronous (`dd oflag=dsync`). What reaches it before a
reset is on the partition afterwards; what a panic prints after the
scheduler stops is not. `panic_on_oops` was 0 during the runs, so an oops
would have been logged instead of rebooting, and set back to 1 after.

**Started from an SSH session it dies with the session**: the first log
stopped at the moment the run that started it exited. It now runs as a
transient unit, `x8-precrash.service`, which outlived the session that
started it and lasts until the next boot.

### The runs

Image `0958b788`, core 480 MHz, link 6.3 MHz. Each cycle: 32768, then
65536, then 256 bytes, each set through `establish` in
`tools/linktable.py` (both ends written in one process on the board),
then three `whoami` verbs, then the board's `boot_id` read.

| run | cycles | rises 32768 to 65536 | length changes with 3 of 3 verbs | restart |
|---:|---:|---:|---:|---|
| 1 | 21 | 21 | 63 of 63 | no |
| 2 | 21 | 21 | 63 of 63 | no |
| 3 | 100 | 100 | 300 of 300 | no |

`boot_id` was the same throughout and the uptime ran past 7 hours.
`/dev/kmsg` carried 0 messages at warning level or worse during run 3.

**Runs 1 and 2 stopped at cycle 21 on a fault in the test, not the
board.** Each `boot_id` check opened a new SSH connection and never closed
it; the board's `sshd.socket` takes 64, and its journal read `sshd.socket:
Too many incoming connections (64), dropping connection`. Run 3 reused one
connection.

Available memory fell about 7 MB a cycle during a run and was back to
1.66 GB within a minute of it ending, so it follows the sessions and
processes a run opens, not the length changes.

### What is left

Not reproduced, not explained. What differed the first time is not known:
that rise came at the end of a session of other work, and not every
condition of it was recorded. The logger stays on until the next boot, so
a recurrence before then leaves a record. It is not started at boot; that
would be a unit installed into both banks and an item in
`tools/x8state.py`, not yet done.

## 2026-12-08 - the pre-crash logger starts at boot in both banks

`tools/x8-precrash.service` runs `tools/x8-precrash --wait` after `/data`
mounts, and both are items in `tools/x8state.py` (`precrash`,
`precrashunit`), so a bank written from a fresh image gets them back. The
restart it is meant to catch is thought to have come from debugging rather
than from running; this is for a soak of a week or so.

**Installed in both banks, by hash.** p2, the running bank, through
`systemctl enable`. p3 mounted offline, the two files written and the
enable link made by hand; its `/etc/fstab` carries the `/data` line. p3
has not booted with them.

| file | sha256, first 16 |
|---|---|
| `/usr/local/sbin/x8-precrash` | `fe563c70712d4166` |
| `/etc/systemd/system/x8-precrash.service` | `0e291bda2179e91a` |

**Proved on p2 by a reboot**: a new `boot_id`, the unit active and
enabled, its record opened 7.7 s after boot, and the counters file
gaining 119 lines in 60 s, two a second.

### Two faults in the first two versions, both found on the board

- **11% of one core.** The first version built each counter line with
  `cat`, `cut` and `awk`, about ten processes a line, and used 5.1 s of
  processor time in its first 45 s. The shell's own `read` replaced them;
  only `sleep` is a process now, and the unit used 0.72 s in 60 s, 1.2%.
- **A counters file with only its header.** The second version put
  `</dev/null` on the `dd` that writes it, which replaced the pipe as its
  input: `dd` read end-of-file and exited at once. The loop kept running,
  because systemd services ignore the broken-pipe signal (`SIGPIPE`), so
  nothing reported it. The
  1.1% that version measured was a loop writing to nothing; the figure
  above is after the fix.

### What a soak records, and what it does not

Each boot leaves one pair of files in `/data/precrash/`, named for the
start time. The record of the boot before a restart ends where the
kernel's last message reached the partition. A panic's own report is
printed after the scheduler stops, so it is not in the record.

About 1.2 million synchronous writes a week, two a second. The eMMC's
rated endurance was not looked up.

## 2026-12-07 - driver 0024: the coprocessor-to-host direction holds every length

Coprocessor image `0958b788`, 480 MHz core, 12.5 MHz link clock. Driver
patch 0024 is the only change between the two runs below.

### Before: every length above the fallback reverted, and why

`tools/linkfill.py --ladder 256,512,1024,4096,16384,65536 --seconds 2 --fill
240` on driver 0023: 5 of 5 lengths above 256 reverted inside the window,
with 21120 to 489519 bytes lost a rung and 58 to 448 transmit underruns.

The `stats` verb read either side of one 1024 rung:

```
bad_hdr            34231 -> 40469     +6238 in about 6260 exchanges
bad_hdr_first      0x00000000
bad_hdr_last       0x00000000
idle_run_max       8
forgiven           256
```

**The controller sent an all-zero header on almost every exchange.** The
coprocessor raises its request line to stream, the controller clocks an
exchange with nothing queued, and its transmit buffer is still the zeros
the previous send wiped it to: size 0, check 0. An empty superframe is size
0, check `0x5555`, so each one fails `x8h7_parse_header` and advances
`x8h7x_note_invalid`. The settling window forgives the first 256, the next
eight arrive in a row, and the length reverts. This is the falsifier the
2026-12-06 entry set for this account, and it held: `bad_hdr` climbed at the
exchange rate and every captured header was zero.

### The fix

`kernel/x8h7/0024-send-an-empty-header-when-nothing-is-queued.patch`: the
send path stamps check `0x5555` on a size-0 header before the check field
is computed over it. `x8h7_pkt_enq` was the only place that wrote a header.
The driver's own receive path has refused size 0 with check 0 since 0014,
for the reason recorded there, so the two directions now follow one rule.

Built with `kernel/lmp_build.sh 3`, installed with
`kernel/deploy_x8h7_modules.py`; all nine modules on the board match the
build by digest, `x8h7_drv.ko` 50176 bytes `f3dcdd452d122a62`.

### After: same ladder, 5 s a rung

```
length  received  lost  reverts  bad_rx  udr  win_chk  win_bad
   256   4048006     0        0       0    0    16861        0
   512   2490240   240        0       0    0    10374        0
  1024   1415760     0        0       0    0     5897        0
  4096    393840     0        0       0    0     1639        0
 16384    101520     0        0       0    0      421        0
 65536     25920     0        0       0    0      106        0
bad_hdr 0 -> 0, idle_run_max 0
```

**No revert, no bad check, no underrun at any length.** The underruns and
the driver's check errors went with the reverts, so on this image they came
from the two ends changing length under a running stream rather than from
the transmit side failing to keep pace at a fixed length.

These runs used `linkfill.py`'s default `--cap` of 4 MiB, so each capture
ended at about 4.2 MB, before its 5 s window. The counts above are over
however long that took; they say nothing about rate.

### What the direction carries

**Corrected the same day.** This section first reported about 840 kB/s,
flat with length, and called the limit an unexplained per-byte cost. That
figure was the 4 MiB cap divided by 5 s, which is why it was flat. There is
no per-byte cost beyond the wire.

Re-measured with `--cap 0`: `linkfill.py --ladder <length> --fill
<length-8> --seconds 30 --cap 0`, with the driver's four interval timers
and the controller's own transfer and byte counters read twice inside the
window, 14 s apart, so every delta is traffic at one length:

| length | transfers | period us | `trx` us | `turn` us | `wake` us | `pre` us | in `trx` | payload kB/s |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 256 | 47380 | 295.5 | 258.2 | 16.0 | 16.6 | 4.5 | 87.4% | 839 |
| 4096 | 4589 | 3050.8 | 2936.4 | 56.8 | 18.4 | 39.4 | 96.2% | 1340 |
| 65536 | 297 | 47104.4 | 45764.8 | 748.6 | 20.6 | 615.9 | 97.2% | 1391 |

`trx` is the `spi_sync` call, `turn` the end of a transfer to the
coprocessor's next request interrupt, `wake` that interrupt to the threaded
handler, `pre` the handler to the next `spi_sync`. The four sum to the
period within 0.1% at every length, so nothing is spent outside them.
Payload kB/s is transfers times fill over the 14 s span, 1000 bytes to the
kB. One verb transfer at 256 fell inside the 4096 and 65536 spans; it moves
the means by under 0.1%. No check error, no flow pause, 0 bad.

**`trx` is a straight line: 80 us plus 0.697 us a byte.** It predicts
2935 us at 4096 against 2936 measured. 0.697 us a byte is 2.79 us a 32-bit
word, against 2.56 us for the bits themselves at 12.5 MHz: the same 2.798
us a word the 2026-12-07 one-burst-per-refill entry measured driving the
other direction, where about 7.6 us of idle per 32-word burst was put down
to the SDMA refill under the ERR009165 workaround. So the per-byte cost
is the controller's wire rate, the same in both directions, and at 65536
the link spends 97% of its time clocking.

Of the time outside `trx` at 65536, 412 us of `turn` (749 us) is the
coprocessor building the next 64 KB, by its own build counter; the other
337 us was not attributed here. **The entry below attributes it, and the
build turns out to be hidden rather than in series.** `pre` (616 us) grows with length from 4.5 us at
256 - about 9.3 ns a byte, consistent with the driver's software check
field and buffer wipe over the transfer, not separately timed.

The return path therefore carries **1.39 MB/s of payload at 65536 bytes**,
at a 12.5 MHz bit clock (11.5 Mbit/s effective, after the idle per burst)
and a 480 MHz coprocessor core. On wire bytes, 297 transfers of 65536 in
13.99 s is 1.391 MB/s against the 1.435 MB/s the `trx` slope allows: 96.9%.
The 8 bytes of header and check per exchange are under 0.02% of that gap.

**What would raise it.** The link clock is the main lever: the wire is 97%
of the period. Both gaps outside the wire run in series with the transfer
and neither is a fixed limit, but together they are worth at most 3%: the
coprocessor's build could overlap the previous transfer, if its transmit
ring has a free slot to build into, which was not checked; and the
driver's check field could use the core's CRC32 instructions, if their
polynomial and bit order match the coprocessor's peripheral, which was not
checked either, and the wipe could be dropped. Inside `trx`, the 7.6 us
idle per burst costs 8% of the wire time.

### Still open

- **One single-exchange loss** at 256 (244 bytes) and one at 512 (240
  bytes), each one break, across eight runs. Neither is explained, and 256
  is the fallback, which 0024 does not change. (2026-12-08: the 244-byte
  loss has the signature of a read thrown away by the capture tool's own
  timer. See "the small-length return loss was the capture tool, not the
  link". The 240-byte one is not a whole 512-byte exchange's payload unless
  that run's fill was 240, which this entry does not record, so it is not
  attributed.)
- **Installing the modules oopsed the kernel.** Immediately after the new
  driver logged `exchange_bytes now 256` on load, the pre-crash logger
  recorded `Unable to handle kernel paging request at virtual address
  ffffffc000f4fb98`, a level 3 translation fault, and the board restarted on
  the new modules. That address is in the module area, which fits a handler
  of the unloaded driver still registered, but the record ends before a
  backtrace, so that is not established. The 0023 install reset the board
  the same way, with no record.
- **`tools/linklen.py` still reads one direction**; the gap in
  `tools/linkgaps.py` stands.

## 2026-12-07 - the return path's `turn` at 65536 is the host's own work, not the coprocessor's

Same image, driver and link clock as the entry above. The question was the
337 us of the 749 us `turn` that the coprocessor's build did not cover.

### The coprocessor's side, read over the debug port

`tools/m7peek.py` read `isr_cycles`, `thread_cycles`, `build_cycles`,
`consume_cycles` and `thread_iters` 10 s apart inside a 30 s uncapped
65536-byte run, addresses from `nm` on the ELF whose binary hashes to
`0958b788`; the driver's timers were read either side in the same window.
Per pass, 480 MHz core:

```
completion interrupt     4.5 us
thread pass            449.3 us     build 416.6, consume 0.0, other 32.7
driver turn            753.3 us     wake 20.1, pre 618.0, trx 45648.5
```

The thread pass ends with `request_assert`, so the coprocessor raises its
request about 455 us after its own end of transfer. **About 300 us of
`turn` is not coprocessor work.**

### Why the host can hold the request

The request interrupt is registered `IRQF_TRIGGER_FALLING | IRQF_ONESHOT`,
so the line is masked from the hard handler until `x8h7_threaded_isr`
returns - and that handler runs all of `x8h7_pkt_send`: `pre`, the
transfer, and everything after `spi_sync`. A request edge arriving before
it returns is latched and reaches `x8h7_hard_isr` only at the unmask, which
is where `turn` ends. So `turn` is whichever finishes later: the
coprocessor's request, or the host's work after the transfer.

### The test that separates them

Predicted: at a 240 MHz core the coprocessor's pass doubles to about
900 us. If the 300 us is a fixed latency on the coprocessor or edge path,
`turn` becomes about 1200 us; if it is the host holding the edge, the
coprocessor now finishes last and `turn` follows it, about 900 us.

Commanded with `tools/x8link.py clk 240 --hold 120`, same run:

```
build, live clock        823.5 us     linkfill's bld us/x
turn                     861.5 us
pre                      619.8 us     unchanged: host work
trx                    45635.9 us     unchanged: the wire
```

**861 us: the fixed-latency account is falsified.** At 240 MHz `turn`
tracks the coprocessor; at 480 MHz it does not, and reads about 750 us
whatever the coprocessor does. The host's work after the transfer is
therefore about 750 us at 65536 bytes, and at 480 MHz it hides the
coprocessor's build completely.

The handler thread's own CPU time agrees: `/proc/<pid>/schedstat` for
`irq/47-x8h7` read 1509 us a transfer at both core clocks, of which `pre`
is 618, leaving about 890 us for the post-transfer work plus whatever
`spi_sync` spends on the CPU mapping 64 KB each way.

### What it changes

- **At 480 MHz, overlapping the coprocessor's build would recover
  nothing.** The previous entry named it as one of two gaps in series. It
  is not in series; the host is.
- **About 1.37 ms of every 47.1 ms exchange is host software**: 618 us
  before the transfer and about 750 after. What inside the 750 dominates -
  the software check over the received 64 KB, the superframe walk and the
  copy to the byte pipe, or the buffer wipe - is not separated. The kernel
  has no function tracer (`kernel/tracing/portenta-x8-tracing.cfg`), so
  that needs a timer in the driver.
- **`turn` is not a coprocessor latency** whenever the host's
  post-transfer work is the longer of the two. Read it beside the
  coprocessor's own thread time, never alone.

### One slip during the test

`x8link.py clk 480 --keep`, meant to end the trial early, kept the
**trial's** rate instead: `--keep` ignores the value and holds whatever the
running trial reached, so it canceled the return and left the core at
240 MHz. A bare `clk 480` restored it; `clk_hz 480000000`,
`clk_trial_armed 0`, and `whoami` answered afterwards.

## 2026-12-07 - driver 0025: the host's 1.37 ms is two software checksums

`kernel/x8h7/0025-time-the-send-paths-own-work-and-how-long-a-request-waits-on-it.patch`
splits the send path's own work into five timers and adds `t_held`, from
the threaded handler returning - which unmasks the request line - to the
next hard interrupt. Sums in nanoseconds beside counts, read like the
other `t_*` parameters. `x8h7_drv.ko` 55504 bytes `6e652a83a5c49e8f`; the
other eight modules are byte-identical to the 0024 set. No new compiler
warning: the three in `x8h7_drv.c` are the 8 KB stack buffer in the debug
packet dump and two pointer-to-`int` casts in the flow pin's probe, all
code 0025 does not touch.

The install restarted the board partway through, the third install to do
so. This time the pre-crash record ends at `x8h7_uart_remove` with no
fault line.

### Predicted, then measured

Same image, 12.5 MHz link, 65536 bytes, uncapped 30 s run, read 10 s apart
inside the window. Predicted at 480 MHz: the three timers after the
transfer sum to about 750 us, the transmit check is most of `pre`, and
`t_held` is a few microseconds. At 240 MHz: `t_held` about 110 us.

| per exchange, us | 480 MHz core | 240 MHz core |
|---|---:|---:|
| `t_txcrc` - outgoing check field | 612.6 | 614.9 |
| `t_flow` - flow-line wait | 1.8 | - |
| `pre`, which contains both | 616.3 | - |
| `t_rxcrc` - incoming check field | **620.4** | 616.9 |
| `t_parse` - header checks and superframe walk, hooks included | 105.8 | 105.4 |
| `t_wipe` - clearing both buffers | 14.4 | 14.5 |
| after the transfer, the three summed | 740.5 | 736.8 |
| `t_held` | **10.2** | **123.1** |
| `turn` | 755.4 | 864.0 |

All four predictions held. At 480 MHz `turn` is the 740.5 us of host work
plus 10.2 us held plus a few microseconds of handler exit; at 240 MHz the
host work is unchanged and `t_held` takes up the 123 us by which the
coprocessor now finishes later.

### Where the 1.37 ms goes

**1233 us of every 65536-byte exchange is the check field, computed in
software twice** - 613 us over the outgoing transfer, 620 over the
incoming one - about 9.4 ns a byte each way. Both run in series with the
wire: one before the transfer, one inside the window that holds the
coprocessor's next request. That is 2.6% of the 47.1 ms exchange. The
superframe walk, including the byte pipe's copy, is 106 us, and the wipe
is 14.

`x8h7_crc32_words` is one table lookup per byte with each word walked
backwards: CRC-32 polynomial `0x04C11DB7`, initial value `0xFFFFFFFF`,
most significant bit first, matching the coprocessor's peripheral. What
it would take to cut, none of it tried:

- a multi-byte-per-step software form of the same checksum, which changes
  only the host;
- the A53's CRC32 instructions, which compute the bit-reflected form, so
  either the data and result are bit-reversed around them or the
  coprocessor's peripheral is switched to reflected input and output -
  the second is a firmware change on both ends;
- or not checking the outgoing direction at all on a streaming exchange
  whose payload the host sent empty, which is a protocol decision.

**`t_held` is the direct reading the previous entry inferred.** Read it
beside `turn`: a small `t_held` means the coprocessor's request waited on
this side, and a large one means this side waited on the coprocessor.

## 2026-12-08 - driver 0026: the check field at eight bytes a step

`kernel/x8h7/0026-check-eight-bytes-a-step.patch` replaces the
byte-at-a-time `x8h7_crc32_words` with the eight-table form
(slicing-by-8): two words are XORed into the register and all eight bytes
are looked up at once, so the eight loads no longer wait on each other. The
algorithm is unchanged - CRC-32, polynomial `0x04C11DB7`, initial value
`0xFFFFFFFF`, most significant bit first - and only the host changes. A word
assembled as a little-endian value already holds its bytes in the order the
coprocessor's register consumes them, so the word reversal costs nothing.

8 KiB of tables, built at attach. The selftest now refuses the attach if
any of the 2048 entries differs from the bit-serial definition, or if the
eight-table walk differs from the byte-at-a-time walk at any word count
from 1 to 64; the odd counts take the four-table tail. The same comparison
was run first on the build workstation, over every entry and 0 to 1024 words of random
data. `x8h7_drv.ko` 57192 bytes `3be79a0509a1f237`; the other eight modules
are byte-identical to the 0025 set. No new compiler warning.

The install restarted the board partway through, the fourth install to do
so. The driver came back on the new hash with all nine modules loaded, so
the selftest passed.

### Predicted, then measured

Image `0958b788`, 480 MHz core, 12.5 MHz link, 65536 bytes, uncapped.
Predicted: each check field drops from about 615 us to between 100 and
250 us, and `t_held` grows, because the host would now finish its work
before the coprocessor finishes building the next frame (about 410 us).

| per exchange, us | 0025 | 0026 |
|---|---:|---:|
| `t_txcrc` - outgoing check field | 612.6 | **158.6** |
| `t_rxcrc` - incoming check field | 620.4 | **162.0** |
| `pre` | 616.3 | 162.5 |
| `t_parse` | 105.8 | 105.7 |
| `t_wipe` | 14.4 | 14.6 |
| after the transfer, the three summed | 740.5 | 282.3 |
| `t_held` | 10.2 | **125.5** |
| `turn` | 755.4 | 408.9 |
| coprocessor frame build | - | 409.5 |

Both predictions held. Each check field now takes about 2.4 ns a byte,
down from 9.4. 263 exchanges in the timed run and 445 in the throughput
run, 0 check errors.

### What it bought, and what now sets `turn`

20 s uncapped `linkfill` at 65536: 28262685 bytes received, 0 lost, 0
reverts. That is **1.41 MB/s** of payload, up from 1.39 MB/s, and the
exchange period falls from 47.1 to about 46.2 ms. The 911 us taken out of
the check fields does not all reach the period. `t_held` shows the host now
finishes first and waits about 125 us for the coprocessor, whose frame
build takes about 410 us an exchange. So `turn` is now set by the
coprocessor's build, not by the host. The transfer itself is 45.6 ms,
98.7% of the period.

## 2026-12-08 - driver 0027: reloading the bridge modules no longer restarts the board

Every reload of the nine bridge modules had restarted the board, including
every run of `kernel/deploy_x8h7_modules.py`. The fault first recorded on
2026-11-29 was in the remove paths. Unloading never faulted. What faulted
was the next insert, tripping over what the unloaded modules had left
behind.
`kernel/x8h7/0027-undo-at-remove-what-each-module-registered-at-probe.patch`
fixes it. Final set: `x8h7_drv.ko` `6125c39ea2d1e9f3`, `x8h7_h7.ko`
`ad17fe6ecf7465a7`. No new compiler warning; the three in `x8h7_drv.c` are
the known ones.

### Prediction, then the trace

Read from source first: the general-purpose input/output (GPIO) module adds
an interrupt domain at probe and never removes it, and the domain's `ops`
table lives in the module. `irq_domain_add` puts a new domain at the head
of the global list, and `spi_probe` calls `of_irq_get`, which walks that
list reading `ops->select`, before the driver's own probe runs. Predicted:
unloading all nine modules is clean, and the fault comes on the next
insert, in `irq_find_matching_fwspec`.

Run with `panic_on_oops` 0 so the trace could survive, and the kernel log
streamed off the board: nine `rmmod` returned 0, nothing for 15 s with no
module loaded, then 4.6 ms after `insmod` printed `exchange_bytes now 256`:

```
[ 5314.356983] Internal error: SP/PC alignment exception: 000000008a000000 [#1] PREEMPT SMP
[ 5314.357138] pc : 0x11000100000955
[ 5314.357147] lr : irq_find_matching_fwspec+0xe4/0x120
[ 5314.357277]  of_irq_get+0x88/0xe0
[ 5314.357287]  spi_probe+0x4c/0xf0
[ 5314.357359]  x8h7_driver_init+0x20/0x1000 [x8h7_drv]
```

The stale `ops` memory had already been reused, so the kernel jumped to a
garbage pointer instead of reading an unmapped page; the two reloads the
pre-crash record caught earlier the same day show the unmapped-page form,
`Unable to handle kernel paging request` at a module address, 4.5 to 5 ms
after the same line. The pre-crash logger kept the whole trace this time,
because the oops did not panic.

**Cost of the method:** the killed `insmod` died inside the lookup, which
holds the domain list's lock. A clean `systemctl reboot` then hung in
shutdown, and the board was off the network for about 98 minutes. The record
cannot say whether it restarted on its own or was power-cycled. After an
oops with `panic_on_oops` 0, restart with `echo b > /proc/sysrq-trigger`,
not a clean reboot.

### Five more faults, found one reload at a time

Each fix let the reload get further and show the next one.

| what was left behind | what it did on the next reload |
|---|---|
| the GPIO interrupt domain, and its mapped interrupts pointing at the module's `irq_chip` | the oops above, on every insert |
| `/sys/kernel/x8h7_firmware` from `x8h7_h7` | the new probe could not create it (`sysfs: cannot create duplicate filename`), and the deploy script's first read ran the old module's freed `show` function |
| the request line's trigger type: the device tree declares level-low (type 8), the driver requests falling-edge, and freeing the handler leaves the mapping retyped | `irq: type mismatch, failed to map hwirq-9`, so `spi->irq` was 0, the driver skipped the request without a word, and the link carried 2 exchanges and stopped |
| (first fix for that, disposing the mapping) | the next request failed outright: the line belongs to the i.MX GPIO controller's domain |
| a failed request in probe set an error and carried on, publishing `x8h7_spidev` and scheduling work, then freed it | `Unable to handle kernel NULL pointer dereference at 0x378` ten seconds later |

The trigger type is now saved at probe and restored at remove, and a failed
request ends the probe. The patch also closes the same class where no
reload has tripped it yet: the analog-to-digital converter (ADC), GPIO, pulse-width
modulation (PWM) and real-time clock (RTC) modules left their receive hooks
attached; the ADC left its industrial I/O device registered; GPIO left its
work queue; `x8h7_h7` left the debug hook; the universal asynchronous
receiver-transmitter (UART) module destroyed its
queue before the port that feeds it; and the bridge driver freed its state
before devres released the request interrupt. Hooks are now set under the
link lock, so a detached hook is not still running on another core.

### The reload, with the fixed set unloading

Booted into the 0027 set, then unloaded and reloaded all nine by hand:

```
26.55 rmmod x8h7_drv rc=0
26.65 insmod drv rc=0 irq_registered=1 trx_n=4
28.71 version: portenta-x8-m7 0.1.12 rc=0
x8h7-resync: link already up, firmware portenta-x8-m7 0.1.12; no reset needed
30.37 end trx_n=15 hard_n=8 crc=0/15 loaded=9
```

No oops, no type mismatch, no sysfs warning, the request interrupt
registered, and the coprocessor needed no reset. Then `tools/linklen.py`
on the reloaded driver: 256, 4096 and 65536 bytes all established, 0 of
17826, 1679 and 103 checks bad.

The clock read (`/sys/class/rtc/rtc1/time`) times out after the reload,
and it does at every clean boot too, 14 times per boot in each of the last
four records. That is this coprocessor image not answering the clock, not
the reload.

### What is still open

- `deploy_x8h7_modules.py` adds 2 check-field bytes to `--expect-bytes`.
  Since 0022 the check field is inside the exchange, so a correct driver
  now fails that test (`EXPECTED 258 BYTES PER TRANSFER, GOT 256`). Pass
  `--expect-bytes 0` until the script is corrected.
- `x8h7-resync` judges the link by reading `/sys/kernel/x8h7_firmware/version`.
  With a stale file left by an unfixed module it got an I/O error and
  reported the link silent whatever its state.
- The first install of 0027 over an older set still restarts the board,
  because the modules being unloaded are the old ones. From then on,
  reloads are clean.

## 2026-12-08 - image `938cba92`: the return-path generator copies its pattern instead of writing it

With driver 0026 the host finished its work first and waited for the
coprocessor: `t_held` 125 us at 65536 bytes, against a frame build of about
410 us. Sampling the coprocessor's program counter (`DWT_PCSR`,
`0xE000101C`, read with `tools/m7peek.py --samples` while `linkfill`
streamed; it does not halt the core) put about 70% of the build's samples
on the generator's byte loop in `x8h7_build_outgoing`, writing the counting
pattern into a scratch page one byte at a time, and about 20% on `memcpy`
copying that page into the slot. That is about 110 samples, so the shares
are rough.

The generator now copies from `g_fill_ring`, which holds the sequence 0 to
255 for one subframe past a full cycle and is filled once, so the run
starting at any value is a pointer into it. The bytes on the wire are
unchanged, and the counter advances only after a subframe is added.
`m7/src/main.c`; 63260 bytes of flash. `tools/linkcheck.py` passed before
the flash and `tools/linklen.py` passed 9 of 9 lengths after it.

### Predicted, then measured

Driver 0027 (`6125c39e`), which leaves the transfer, check and timing code as
0026 had it. The baseline was re-measured on 0027 before the flash. 480 MHz
core, 12.5 MHz link, 65536 bytes, uncapped. Predicted: the build drops to
120-150 us, `t_held` to a few microseconds, `turn` to about the host's 282
us, and throughput gains about 0.3%.

| per exchange | image `0958b788` | image `938cba92` |
|---|---:|---:|
| coprocessor frame build, us (`linkfill` `bld us/x`) | 411.8 | **189** (76 on the first run after reset) |
| `t_held`, us | 125.1 | **8.7 to 9.1** |
| `turn`, us | 408.4 | **292** |
| payload over 20 s, bytes | 28262685 | 28327957 |
| payload rate | 1.413 MB/s | **1.416 MB/s** |

The build came in faster than predicted on the first run, then settled
at 189 us on three later runs, and that is not explained. Both are below
the host's 282 us, so `t_held` is 9 us either way and `turn` is again the
host's own work plus handler exit. Throughput rose 0.23%. 0 bytes lost, 0
check errors, 0 reverts. The rest of the build is the copy into the slot,
which any real producer also pays.

## 2026-12-08 - the length gate drives both directions, and passes

`tools/linklen.py` had read only the driver's `crc_errors` and
`crc_checked` and driven only host-to-coprocessor traffic, so a pass said
nothing about the coprocessor's own receive checks or about the return
path. It now runs two legs at every length: the forward traffic as before,
and a 1 s return leg with the counting pattern filling every exchange
(`--cap 0`). Each leg fails if the coprocessor's `check_errors`,
`short_exchanges`, `spi_udr` or `size_reverts` move, read through the `wire`
verb either side. The return leg also fails on any byte the generator
produced and the host did not receive, on a break in the pattern, and on a
bad driver check inside the window. `length_gate.csv` gained a
`directions` column, and the sweep accepts only a pass naming both.

Firmware 0.1.12, image `938cba92`, driver 0027, 480 MHz core, 12.5 MHz
link:

```
length  forward: transfers  cp exchanges   return: bytes  drv checks  cp exchanges
   256              1444          1485            826342        3381          3396
   512               868           903           1050914        2099          2109
  1024               489           521           1214311        1198          1206
  2048               260           292           1310551         643           651
  4096               135           167           1368103         334           342
  8192                69           101           1402055         170           178
 16384                35            67           1435364          86            94
 32768                18            50           1468348          43            51
 65536                 9            41           1501164          21            29
```

Every cell clean: 0 bad driver checks, 0 bytes lost, and all four
coprocessor counters flat across both legs at every length. The about 43
coprocessor check errors a length recorded on 2026-12-05 are not present on
this image. `cp exchanges` exceeds the driver's count by 8 to 41 because
its bracket is the wider one - it spans the `wire` reads and the board
script's start - and that difference was not attributed further. The return-leg byte counts are over about 1 s each, not
a rate measurement.

## 2026-12-08 - the small-length return loss is in the release too: ten runs on each image

The question was whether the single lost exchange at 256 and 512 bytes is new
in 0.2.0, because three gate runs on 0.2.0 had each lost one and one earlier
run on 0.1.12 had lost none. Ten runs of `tools/linklen.py --sizes 256,512`
on each image, the coprocessor reset by its reset line before each run, 12.5
MHz link, 480 MHz core. Each run is a forward leg and a return leg per
length; the return leg is the coprocessor filling every exchange with the
counting pattern for about 1 s.

| Image | Runs with a loss | Return legs with a loss | Forward legs with a loss |
|---|---|---|---|
| 0.2.0, `dbca7886` | 3 of 10 | 3 of 20 (one at 256, two at 512) | 0 of 20 |
| 0.1.12 release, `938cba92` | 6 of 10 | 8 of 20 (four at 256, four at 512) | 0 of 20 |

Every loss was exactly one exchange of payload: 244 bytes at 256, 500 at 512.
No leg that lost data had a check error. So the loss is not a 0.2.0
regression: the release does it, and more often in this sample. The earlier
"0.1.12 lost none" was one run. The cause is not found; the next reading is
in the `return-edge-loss-small-lengths` entry of `tools/linkgaps.py`. (Found
later the same day: the loss was in the capture tool. See "the small-length
return loss was the capture tool, not the link" below.) Each run
is also a row in `docs/measured/length_gate.csv`, failures included.

Reverting the 0.1.12 trial afterwards marked `938cba92` as failed in
`m7load.py`'s record, so `stage` refuses it from now on. That record is how
the tool ends a trial, not a finding about the image.

## 2026-12-08 - pulse-width modulation: capture served, and the frequency holds across core clock changes

Image `acf36cde`, built from 0.2.0 with `m7/src/p_pwm.c` rewritten. Gate
passed, `tools/linklen.py` 9 of 9 lengths in both directions, confirmed.

**Wiring:** PWM3 (PB10, timer 2) to PWM5 (PD15, timer 4) through a series
resistor of about 1 kOhm. Each timer carries only that one output. The
resistor is needed: the host's module keeps one packet for all ten outputs,
so exporting PWM5 in sysfs enabled it with the 20 ms frame last sent for
PWM3. This run shows that directly: `pwm5` read `20000000 1` straight after
export, and `pwm_untaken` stayed 0. PD15 was then driving against PB10, and
the resistor held that to at most 3.3 mA.

**Method:** `pwmtest.py`, a bench script, set PWM3 to each of three signals
through `/sys/class/pwm/pwmchip0/pwm3` and read `pwm5/capture` three times at
each core clock. The core clock was moved with `x8link.py clk N --hold 120`
and brought back with `clk 480` between rungs. Every capture went through the
host's unmodified module.

**Prediction, stated before the run:** all 36 captures return the requested
period and high time exactly. Without re-timing, the 1 ms signal would read 2,
4 and 15 ms at 240, 120 and 32 MHz.

| PWM3 set to (period / high, ns) | Captures | Read back, at 480, 240, 120 and 32 MHz |
|---|---|---|
| 1,000,000 / 250,000 (1 kHz, 25%) | 12 | all 1000000 250000 |
| 100,000 / 70,000 (10 kHz, 70%) | 12 | all 100000 70000 |
| 20,000,000 / 1,500,000 (50 Hz servo frame) | 12 | all 20000000 1500000 |

Counters afterwards: `pwm_captures` 36, `pwm_capture_replied` 36,
`pwm_capture_restarts` 0, `pwm_capture_no_signal` 0,
`pwm_capture_clock_moved` 0, `pwm_retimed` 36 (two running timers × three
clocks × down and back up).

**What this does and does not show.** Capture and generation both convert
through `timer_hz()`, which reads the clock tree's registers. So exact
agreement shows that each output keeps the period it was asked for across
clock changes, relative to the timers' own clock. It does not check that
clock against an outside reference; nothing on this bench measures time
independently of the part.

**The image before it, `e726b49f`, measured wrong, and the wrong values
pointed at the fault.** In its 36 captures, 13 periods came back short,
and every one kept the true low time: period minus high time was exactly
750,000 ns in all five at 1 kHz, and 29,996 or 30,000 in all eight at 10 kHz. The second and third edges were right
and the first was late. That capture enabled the channel before connecting
the pin to the timer, and connecting a pin that was high registered as a
rising edge, wherever the signal was in its cycle. The 20 ms frame never
showed it, because its pin is low 92% of the time. Fixed by connecting the
pin first and by not timing any rising edge until a falling edge has gone by.

## 2026-12-08 - the first known voltage on an analog input: 1.000 V on A5

1.000 V applied to the pin the board labels A5. Eight reads of all eight
inputs through `/sys/bus/iio/devices/iio:device0/in_voltageN_raw`:

| Host input | Reads (counts of 65535) |
|---|---|
| 5 | 21014 to 21256, mean 21145 |
| 0-4, 6, 7 | 10148 to 13842, wandering: unconnected |

Host input 5 is A5 (PF7, converter 3, channel 3), the first check of the
number-to-pin mapping against a source. Against a 3.3 V reference, 21145
counts is 1.065 V. So either the reference is about 3.10 V (1.000 V × 65535
/ 21145), or the converter has a gain or offset error; one voltage cannot
separate them. The host module reports `in_voltage_scale` as 0.000976562,
which would make this reading 20.6 mV; that figure is the module's, not the
firmware's.

A first attempt the same session read 0 to 188 counts on input 5 with the
source connected, which is 0 to 9 mV at the pin. A retry read the figures
above. What changed at the bench between the two was not recorded here.

### The line: seven voltages from one source

Then a bench source-measure unit drove A5 against the board's ground, in
voltage mode with a 5 mA limit, stepped 0 to 3.0 V by 0.5 V. Each point is
the mean of 10 reads of `in_voltage5_raw`, each read bracketed by two
readings of the node from the source's own voltmeter, averaged. That
voltmeter is the reference here; its own accuracy is not checked by this.

| Set (V) | Node, measured (V) | A5 mean (counts) | sd | min | max | Residual from the fit |
|---|---|---|---|---|---|---|
| 0.000 | -0.000915 | 1.0 | 3.2 | 0 | 10 | +2.05 mV |
| 0.500 | 0.499406 | 10500.3 | 65.6 | 10409 | 10603 | -1.42 mV |
| 1.000 | 0.999340 | 21048.5 | 125.9 | 20880 | 21225 | -2.19 mV |
| 1.500 | 1.498905 | 31714.2 | 147.3 | 31501 | 31927 | +2.98 mV |
| 2.000 | 1.999568 | 42242.5 | 173.5 | 41971 | 42616 | +0.54 mV |
| 2.500 | 2.499854 | 52666.4 | 238.3 | 52330 | 53111 | -6.46 mV |
| 3.000 | 3.000001 | 63466.8 | 216.0 | 63131 | 63770 | +4.50 mV |

Least squares over the seven: **21131.6 counts per volt, offset -22.9 counts
(-1.08 mV)**, so 65535 counts is **3.1013 V**. The offset is within noise
and the converter is linear over the range: every residual is 1 to 2
standard errors of its own mean (sd / sqrt(10) is 20 to 75 counts). So the
reference is 3.10 V, or 3.3 V with a 6.4% gain error and no offset, which
reads the same; a meter on the reference pin would tell them apart.

The read noise grows with the voltage: 3 counts sd at 0 V, about 220 at
3 V. A noisy reference would do that, since every reading is a fraction of
it; that was not checked further. The 0 V point is clipped at 0 counts, so
its mean of 1.0 is not centered and its residual is not meaningful.

At 2.000 V the unconnected input 7, converted next after input 5 on the same
converter, rose from about 13,000 counts to 21,700-24,100. That is what the
sampling capacitor left charged by input 5 would do to an input with nothing
driving it. It describes a floating input, not a driven one, and was not
tested further.

## 2026-12-08 - A0 against the same source: one line for converters 1 and 3

The same sweep as A5 above, same source, same limits, same method: seven
set points 0 to 3.0 V, each the mean of 10 reads of `in_voltage0_raw`, with
the node measured by the source's own voltmeter before and after each read.

| Set (V) | Node, measured (V) | A0 mean (counts) | sd | min | max | Residual from the fit |
|---|---|---|---|---|---|---|
| 0.000 | -0.000901 | 56.0 | 155.9 | 0 | 496 | +3.18 mV |
| 0.500 | 0.499429 | 10514.6 | 52.9 | 10433 | 10590 | -2.71 mV |
| 1.000 | 0.999354 | 21112.7 | 168.6 | 20776 | 21312 | -1.60 mV |
| 1.500 | 1.498917 | 31643.7 | 145.4 | 31386 | 31798 | -3.31 mV |
| 2.000 | 1.999632 | 42475.8 | 119.6 | 42291 | 42715 | +8.07 mV |
| 2.500 | 2.499888 | 52773.5 | 239.4 | 52451 | 53103 | -5.35 mV |
| 3.000 | 3.000059 | 63503.1 | 356.2 | 62933 | 63916 | +1.72 mV |

Least squares over the seven: **21152.6 counts per volt, offset +7.7 counts
(+0.36 mV)**, so 65535 counts is **3.0982 V**. A5 gave 21131.6 counts per
volt and 3.1013 V: the two inputs, on different converters, agree to 0.10%,
which is inside the spread of either one's residuals. So the span is the
shared reference, about 3.10 V, and neither converter shows a gain error
of its own large enough to see here.

**Only input 0 followed the drive.** Over the sweep it rose 63,447 counts;
the other seven, unconnected, moved between -281 and +178. That checks the
host's number 0 against the pin labeled A0, the second of the eight checked.

The 0 V point read up to 496 counts with an sd of 156, against 10 and 3.2
on A5. It is clipped at 0, so its mean is not centered and its residual is
not meaningful; why A0 is noisier at 0 V was not looked into.

## 2026-12-08 - pins, the controller area network, the real-time clock and the serial port, end to end

Each test drives a peripheral through the host's own interfaces (sysfs,
SocketCAN, `/dev/rtc`, `/dev/ttyX0`) and reads the coprocessor's counters
(`x8link.py periph 3`) before and after. Firmware 0.2.0 throughout. The
serial runs were at the 256-byte fallback exchange and a 12.5 MHz link
clock.

### General-purpose input/output (GPIO): passes

PB10 (host GPIO 186) to PD15 (188), through the 1 kOhm resistor from the
pulse-width modulation test above, with both exported through the legacy
`/sys/class/gpio` interface.

| Test | Result |
|---|---|
| PB10 driven, PD15 read | 20 of 20 levels followed |
| PD15 driven, PB10 read | 20 of 20 levels followed |
| PB10 as input with `edge=both`, PD15 toggled, `poll()` on the value file | 20 of 20 edges raised an event; median 18.5 ms from the write that drove PD15 to `poll()` returning |
| PD15 as interrupt input | refused by the firmware: its external-interrupt line is the link's |

The 18.5 ms is from one write to another process seeing it, across two
sysfs writes, one exchange out and one exchange back. It is not an
interrupt latency, and how it divides between those steps was not measured.

### Controller area network (CAN): passes on `can1` with a second node

`can1` is the coprocessor's FDCAN2 (PB5, PB6), the controller wired to the
carrier's own transceiver and screw terminal. A sibling project on this bench
was the second node on that bus.

| Test at 500 kbit/s | Result |
|---|---|
| 20 frames sent with `cansend` | all 20 received by the other node; `can2_tx_done` 20, no error counters moved |
| A CANopen service data object (SDO) read of the identity object 0x1018, subindex 2 | the other node's reply received by `candump` on the board |

`can0` (FDCAN1, PD0 and PD1) has no transceiver on this carrier, so it has
no bus to be tested on. The bit rate is shown only by a second node agreeing
with it; nothing timed a bit on the wire.

### Real-time clock (RTC): rate not settled, alarm refused by the host

**Rate:** the clock read against the host's monotonic clock across 300 s:
299 s of clock against 299.0063 s, **-21 ppm**. Each read waits for the
clock's seconds edge, and one read takes 12.8 ms, so a 300 s run resolves
only **+/- 43 ppm**. The rate is unsettled; resolving 1 ppm needs a run of
about three and a half hours at this read time.

**Alarm:** `RTC_ALM_SET` returns `EINVAL` before the coprocessor is asked.
The host's `x8h7_rtc.c` has `read_alarm`, `set_alarm` and
`alarm_irq_enable` inside `#if 0`, so the device registers no alarm
operations. The coprocessor serves the alarm opcodes; the host never sends
them.

### Serial port `/dev/ttyX0`: 87 bytes per second, then the line rate

USART2 (PD5 transmit, PD6 receive) with transmit jumpered to receive on the
carrier's breakout. Each run writes a counting pattern and compares what
comes back byte for byte, in place.

**First result: every byte arrived, at 87 bytes per second at any baud
rate.** 600 bytes at 115200 took 6.9 s. The exchanges carried about 15 bytes
each and the host's own timers put the time in parsing each received
exchange: **179 ms each**, against 0.29 ms for the transfer.

**The cause was the kernel console.** The bridge modules are built with
`DEBUG` so the driver's packet dump can be compiled in, and that turned
every `DBG_PRINT` in the serial module into a `printk`. Several run per
received packet. The console is the 115200 baud serial port, written
synchronously, and the board boots at console log level 7, so every one of
them was printed before the parse could continue. With the log level at 4
for one run:

| | Log level 7 | Log level 4 |
|---|---|---|
| Parse time per exchange | 179 ms | 73 us |
| 600 bytes at 115200, 200-byte writes | 87 bytes/s | 10,107 bytes/s |
| 20,000 bytes at 115200, 200-byte writes | - | 10,275 bytes/s, all intact |
| 20,000 bytes at 921600, 200-byte writes | - | 29,304 bytes/s, all intact |

**Driver 0028** compiles `DBG_PRINT` out of the serial module (`DBG_ERROR`
stays) and fixes a loss found on the way: the module sized each transmit
record to the 1020-byte record limit, and at the 256-byte fallback exchange
the enqueue refuses any record over 239 bytes with `-ENOMEM`, after its
characters had left the transmit buffer. Chunks are now sized by
`x8h7_pkt_room()`, a new export from the driver giving the largest record
the exchange in force can carry. With the console back at level 7:

| Write | Result |
|---|---|
| 20,000 bytes at 921600, 200-byte writes | 43,076 bytes/s, all intact |
| 20,000 bytes at 115200, one write | 4,628 received, 4,226 in place before the first mismatch |
| 50,000 bytes at 921600, one write | 11,425 received, 5,020 in place |

No refusals at the host and no trace lines in the kernel log. The single
writes lost data on the coprocessor instead: `uart_tx_dropped_bytes` rose
by 53,947. The host now sent faster than the line drains, and the
coprocessor's 4096-byte transmit ring overflowed.

**Driver 0029 and the coprocessor's status message add back pressure.** The
coprocessor sends status opcode 0x02 with its ring's size and two counts
from boot, bytes accepted from the host and bytes taken out of the ring, at
boot, at each configure, at every 1024 bytes taken and when the ring runs
empty. The host sends only while what it has sent, less what was taken, is
under the ring's size, and leaves the rest in its transmit buffer until the
next status, with no timeout. Image `2f801a6e` (gate passed, confirmed,
linkcheck 87 checks), console at level 7:

| Write | Result |
|---|---|
| 20,000 bytes at 115200, one write | **20,000 of 20,000** in place, 11,521 bytes/s (the line carries 11,520) |
| 50,000 bytes at 921600, one write | **50,000 of 50,000** in place, 73,709 bytes/s, 80% of the line |
| 20,000 bytes at 921600, 200-byte writes | 20,000 of 20,000, 43,050 bytes/s |

Coprocessor counters across the three: `uart_tx_accepted_bytes`,
`uart_tx_taken_bytes`, `uart_tx_bytes` and `uart_rx_bytes` all 90,000;
`uart_tx_dropped_bytes` 0; `uart_status_sent` 1 to 194; `uart_status_refused`
0. Nothing from the serial module in the kernel log after the reload.

At 921600 the single write reaches 80% of the line and the 200-byte writes
47%. What limits them is not measured. One candidate: the receive
interrupt fires per byte with the first-in first-out buffer off and wakes
the peripheral thread each time, so a reply to the host can carry as little
as one byte. Hardware flow control was not exercised.

## 2026-12-08 - driver 0030: the clock alarm reaches Linux

Before it, `RTC_ALM_SET` on `/dev/rtc1` returned `EINVAL` and the
coprocessor's `rtc_alarms` never moved: the host's `x8h7_rtc.c` compiled
`read_alarm`, `set_alarm` and `alarm_irq_enable` but left them out of its
operations table under `#if 0`. The coprocessor already served all four
alarm opcodes.

Driver 0030 puts them in the table and changes three things so they work:
`set_alarm` turns the coprocessor's alarm interrupt on when the alarm is
enabled, because the clock core arms through `set_alarm` alone and calls
`alarm_irq_enable` only to turn it off; it refuses an alarm more than 28
days ahead with `ERANGE`, because the coprocessor's alarm compares second,
minute, hour and day of the month only; and the receive hook is attached
before the device registers, because registering now reads the alarm.

**Prediction, stated before the run:** an alarm 20 s ahead reads back as
set, fires near 20 s, and `rtc_alarms` rises by one per alarm.

Method: a bench script on the board reads the time with `RTC_RD_TIME`, sets
an alarm N seconds ahead with `RTC_ALM_SET`, reads it back with
`RTC_ALM_READ`, turns it on with `RTC_AIE_ON` and times `poll()` on the
device with the monotonic clock. Coprocessor firmware image `2f801a6e`.

| Alarm | Result |
|---|---|
| 20 s ahead | read back equal; fired after 19.71 s, event word 0x1a0 |
| 5 s ahead | read back equal; fired after 4.73 s |
| 27.9 days ahead, `RTC_WKALM_SET` enabled | accepted |
| 28.1 days and 40 days ahead | refused, `ERANGE` |
| 3 s ahead, after the refusals | read back equal; fired after 2.18 s |

`rtc_alarms` went 0 to 3, one per alarm that fired. Every alarm fired early
by less than a second: it is set in whole seconds from a read taken partway
through one. The event word is a count of one (0x100) with `RTC_IRQF` and
`RTC_AF` (0x80, 0x20). No timeouts, discarded replies or faults in the
kernel log after the reload, and the board stayed up through it.

Not shown: `/sys/class/rtc/rtc1/wakealarm` does not appear, because the
clock core shows it only for a device marked able to wake the system, and
waking the application processor from suspend with this alarm has not been
tried. The clock module still prints a trace line to the console for each
operation, about six per alarm.

## 2026-12-08 - release 0.2.1, flashed on both cores

Both cores' `FW_VERSION` moved from 0.2.0 to 0.2.1, the number chosen by
the project's owner; `m7/src/main.c` records what it carries. Built from
fresh build directories with `SOURCE_DATE_EPOCH=1796792703`, twice, with
identical results both times:

| Core | Image bytes | SHA-256 of `zephyr.bin` | Build warnings |
|---|---|---|---|
| M7 | 100228 | `d893e87a4368f85e25022e59008e3abef4019d09fce663c7538dce720480034d` | 0 |
| M4 | 26940 | `b3b4a85971751e0cc4337b62a71e6d2783744678e9607ebf0e25431bf56b6eea` | 4, the linker's orphan-section notes for `.itcm` and `.dtcm_data` |

Both signed and verified `VERDICT valid` against `tools/update_pubkey.h`.
The M7 image was staged, flashed (`Verified OK`), gated and confirmed; the
M4 was programmed from the same build's ELF with the vendor's OpenOCD
script (`Verified OK`). `whoami` answers `portenta-x8-m7 fw 0.2.1` and
`m4whoami` `portenta-x8-m4 fw 0.2.1`.

**linkcheck** 87 checks passed before the flash and after it. **linklen**
passed 9 of 9 lengths, 256 to 65536 bytes, in both directions, recorded in
`docs/measured/length_gate.csv`, where the image appears by the last 16
digits of its hash, `538dce720480034d`; the return
leg carried 1.567 MB/s at 65536.

The M7 image differs from `2f801a6e`, on which the serial and alarm figures
above were taken, in 8 bytes (`cmp -l`): the version string's last digit in
its two copies, and six bytes of the build stamp. Repeated on 0.2.1 itself:
a single 20,000-byte write at 115200 came back whole at 11,521 bytes/s, a
50,000-byte write at 921600 whole at 73,778 bytes/s, and an alarm 5 s ahead
fired after 4.48 s.

## 2026-12-08 - the small-length return loss was the capture tool, not the link

The single lost exchange at 256 and 512 bytes, recorded above on 0.1.12,
0.2.0 and 0.2.1, was lost on the host, inside the board half of
`tools/linkfill.py`, after the driver had delivered it. The link carried
every byte.

**Mechanism.** `tools/linkfill_board.py` ended its capture window with a
`SIGALRM` timer set to the time left, and the timer's handler raised an
exception. If the signal arrived after `os.read` had returned bytes and
before Python stored them, the exception unwound past the result: the bytes
were already out of the driver's queue and were never counted. At 256
bytes the reader is woken about 3,600 times a second and every read returns
one exchange's payload, so whatever the timer threw away was exactly one
exchange of it: 244 bytes, or 500 at 512. No check field covers the step
from the driver's queue into Python, so nothing at either end recorded an
error.

**How it was shown.** Firmware 0.2.1 (`d893e87a`), 480 MHz core, 12.5 MHz
link, 4 s windows with the coprocessor filling every exchange. A copy of the
board script read into a buffer pre-filled with a sentinel byte, `0xEE`,
through `os.readv`, so a read the exception discarded leaves its bytes in
the buffer to be counted.

| Window ended by | Length | Captures | With a loss | Discarded read found |
|---|---|---|---|---|
| the timer | 256 | 15 | 3, each 244 bytes | in exactly those 3, 244 bytes each |
| the timer | 512 | 10 | 1, 500 bytes | in that one, 500 bytes |
| the clock, checked after each read | 256 | 20 | 0 | - |
| the clock, checked after each read | 512 | 20 | 0 | - |

A first timer-ended batch of 10 at 512 also lost in 3; its per-capture
lines were not kept, so it is not in the table. Every discarded read held
one byte fewer than its length that differed from the sentinel. That is
the counting pattern passing through `0xEE` once in every 256 bytes, not a
short read. The coprocessor's `fill_total` was read over the debug port at
`0x24060ce0` and matched the verb's report, `40361680`, so the generator's
count was never in question.

**The fix**, in `tools/linkfill_board.py`: the window now ends by checking
the clock after each read. The timer is only a watchdog on a read that has
blocked: the quiet period where one is asked for, 1 s otherwise. A watchdog
can still fire as a record arrives after a silence, so every read goes
through the sentinel buffer. The board script reports each discarded read,
and `tools/linkfill.py` refuses such a capture rather than scoring it. A
board script that does not report the count is refused too. The length
gate and the ladder both fail closed on that refusal.

**With the fix:** 20 captures at 512 and 20 at 256 through
`tools/linkfill.py` itself, 0 bytes lost and 0 discarded reads in all 40.
`tools/linklen.py` then passed 9 of 9 lengths in both directions, every
return leg 0 lost with 0 bad checks at either end.

**What this changes in the record above.** The losses at 256 and 512 in the
ten-run tables for 0.2.0 and 0.1.12, and the 0.2.1 release notes' known
defect, were all taken with this read loop, which was unchanged from
2026-12-05 until this fix. They carry the same signature: one exchange's
payload, no check error. They were not instrumented one by one, so they are
attributed to the tool by that signature and not by a discarded read seen
in each. Those rows stay as measured, because they are what the gate
reported. `tools/adcstream_board.py` ends its window the same way
and has not been changed or retested.
