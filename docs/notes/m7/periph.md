# Notes on `m7/src/periph.h`, `m7/src/periph.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## What this restores, and why two queues

**What this restores.** On the stock board the Cortex-M7 answers the inter-chip
link for seven peripheral identifiers and Linux sees ordinary devices: an
industrial input/output (IIO) converter, a pulse-width modulation (PWM) chip,
two controller area network (CAN) interfaces, a serial port, a real-time clock
(RTC) and a general-purpose input/output (GPIO) chip. This firmware answered
none of them until 2026-12-08. These files answer all seven again, written
here against the wire format the host's modules speak and against ST's
reference manual for the part - not ported from the vendor's firmware, whose
license would then govern this image. docs/**provenance**.md records which facts
came from where.

**Two queues and one thread**, and the reason is the bus thread's deadline. The
subframe walk runs in the window between one exchange completing and the next
being armed. A converter read takes microseconds, a serial write at 9600 baud
takes a millisecond a byte, and a CAN send can wait on a bus that is not
there. None of that may happen in that window, so a request is **copied** onto a
queue there and served by a thread of its own, and every answer - including
the unsolicited ones from interrupt handlers - goes onto a second queue that
the exchange builder drains.

**Nothing here times out against the host.** A reply is queued and the request
line is raised; when the host clocks it is the host's business. See the memory
note on back pressure: the link promises no deadline.
