# Notes on `m7/src/p_can.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Clock, segments, acknowledgment and pins

In the identifier word, bit 31 marks an extended identifier and bit 30 a
remote request - the same bits Linux uses in its own CAN frame, which is why
the module passes them through untouched.

**The host assumes a** 100 MHz **can clock.** Its module computes the prescaler and
segments against `clock-frequency` from its device tree and falls back to
100 MHz, and this board's tree does not set it. So the controllers are clocked
from the second loop's Q output at exactly that, in the overlay, and the rate
actually in force is reported as `can_clock_hz` so a mismatch is visible
rather than a bus that silently runs at the wrong speed.

**The host's segments are applied as sent.** Its module sends
`tseg1 = prop + phase1 - phase2` and `tseg2 = 2 x phase2`. That keeps the bit
time - so the bit rate is right - but moves the sample point earlier than the
one Linux reports. It is the host's arithmetic, and it is left as sent:
changing it here would make this firmware sample at a different point from
every other firmware that module talks to, for the same `ip link` command. A
fix belongs in the host's module.

**A frame is acknowledged when it is on the bus.** The host stops its queue after
each frame and restarts it only on a transmit-complete status, so a frame that
never completes - no other node to acknowledge it - leaves the host's queue
stopped. That is the host's design; this side reports the error that caused
it.

Pins, from the board's pinout: FDCAN1 receive PD0, transmit PD1; FDCAN2
receive PB5, transmit PB6. Set in the application overlay.
