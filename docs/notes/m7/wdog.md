# m7/src/wdog.c

The independent watchdog (IWDG1), added 2026-12-11 after a code review.

## Why it exists

The host waits on the coprocessor's flow line with no deadline, by design
(`docs/notes/kernel/x8h7_host.md`, "Back pressure has no deadline"). So a
coprocessor that hangs holding the line freezes every bridged driver on the
host until something resets it. The restarts this firmware already makes for
itself (`BOOTEPOCH_REASON_MUTE`, `BOOTEPOCH_REASON_WEDGE`) are decisions taken
by the bus thread, and a thread that has stopped running cannot take one.
The watchdog resets the part from outside, and the reset releases the line.

**It covers a thread that stops, not a thread that runs and holds the line
by mistake.** A held line is also legitimate back pressure with no deadline,
so the watchdog does not watch the line. The reasoning is in
`docs/notes/kernel/x8h7_host.md`, "What the watchdog covers, exactly".

## What keeps it fed

Progress, not time. Two threads beat:

- **the bus thread**, once per pass of its loop. Its wait is bounded at
  `X8H7_STALL_MS` (50 ms), so it passes even on a quiet link;
- **the peripheral thread**, once per request served and once per idle wake.
  Its wait was `K_FOREVER` and is now `WDOG_BEAT_IDLE_MS` (1000 ms).

A timer callback checks every 500 ms and feeds the hardware only while each
thread has beaten within the last 8000 ms. A thread that has not beaten at all
yet is given 15000 ms from the start, because the peripheral thread starts the
real-time clock's oscillator before its first beat, and that can take two
seconds.

**A timer and not a thread.** A feeder thread at low priority starves whenever
the higher-priority threads keep the core busy, and the link at its ceiling
on a slowed core clock does exactly that. The part would then reset for being
busy. The timer runs whatever the threads are doing; what it checks is that
the threads doing the work are still getting through their loops.

## The numbers

| | ms |
|---|---:|
| hardware timeout, no feed | 4000 |
| check period | 500 |
| a watched thread silent for | 8000 |
| first-beat grace from start | 15000 |

So a hang is reset about 11.5 s to 12.5 s after the thread's last beat: the
feed continues until the 8000 ms limit is seen, up to 500 ms late, and the
hardware then waits its 4000 ms.

## The debugger

`WDT_OPT_PAUSE_HALTED_BY_DBG` sets the watchdog's freeze bit in the debug
unit, so a core halted through the debug port (`tools/m7peek.py`, the
flash path, the halt tests in `docs/MEASURED.md`) is not reset under the
probe. Once started the watchdog cannot be stopped short of a reset, which is
why it starts last in `main()`.

## Telling a watchdog reset apart

A hung part cannot leave itself a note, so `bootepoch.c` reads the reset
controller's `IWDG1RSTF` flag at startup when no note was left, reports
`the watchdog: a watched thread stopped making progress` in `whoami`, and
clears the flags so the next restart is not read as this one.

## The counters

Section 5 of the `periph` verb: `wdog_running`, `wdog_feeds`,
`wdog_withheld` (checks that found a thread silent), `wdog_start_error`, and
per thread its beat count and how long since it last beat.

## The test hook

`python tools/x8link.py wdhang 0` stops the bus thread and `wdhang 1` the
peripheral thread, 500 ms after the reply so the reply can leave. The thread
blocks forever at its next beat, so the feed stops and the watchdog must reset
the part. The verb is refused while the watchdog is not running, because then
nothing would end the hang short of a power cycle.

It stays in the image. It costs a few hundred bytes, and a watchdog that can
no longer be shown to fire has stopped being tested.

Both threads were reset on 2026-12-11, each about 12 s after the reply, and
`whoami` named the watchdog both times. Measured in `docs/MEASURED.md`.
