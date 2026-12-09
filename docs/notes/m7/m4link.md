# Notes on `m7/src/m4link.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Starting the other core

**When the other core runs.** The part starts the M4 by itself only when its BCM4
option byte is set, and then Zephyr releases it during initialization
regardless of configuration - see `x8h7_m4_state()`. With the option byte
clear nothing starts it, and this file does, through the boot request bit ST
documents for exactly this: the M7 starting the M4 after its own
initialization. This board's option byte is **set** (2026-12-08, read by both
cores at run time), so the request should be the fallback for a board whose
option bytes differ - but the read at boot comes back clear; see `bcm4_set()`
and "BCM4 reads clear at boot" below.

**Only an image that will run.** The first word of an Arm vector table is the
initial stack pointer, and the M4's stack lives in the domain-2 memory seen at
0x10000000. An erased bank reads 0xFFFFFFFF; anything else outside that memory
is not an image built for this core. Either way the core is left halted and
the reason is reported, because a core started on erased flash takes a fault
at its first instruction with nothing to say so.

## BCM4 reads clear at boot

**Clock first.** The option-byte mirror reads 0 while the **syscfg** clock is off: on
2026-12-08 the status report's read gave 0 without the clock-enable line in
`bcm4_set()` and 1 with it, matching the M4's own read.

**The boot-time read is not explained by this.** The record kept in
`m4link_init()` shows the **syscfg** clock was already on at boot, and UR1 reading
0x00010000 there - BCM4 clear - twice, 1 ms apart, between a Zephyr start-up
read that came back set and a run-time read of 0x00010001. A 0 from
`bcm4_set()` sends the boot request to a core that is already running, which
does nothing. See `bcm4-reads-clear-at-boot` in `tools/linkgaps.py`.
