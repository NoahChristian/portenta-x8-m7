# Notes on `shared/x8h7_phase.h` and `shared/x8h7_phase.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Why the two-phase machine is kept

**Unreferenced since** 2026-11-29, **and kept on purpose.** The transport now uses
x8h7_xchg.{c,h}, which does one transfer per exchange instead of two.

Why the change: two phases need the peripheral re-armed inside the gap between
them, and getting that wrong caught three of four header bytes on hardware and
then waited forever. One phase needs one arming per exchange with a whole
slave-select assertion of margin. The Linux driver that works on this board
also does one transfer per exchange, so one phase is what the other end
speaks.

**The reason first given here is withdrawn.** It was that the application
processor's bus controller costs about 216 us per transfer "charged per
**Transfer** whatever its length", so two phases would pay it four times per
read. The cost is per **byte** - about 0.93 us at 25 MHz, with a fixed part near
62 us rather than 216 - so two phases are dearer by about 62 us an exchange,
not by 216. See docs/**measured**.md, 2026-12-01.

Why it is still here: two phases are what the published protocol document
specifies, so a future driver revision could require them, and rebuilding this
machinery would cost more than carrying it. It compiles and its selftest still
passes; the build-host harness checks that so it does not rot into something
that merely looks available.

What it carries that the single-phase version does not need: the per-phase
offset arithmetic, the mid-exchange re-arm inside the window the document
calls "before the 2nd CS falling edge", and the short-header case. That window
is where three of four header bytes were once caught, and not needing it is
the largest part of the simplification.

**Why this is a separate file.** The transport underneath it cannot be tested
anywhere but on the board: it is slave-select edges, direct memory access
reloads and peripheral registers. The **decisions** it makes can be tested, and
they are the part that was wrong twice. So the decisions live here, with no
hardware in them at all, and the register writes live in m7/src and do as
little thinking as possible.

**What it models.** The controller sends one exchange as two slave-select phases:

```
    CS falls -> 4 header bytes   -> CS rises
    CS falls -> N payload bytes  -> CS rises
```

This side has to have the peripheral armed for the right buffer offset and
length before each of those falling edges. The protocol document is explicit
that the window is the gap before the second one.

**The two things that make it survivable**

1. **Every phase starts at a known offset.** A previous design armed one long
   transfer across both phases, which removed the window - and could never
   recover from losing step, because a long transfer has no notion of phase.
   One missed exchange desynchronized it permanently. Arming per phase costs
   the window back and bounds the damage to a single exchange.

2. **The payload length is constant.** The controller clocks max(our length, their
   length), so this side always declares the maximum and the payload phase is
   therefore always the same size. That takes the header parse out of the
   window: the next arm needs no information from the bytes just received.

**And the buffers are doubled**, so the thread that builds the next outgoing
superframe never touches the one being clocked. Without that, the gap between
an exchange ending and the next beginning would contain a whole protocol
build, and the controller does not wait.
