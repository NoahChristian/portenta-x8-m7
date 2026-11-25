# What the inter-chip link is actually doing

Observed on hardware 2026-11-25, with a Xenomai 4 kernel carrying the
debug-enabled x8h7 driver. Every figure is output, not recollection.

## The question this answers

The standing description of the fault was "the master rejects the
coprocessor's header, short_payload about 100%". That description is wrong in
its subject, and the error was impossible to see from either side until the
driver's own packet dump was compiled in.

## The master's frame is correct

```
TX: len = 256, data = [ 04 00 51 55 09 10 00 00 00 00 ... ]
```

| bytes | meaning |
|---|---|
| `04 00` | size = 4, little-endian |
| `51 55` | checksum = 0x5551, and 4 XOR 0x5555 = 0x5551 |
| `09 10 00 00` | peripheral 0x09, opcode 0x10, size 0 - the firmware version request |

Size, checksum, peripheral and opcode are all right. Nothing is wrong with
what this processor transmits.

## The coprocessor sends nothing at all

```
RX: len = 256, data = [ FF FF FF FF FF FF FF FF ... all 256 bytes ]
```

Every byte 0xFF, which is an undriven bus held up by its pull-ups - not a
malformed header, but the absence of one.

**So the master was never rejecting a bad header. It was accepting a header
the coprocessor never sent.** The first four bytes of an idle line read as
size 0xFFFF with checksum 0xFFFF, and the driver acted on that.

One exchange at boot is the exception worth keeping:

```
RX: [ FF FF FF FF 80 00 00 00 00 00 FF FF ... ]
```

Four bytes of idle line, then real data, arriving after a genuine
`Got IRQ from H7`. That is the coprocessor answering late - awake, but not
armed before the first clock edge.

## The coprocessor is healthy

Read over the bit-banged debug interface, with openocd on this processor:

```
SWD DPIDR 0x6ba02477
xPSR: 0x81000000   pc: 0x08000802   msp: 0x2407fff8
0xe000ed28: 00000000 00000000 00000000      CFSR, HFSR, DFSR - all clear
0x08040000: "0.0.2-next-0980463-20221013"
```

- **Firmware intact**, read from the silicon rather than from a version the
  running system reports.
- **No fault has ever occurred** - the Cortex-M fault status registers are
  zero, and the processor is in thread mode with no active exception.
- **It is idling, not spinning.** Sampling the program counter twice while
  letting it run returned 0x08000802 both times, and that address is the
  instruction immediately after a `wfi`:

```
8000800:  bf30        wfi
8000802:  f002 fa95   bl 0x8002d30      <- halted here, both samples
800080c:  d0ef        beq.n 0x80007ee   <- back to the top
800081e:  e7e9        b.n  0x80007f4    <- back to the top
```

Halting a core inside `wfi` wakes it, so the program counter reports as the
following instruction. Every path in that loop returns through the `wfi`, so
there is no branch that can trap it - the only way to sit there forever is
for the wait never to be satisfied. **It is waiting for an interrupt that
does not arrive**, which is also why the part is cool rather than hot.

## Why the wait is never satisfied

The handshake is asymmetric, and the overlay says so:

| line | pin | direction | meaning |
|---|---|---|---|
| GPIO1_IO9 | PC1 | coprocessor to this processor | "data ready to send" |
| GPIO1_IO14 | PE5 | coprocessor to this processor | flow-ctrl, requested as an input |

**Both handshake lines run one way.** The remaining lines to the coprocessor
are reset, BOOT0, the two debug pins, and a status light. There is no line
with which this processor can ask for anything.

So a request initiated here can only be a clocked exchange, and the far side
must already have loaded its response - a full-duplex transfer offers no
opportunity to fetch one mid-frame. The interrupt count makes the
consequence plain:

```
47:   4   0   0   0   gpio-mxc   9  Edge   x8h7      (unchanged over seconds)
```

Four requests early in boot, then nothing. The coprocessor has not asked to
send since, and it is never asked to receive, so it sleeps.

**This is the direction the hardware supports badly.** A peripheral bridge
wants request and response driven from this side, which the wiring cannot
express. A design where the coprocessor acquires, reduces, and pushes when it
has something worth sending uses the one direction that works - and that is
the direction the single successful boot-time exchange took.

## Two defects in the driver, both on this side

**It never waits.** `x8h7_pkt_send` clocks the bus as soon as it has
something to send, consulting neither the interrupt line nor flow-ctrl. The
flow control line is requested as an input, read once at probe under a
comment reading `Example: read flow control pin`, and never consulted again -
the only occurrences of "flow" in the driver.

**It never validated the header.** The received size was used directly:

```c
hdr = (x8h7_pkthdr_t*)spidev->x8h7_rxb;
// @TODO: Add control
if (hdr->size) { ... pkt_parse(spidev); }
```

The checksum test existed, but only inside the debug-only dump, where it
printed a verdict and changed nothing:

```
Parse: Header size 65535 FFFF, checksum FFFF ERROR
Send:  Header size 0 0000, checksum 0000 OK
```

It said ERROR on every exchange and parsed anyway. A 65535-byte claim against
a 248-byte buffer is where the "short payload" came from - the buffer is
X8H7_PKT_SIZE, which is 248 in this revision and not the 1024 recorded in
the plan.

## What was fixed, and what was deliberately not

The header is now validated before use - checksum first, because it proves
the frame came from something speaking the protocol, then length against the
buffer. A header failing either is counted and discarded. Measured after the
change:

```
x8h7: header checksum FFFF does not match size 65535 (expected AAAA), discarded (1 so far)
x8h7: header checksum FFFF does not match size 65535 (expected AAAA), discarded (2 so far)

"Parse: Header size 65535" occurrences: 0
BUG / Oops / call trace occurrences:    0
```

A silent peer now reads as silence. `/sys/kernel/x8h7_firmware/version`
returns a timeout instead of quietly parsing nonsense.

**The handshake was not gated**, because flow-ctrl's meaning is unknown: it
reads asserted while the coprocessor idles, which fits "ready" and "busy"
equally, and gating transmission on a misread line would stop transmission
altogether. Determining it needs the line sampled from a context that is not
inside the interrupt handler - see below for why that matters.

## Two process findings that cost more than the fix

**A live reload of this driver wedges the board, whatever module is loaded
back.** Three resets were spent attributing that to the patch - first to a
struct ABI change, then to a GPIO read inside the handler - before the
control was run: tearing the stack down and loading the ORIGINAL,
bit-identical module hangs identically, and the watchdog resets the board
about sixteen seconds later. The patch loads correctly at boot, which is the
path the board actually uses.

**The control should have been first.** It is one run, it falsifies the
hypothesis outright, and the means to do it were available throughout.

**Reading a line from the gpiochip whose interrupt you are servicing
deadlocks.** The first version of the fix logged flow-ctrl alongside each
rejected header by calling `gpiod_get_value_cansleep()` on GPIO1_IO14 from
the receive path, which runs in the threaded handler of GPIO1_IO9 - the same
chip. That was the diagnostic nicety, not the fix, and it is gone. If the
line is worth sampling, it has to be read from a work item or a sysfs
attribute.
