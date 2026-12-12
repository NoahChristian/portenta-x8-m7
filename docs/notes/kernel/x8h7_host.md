# kernel/x8h7_host — the host's bridge modules

The reasoning behind `kernel/x8h7_host/`, cited from its comments. These nine
modules are this project's own code under the MIT license, written to replace
Arduino's GPL modules of the same names; `docs/HOST_DRIVER_REWRITE.md` is the
scope, and `docs/PROVENANCE.md` records what was read to write them.

The behavior is the patched driver's, as `kernel/x8h7/` left it after 30
patches: the same wire, the same fallback state, the same module parameters
and device nodes. The code is new. Where a module differs from what it
replaces, the section below says so.

## The link module's interface

`x8h7_core.h` is the whole of what the peripheral modules see. The vendor's
interface exported the packet type with a data array sized by a constant,
plus three send functions whose names said little about which one ran an
exchange. This one says it in the name: `x8h7_queue` packs, `x8h7_flush`
clocks, `x8h7_send` does both.

**Receivers run under the link lock.** They are called from inside an
exchange, which holds the mutex, so a receiver that sent would deadlock. The
rule is the vendor's too; what is new is `x8h7_reply`, so that every module
waiting for an answer uses one mechanism rather than a counter and a wait
queue each. A call arms the reply with the opcode it awaits **before** the
request goes out, and only a subframe carrying that opcode completes it. An
unsolicited subframe on the same peripheral is therefore never returned as the
answer, which is the fault patch 0002 fixed in each of the old modules
separately.

## The link module

One exchange, in order: write the header (an empty superframe is size 0 with
check `0x5555`, never all zeros — patch 0024), write the check word into the
last word of the transfer, wait on the flow line, clock the transfer, verify
the check word, validate the header, hand out the subframes, wipe both buffers
over the longer of this exchange and the next.

Kept from the patch series, as behavior:

- the fallback is one state, 256 bytes at 12.5 MHz, and it is the boot state
  (0021); eight consecutive exchanges carrying nothing valid return both the
  length and the clock to it (0014, 0021);
- `exchange_bytes` is refused, never clamped, unless it is a multiple of 128
  between 256 and 65536 that the controller can move in one transfer (0014,
  0022);
- the check word is CRC-32/MPEG-2 over each 32-bit word most significant byte
  first, computed eight bytes a step, and the probe refuses to attach unless
  every table entry matches the bit-serial definition (0009, 0012, 0022, 0026);
- the protocol channel `0x0B`, its counters and `proto_request` (0018);
- the request interrupt's trigger type is restored at remove, or the next load
  has no request interrupt (measured 2026-12-08).

Different from the patched driver:

- a subframe that runs past its superframe ends the walk and is counted in
  `rx_malformed`. The old walk subtracted from a 16-bit remainder and could
  wrap past zero and read the stale tail of the buffer;
- new read-only counters: `rx_bad_header`, `rx_oversize`, `rx_malformed`,
  `rx_sub_dropped`, `tx_dropped`. The old driver kept the first two on the
  device where nothing could read them;
- the packet dump is always compiled in, and prints a bounded summary;
- the debug tap hands over the whole superframe, header included.

## The timing counters

Each pair is a sum in nanoseconds and a count; read both before and after a
run of known length and divide. No printing and no reset, because a print in
this path costs more than the interval it measures (patch 0007, extended by
0025).

| Counter | From | To |
|---|---|---|
| `t_trx` | the transfer starting | it returning |
| `t_turn` | a transfer ending | the next request interrupt |
| `t_wake` | the request interrupt | its thread running |
| `t_pre` | the thread running | its transfer starting |
| `t_held` | the thread returning, which unmasks the line | the next request interrupt |
| `t_txcrc`, `t_rxcrc` | computing the outgoing and checking the incoming word | |
| `t_flow` | the wait on the flow line | |
| `t_parse` | header checks and every receiver it calls | |
| `t_wipe` | clearing both buffers | |

## Back pressure has no deadline

The flow line says "not now" and nothing more. A wait that gave up and
transferred anyway would overwrite an exchange the coprocessor had not
collected, so there is no bound. Liveness rests on the coprocessor's reset,
which the application processor owns and which releases the line. The wait is
woken by the line's rising edge (patch 0023); its 100 ms timeout is a re-check
of the level, not a limit, and a pause that the re-check ended rather than an
edge is counted in `flow_recheck`.

**Not adopted: a limit on the flow-line wait.** A code review on 2026-12-11
suggested giving up after a while and returning `-EBUSY`. That conflicts with
the intrinsic design that back pressure has no deadline, so none was added.
What it costs is recorded instead: a coprocessor that hangs holding the line
freezes every bridged driver, each waiting on the link lock or inside this
wait in uninterruptible sleep, so the kernel logs hung-task warnings after
120 s and `rmmod` hangs until the line is released. A watchdog on the
coprocessor covers that case without a deadline: it resets the coprocessor,
and the reset releases the line. Reviewed and adjudicated.

**What the watchdog covers, exactly.** A watched thread that stops: proved
on both on 2026-12-11 (`docs/notes/m7/wdog.md`). It does not cover a thread
that keeps running and leaves the line held by mistake. A second review on
2026-12-11 suggested withholding the feed when the line has been held for
more than a few seconds outside a commanded hold. **Not adopted**, for the
same reason as the limit above, applied at the other end: the handoff holds
the line legitimately for as long as the coprocessor's consumer cannot take
more, and a serial peer holding its own flow control keeps that consumer
waiting for as long as it likes. A watchdog that fired on a held line would
reset a coprocessor that is doing its job. Telling that hold apart from a
held line nobody will ever release needs knowledge of why the consumer is
waiting, which nothing in the transport has.

## A late reply

A request and its reply are matched by opcode alone (`x8h7_call`). A call
that times out disarms, so a reply arriving while nothing is armed is
refused. But a reply arriving after the next call with the same opcode has
armed is taken as that call's answer. Found by the same review.

- **The ADC is the exposed module.** Its opcode names the input, so the
  risk is a later read of the same input. Its wait was 100 ms while every
  other module waits 1500 ms, and during a stream the flow wait plus one
  65536-byte exchange (about 21 ms) spends part of that before the request
  is even sent. Raised to 1500 ms on 2026-12-11. The cost: a read while the
  dual-converter stream holds both converters, which the coprocessor never
  answers, now fails after 1.5 s instead of 0.1 s.
- **The GPIO read** checks the line number in its reply, which protects a
  read of a different line and not a repeat of the same one.
- **The fix is the reply tag**, built 2026-12-11: a one-byte subframe before
  the request, copied by the coprocessor onto the reply, so a reply names the
  request it answers and a late one is refused and counted in
  `rx_stale_replies`. The host tags only when the coprocessor's package says
  `reply_tag 1`, so it changes nothing against older firmware or for the
  vendor's driver. The rules are in `docs/PROTOCOL.md`, "The reply tag".
- **The tag travels beside the subframe, not in it.** `struct x8h7_subframe`
  is also the identity device's user-space packet, pinned by a
  `BUILD_BUG_ON`, so a field added to it changes that ABI. The walk sets
  `x8h7_rx_cur_tag` around each receiver call instead, and
  `x8h7_reply_offer` reads it there; every receiver offers synchronously.

A host-only discard of "the next matching reply after a timeout" was
considered and rejected: when the late reply never comes, it discards the
next real reply instead, that call times out too, and every call after it
stays one reply out of step.

## The byte pipe

`/dev/x8h7_ui`. A write of up to 65532 bytes is cut into subframes of at most
1020 and packed as many to an exchange as fit, flushing when one is full
(patch 0016). Received data goes into a queue of `ui_rx_depth` of the largest
exchanges, rounded up to a power of two (0020); what does not fit is counted
in `ui_rx_dropped` (0017), because the receiver runs inside the exchange and
cannot wait for a reader.

New here: `poll()` and `O_NONBLOCK`, and a lock that keeps two writers'
chunks from interleaving.

**A subframe that does not fit is dropped whole**, since 2026-12-11. Until
then `kfifo_in` kept whatever part of it fit. A reader splits the pipe at
the far end's subframe boundaries and takes a stream chunk's length from its
header, so a chunk missing its tail sent `tools/adcdual.py` past the cut and
into the next chunk's header and samples. It read the result as a chunk with
a plausible index. Dropped whole, the loss is an index gap the reader's
continuity check counts. `ui_rx_dropped` still counts bytes, and
`ui_rx_dropped_subframes` counts the subframes. `tools/board/linkfill_board.py`
reads both after the drain and after the tail, and `tools/adcdual.py` fails
a point on any increase, or when it cannot read them. At the default depth
the queue holds 262144 bytes, about 0.1 s of the dual-converter stream at
2.46 MB/s.

**A write returns the bytes that went out**, since the same date. A write
longer than one exchange is sent in several. If a later one failed, the
write returned the error, and a caller that retried sent the earlier
exchanges again. It now returns the count from the exchanges that completed
whenever there is one, and the error only when none did. What is still
queued after a refused chunk is flushed before the write returns, so none of
it goes out in an exchange that a later caller starts. The count is exact
only for this module's own flushes. Another module can send between this
module's queue and flush calls and take the queued chunks out in its own
exchange. A failure of that exchange discards them while this write still
counts them as sent.

**One reader at a time**, since 2026-12-11. The pipe has one receive queue
and a read takes bytes off it, so with two processes holding it open each
read whatever reply arrived next, its own or the other's. The relay opens
the pipe for one request at a time while a capture holds it for minutes,
and the relay could take stream chunks the capture then counted as lost. A
second open for reading (`O_RDONLY` or `O_RDWR`) now fails with `-EBUSY` and
is counted in `ui_open_refused`. The verb frames carry a sequence byte the
host matches replies on, but matching rejects a stolen reply after the bytes
are already gone, so it cannot stand in for this.

Opens for writing only are not limited. A write takes nothing off the queue,
and the write lock keeps each write's chunks together. The first version
refused every second open, and `tools/linklen.py` failed at every length:
`drive` in `tools/board/linktable_board.py` writes from its own write-only
descriptor while the same process's reader holds the pipe.

**The queue outlives an unbind**, since the same date. Unbinding the driver
through sysfs runs remove while a file can still be open, and an open file
holds the module but not the platform device. Remove freed the queue and
cleared the pointer to it while a reader could be waiting on that queue or
copying out of it, which is a use after free. The device's state is now
static, the life of the module, and remove frees the queue only when no file
is open; otherwise the last release frees it. A reader waiting on an empty
queue is woken and gets `-ENODEV`, `poll` reports `EPOLLHUP`, and a write
gets `-ENODEV`. Binding again while any old file is still open is refused
with `-EBUSY`, so no such file ever sees a second device's queue.

## The identity module

`/sys/kernel/x8h7_firmware/version` and `chip_uid`, and `/dev/x8h7_h7` with
the vendor's ioctl numbers. The version string is returned exactly as the
firmware sends it, because the vendor's flashing script compares it. Both
requests use `x8h7_call`, so a stale reply is never read as the answer
(patch 0002), and a request that is not answered within 1.5 s fails.

## The ADC module

`x8h7_adc` presents the coprocessor's eight analog inputs, peripheral `0x01`,
as an industrial input/output (IIO) device: `in_voltage0_raw` to
`in_voltage7_raw` and one shared `in_voltage_scale`. Input n is the board's
pin An.

The wire is the coprocessor's handler, `m7/src/p_adc.c`: a request with
opcode n + 1 and no payload, answered with the same opcode carrying one
16-bit little-endian count. The coprocessor sends no reply when it cannot
convert, for example while the dual-converter stream holds both converters,
so a missing reply is the normal failure and the read returns `-ETIMEDOUT`
after 1500 ms, never a number (patch 0006: the old module once reported a
timed-out read as a reading of -110). The analog stream travels on the byte
pipe, so nothing unsolicited arrives on `0x01`.

Removal is devres unwinding in reverse: the IIO device is unregistered before
the receiver detaches (patch 0027).

**`in_voltage_scale` is 3100/65535 millivolts per count (0.047303).** The
replaced module reported 2^-10, which called 1.000 V on A5 about 20.6 mV.
The value is the measured span: sweeps of A5 and A0 from 0 to 3.0 V on
2026-12-08 fit 21131.6 and 21152.6 counts per volt, 3.10 V full scale on
both converters measured (`docs/MEASURED.md`). Converter 2 is not yet
measured. A program that multiplied by the old scale now reads millivolts
that are right.

## The PWM module

`x8h7_pwm` registers one PWM chip of ten outputs. The wire is the
coprocessor's (`docs/notes/m7/p_pwm.md`): a setting is opcode = output with 8
bytes - word 0 bit 0 enable, bit 1 inverted polarity, bits 31..2 duty in
nanoseconds; word 1 the period in nanoseconds - and gets no reply. A capture
is opcode `0x60 | output`.

**Each output keeps its own setting.** The vendor module kept one packet for
all ten, so exporting an output enabled it with whatever another output was
last given; a bench run once needed a resistor between two pins because of
it. Here exporting sends nothing, `apply` sends exactly the state asked for,
and `get_state` returns what was last sent for that output.

**Two behaviors differ from the replaced module, deliberately:**

- exporting an output no longer turns it on; write `enable`;
- polarity is sent. The vendor's `apply` sent only duty and period, so a
  polarity written through sysfs was ignored. The firmware reads bit 1 as
  inverted; that is from its source, not yet measured.

**What is reported is what was sent.** The request is clamped to the wire's
fields - the period to 32 bits, the duty to 30 bits and to the period - and
stored only after the send succeeds. The coprocessor rounds to its timers and
has no read-back, so what the timer achieved is not reported.

**Release turns an output off**, as before, so unexport and removal leave
nothing driving. **A capture is a reading or an error**: the coprocessor gives
up at 900 ms and sends nothing, so the host's 1000 ms wait reports
`-ETIMEDOUT` (patch 0006).

## The RTC module

`x8h7_rtc` registers one Linux real-time clock (RTC) device, `rtc1`, and moves
a 7-byte date to and from the coprocessor: second, minute, hour, day of month,
month 0..11, years since 2000, weekday 1 (Monday) .. 7 (Sunday). The
coprocessor answers the date and alarm reads (`0x02`, `0x12`) and never the
writes (`0x01`, `0x11`, `0x13`); it sends `0x14` by itself when the alarm
fires.

**A failed read is an error, never a time** (patches 0004, 0006). A timeout,
a reply that is not 7 bytes, or a date that fails validation is returned as
an error and the caller's time is left alone. The coprocessor sends no reply
while its crystal is still starting, so that case is a timeout after 1.5 s.

**A successful set is not proof the clock took it.** The coprocessor never
confirms a write and drops one it cannot apply, as it always has.

**The weekday is computed from the date** on every write, and converted
between Linux's 0 (Sunday) and the chip's 7.

**The range is 2000-01-01 to 2099-12-31, and declaring it is new.** The
coprocessor drops a date outside it with no reply, so the clock core is the
only place a caller can be told; the replaced module declared no range and
the write vanished.

**The alarm** (patch 0030): `set_alarm` refuses an alarm more than 28 days
ahead with `-ERANGE`, because the coprocessor matches second, minute, hour and
day of month only and a later alarm could fire a month early. It turns the
interrupt off, writes the alarm, and turns the interrupt on if asked.

**The receiver never sends.** On `0x14` it calls `rtc_update_irq`, which only
schedules the clock core's work. The receiver is attached before the device
registers, because registering reads the alarm; teardown is devres in reverse
(patch 0027).

## The GPIO module

`x8h7_gpio` presents the coprocessor's 34 lines, peripheral `0x07`, as one
general-purpose input/output (GPIO) chip at the device tree's `base` (160),
with an interrupt controller. The wire is `m7/src/p_gpio.c`: mode `0x10`, edge
`0x11`, level `0x20`, read `0x30`, arm `0x40`, event `0x50`.

**Only a read is answered** (patch 0004). It goes through `x8h7_call` under
the module's lock, and a level is returned only from a two-byte `0x30` reply
naming the same line. A short, mismatched or missing reply is `-EIO` or
`-ETIMEDOUT`, never a remembered bit. Writes and direction changes get no
reply.

**Direction and drive are remembered here**, because the coprocessor cannot
be asked. A line never set reports input.

**Interrupts use a slow-bus interrupt chip.** Mask, unmask and set-type only
record what is wanted; the bus unlock sends the edge first and then the
enable, since the coprocessor arms with the edge it holds at that moment. A
send that fails stays pending and is retried at the next unlock. Level
triggers are refused: the coprocessor reports changes only. An event arrives
unasked inside the exchange, where a receiver may not send or sleep, so it
sets a bit per line and queues a work item that calls `handle_nested_irq`.
Edges on one line before the work runs collapse into one; `gpio_events` and
`gpio_events_dropped` count them.

**Different from the replaced module:**

- **line 28 (PD15) refuses an interrupt.** Its external interrupt line is the
  link's slave-select edge, so the coprocessor will not arm it; the old module
  accepted the request and the interrupt never fired;
- **open drain** set before a line is an output is kept for it. The old module
  sent it at once, turning an input into an output, and the next
  `direction_output` overwrote it with push-pull;
- **no pin controller.** The old `x8h7_gpio-pinctrl` was visible only in
  debugfs and nothing referenced it.

**Remove undoes probe in reverse** (patch 0027): receiver, work queue, then
the chip, which disposes every mapping before the module text they point into
is freed.

## The UART module

`x8h7_uart` is `/dev/ttyX0` (major 204, minor 5), peripheral `0x05`.
Configure is opcode `0x10` with one little-endian word: data bits in bits
3..0, stop bits in 5..4, parity in 7..6 (0 even, 1 odd, 2 none), hardware flow
control in bit 8, baud rate in 31..9. Data is `0x01` in both directions.
Status `0x02` comes from the coprocessor: its transmit ring's size, and the
bytes it has accepted and taken out of the ring, both counted from its boot.

**Sending sleeps, so one work item does all of it.** `start_tx` runs under
the port lock and only queues the work, which never runs alongside itself, so
a configure always goes ahead of data queued after it. Receivers copy into the
tty layer, record a status and queue the work; they never send.

**Characters leave the buffer only after the link has taken them.** Each chunk
is consumed only once `x8h7_send` returns 0, so a refusal leaves it queued and
a long write is never cut short. Chunks are capped at `x8h7_room()`, because a
subframe larger than the exchange in force is refused whole (patch 0028).
After three refusals a chunk is dropped and counted in
`uart_tx_dropped_bytes`.

**The window** (patch 0029). The module sends only while sent minus taken is
under the ring's size, counting bytes as sent before the send because a status
can arrive while it runs. When in-flight bytes fall outside 0..ring the two
counts no longer share a start, which happens when the module loads after the
coprocessor booted or the coprocessor restarts, so the coprocessor's accepted
count is adopted and `uart_resyncs` counts it. A closed window waits for the
next status and never times out. A status lost to a failed check is not
resent, so a fully closed window can hold a writer until the next one, as it
could under 0029.

**Different from the replaced module:**

- hardware flow control is sent; the old module never set bit 8;
- settings the coprocessor cannot do are written back to termios: CS5 and CS6
  read back as CS8, and mark or space parity is cleared;
- the port type is `X8H7_UART` from probe, not only after the first open;
- `fifosize` becomes the coprocessor's ring size at the first status, because
  the serial core bounds a drain by the time to send `fifosize` characters;
  at 32, `tcdrain` returned long before a 4096-byte ring had emptied;
- no "ttyX0 at I/O" line at boot, since the port claims no I/O address.

## The CAN module

`x8h7_can` drives the coprocessor's FDCAN1 (peripheral `0x03`) and FDCAN2
(`0x04`) as `can0` and `can1`. One driver serves both device tree nodes; the
node's unit address picks the controller (`can@1` is FDCAN1, `can@2` is
FDCAN2), and the interface is named from the same number. The old module took
the peripheral from whatever name the kernel handed out, so the pairing held
only while the two probed in tree order.

**No request on this peripheral is answered.** Frames (`0x01`) and status
(`0x40`) arrive unasked, so the module can report only a request that failed
to reach the coprocessor (patch 0006's rule). A start the coprocessor refused,
such as a bit timing it would not take, shows only in its own
`can_timing_errors` counter.

**One frame is in flight at a time**, because the "sent" status does not say
which frame it is for. The frame ends when the bus takes it (echoed and
counted) or on a fault that names it: bus-off, the controller's transmit
queue full, or an error byte with no flags. Passive and warning alone leave
it in flight, since the controller is still retrying. Transmit runs from an
ordered work item, because `x8h7_send` sleeps and `ndo_start_xmit` must not.

**Different from the replaced module:**

- **the sample point.** Bit timing goes out as `tseg1 = prop + phase1`,
  `tseg2 = phase2`, which the coprocessor applies as sent, so the sample point
  is the one `ip -details link` reports. The old module sent
  `prop + phase1 - phase2` and `2 x phase2`: the same bit rate, sampled
  earlier. The 500 kbit/s exchange on `can1` was measured at the old sample
  point and has to be repeated;
- **no control modes.** The coprocessor has no opcode for loopback,
  listen-only or triple sampling; the old module accepted them and did
  nothing, so `ip link ... loopback on` now fails;
- **no error counters reported**, where the old module always reported 0/0;
- the interface names are fixed, not `can%d`;
- the `x8h7can` sysfs group keeps `std_flt`, `ext_flt` and `status`, whose
  counters gain a `tx errors` line; the filter table starts empty and shows
  only what was written, and is lost if the coprocessor restarts.

**Known gaps, from the wire.** The coprocessor reports state only away from
error-active, so error-active returns only through a restart. It sends
`TX_BO` both for a real bus-off and for a send refused while stopped; both are
treated as bus-off. A "sent" for a frame the host already dropped could settle
the next frame early; closing that needs a frame tag on the wire.

## Version history

The host modules carry one version, `X8H7_HOST_VERSION` in `x8h7_core.h`.
Every module reports it as `MODULE_VERSION`, so `modinfo -F version` and
`/sys/module/x8h7_*/version` show it on the board, and the recipe's `PV`
is set to the same number. It is separate from the coprocessor's
`FW_VERSION`; the two are paired by what each end puts on the wire.

### 0.2.2: frame counting

2026-12-09, the number chosen by the project's owner, and the first version
these modules have carried; before it the recipe said `1.0` and the modules
said nothing. The link module reads the frame stamp (peripheral 0x0B, opcode
0x22) at the head of each received superframe. A frame whose stamp equals
the last one accepted is a re-sent repeat: it is dropped and counted in
`rx_repeats`. A skipped number is counted in `rx_seq_gaps`, and every
stamped frame in `rx_stamped`. A frame with no stamp, from coprocessor
firmware before 0.2.2, is delivered as before. docs/**protocol**.md, "The
frame stamp", has the rules.

### 0.2.3: a switch to the stock format

2026-12-09, released with coprocessor firmware 0.2.3. The link module
gains the `stock_format` parameter, a test switch that makes this driver
clock the stock driver's format: 8-bit words, no check field, the
256-byte fallback length. It lets the coprocessor's stock-format path be
tested on this project's image. Left at 0, the default, nothing changes
on the wire. docs/STOCK_STARTUP.md has the design.

### 0.2.4: reply tags and clock status

2026-12-11, released with coprocessor firmware 0.2.4. When the coprocessor
announces `reply_tag 1`, the link module tags each request and accepts only
the reply carrying that tag; a late reply is counted in `rx_stale_replies`
and dropped. When it announces `rtc_ack 1`, the clock module reads the
one-byte status on writes and failed reads and returns the matching error
(`-EAGAIN`, `-EIO`, `-EPROTO`, `-EINVAL`) instead of waiting out a timeout.
Both are off against firmware that does not announce them. The analog
module's reply wait rises to 1500 ms, the same as the other modules', and
a received subframe longer than a receiver takes is dropped whole and
counted in `rx_sub_dropped`, where it was cut short and delivered as if
complete. docs/PROTOCOL.md,
"The reply tag" and "Clock status".

### 0.2.5: whole-subframe drops on the byte pipe

2026-12-11, released with coprocessor firmware 0.2.5. When the byte pipe's
receive queue is full, the whole subframe is dropped and counted in the new
`ui_rx_dropped_subframes`, beside `ui_rx_dropped`, where 0.2.4 kept the
part that fit. A write that sent some exchanges before one failed returns
the bytes sent rather than the error, and anything still queued is flushed
before it returns. "The byte pipe", above, has both.
