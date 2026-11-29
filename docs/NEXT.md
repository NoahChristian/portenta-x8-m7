# What is left

Why this file exists: the list of open work had only ever been said out loud,
which means it survived exactly as long as the conversation it was said in.
Everything here is either a measurement that has not been taken or a defect
that has been located and not fixed. Anything already settled is in
`MEASURED.md` and does not appear again here.

Each item says what it is blocked on, because the blocking is the part that
gets forgotten and then rediscovered.

## Instrumentation that other work is waiting on

### A record that survives a reset — and it cannot be in memory

**Answered 2026-11-29, in the negative.** A `ramoops` region was built,
installed and registered, and kept nothing across a reset at two addresses
1.5 GiB apart - not even the console zone, which the kernel writes
continuously. A reset re-initializes LPDDR4 from scratch, so **no address and
no zone layout makes memory persistent on this part.** Measured in
`MEASURED.md`; the tool is `tools/x8pstore.py` and the board is back to its
prior state.

What is left of the item:

- **The motivating case needs no crash dump.** The light sleep state resets
  the board; what that needs is an intention written to flash and flushed
  before the attempt. The first try at this failed only because it wrote to
  `/var/log`, which is a temporary filesystem here. That is a small script,
  not a kernel change, and it unblocks the sleep work.
- **A real crash dump needs a kernel rebuild.**
  `# CONFIG_PSTORE_BLK is not set`, so pstore's block backend is not
  available; enabling it would write dumps to a partition rather than to
  memory, which is the only thing that can survive here.
- **One doubt, deliberately not resolved.** A panic was not tried. It goes
  through the same reset path, so it is expected to behave the same, and the
  cost of being wrong is a board hung where nobody can reach the power. Try
  it only with somebody at the bench.

### The firmware's clock set path, which is now the only thing left wrong

**Narrowed to one function on 2026-11-29, and the stale-payload theory it
replaces is retracted.** There is no substitution anywhere: the driver's
request is correct on the wire, the firmware's struct and opcode match it, the
read path reports the hardware faithfully, and the hardware takes a set
first time when written over the debug port. What has never worked is the
firmware applying a `SET_DATE` it receives.

Everything a set needs was already in place, read off the part: oscillator on,
ready and selected; peripheral clocked; backup domain writable; prescalers as
the firmware configures them; and `INITS` clear, meaning no set had ever
landed. Measurements in `MEASURED.md`.

- **The clock is correct now**, set through `tools/x8rtc_swd_board.sh`, and it
  holds across a reboot - so this is no longer blocking anything, and it is
  worth fixing only to make `hwclock -w` work.
- **Where to look:** `rtc_set_date` in the firmware calls `HAL_RTC_SetTime`
  and `HAL_RTC_SetDate` and reports failure through `Error_Handler`, which
  goes to a serial port this carrier does not bring out. Init mode demonstrably
  works from outside, so the candidates are the handle's state after
  initialization and whether `Error_Handler` is being reached at all.
- **The running firmware IS the local source**, matched 2026-11-29: the
  revision `53df799` exists in the checkout, the version string's tag, commit
  and commit-date fields all decompose correctly, there is no `-dirty`
  suffix, the string read out of flash over the debug port agrees with what
  the link reports, and the clock code is identical between that revision and
  the local `HEAD`. So the source read above is the code running, and that
  caveat is closed.
- **Ready when it is wanted:** the toolchain is installed, the firmware
  builds, the flash path needs no Linux downtime, and the vendor image is on
  the board to return to. The current source still does one fixed 256-byte
  exchange, so flashing it will not break the pairing that makes the link
  work.
- **Pass `NAME=STM32H747AII6_CM7` on the make line.** The Makefile defaults it
  with `?=`, and the subsystem this builds under puts the machine's name into
  `NAME`, so the artifacts come out named after the build machine and a step
  looking for the intended name finds nothing.
- **The instrument, if it comes to that,** is a memory buffer the handler
  writes and the debug port reads. Reading registers over the debug port has
  now answered two questions without it, so try that first.

## Stage 1, which is the project's own first milestone

### The throughput half of the measurement

**Now the item the design question turns on.** The cadence is measured and the
answer makes this urgent rather than optional:

```
usable payload in one exchange     248 bytes
round trips a second, measured    1045      so request-reply gives 259 kB/s
four channels at 4 kSPS            64 kB/s  a quarter of that - comfortable
the converter's top rate          512 kB/s  twice that - NOT reachable this way
the wire ceiling at 20 MHz        2.4 MB/s  so only 11% of the wire is in use
```

The measured figure is a **synchronous round trip**: one request out, one
answer back, one at a time. Streaming does not work that way, and whether the
per-exchange overhead can be amortized across a fuller frame is exactly what
has not been tested. The wire being 89% idle says there is headroom to look
for; it does not say the overhead will amortize.

- **What it needs:** something that echoes on the byte pipe, which means an
  application on the coprocessor's second core - and that core's flash bank
  reads erased, so there is none. That makes this wait on Stage 1.5.
- **What it would decide:** whether the converter's top rate is reachable at
  all over this link, and therefore where the reduction boundary goes. That is
  the question the whole plan defers to.

### Close the factor of 2.3, which is now the Stage 1 question

```
2026-11-23  vendor image, kernel 5.10.93, no patches     302.5 us   2380 /s
2026-11-29  our image, kernel 6.1.24 real-time, patched  913.8 us   1045 /s
```

**This decides whether the converter's top rate is reachable at all.** 2380
exchanges a second at 248 usable bytes is 590 kB/s, above the 512 kB/s the
converter needs. 1045 is 259 kB/s, below it by half. The transfer length is
fixed at 256 bytes, so filling frames is already counted in those figures and
cannot close the gap - what has to come down is the per-exchange overhead.

**It is above the wire, which rules out a whole class of cause.** Our round
trip is 913.8 us of which 102.4 us is wire time at the 20 MHz read off this
image, so 811 us is not the bus. The 11-23 run's entire round trip was
302.5 us, with a minimum of 275.2 us - less than our overhead alone.

- **Candidates, none yet separated:** the kernel version (5.10.93 against
  6.1.24), the real-time scheduling model, and our own patch series.
- **Cheapest discriminator first:** build the same kernel without the
  real-time scheduling model and measure. That separates one candidate from
  the other two without touching the driver.
- **Then the patches**, one at a time if needed - the series is now tracked in
  `kernel/x8h7/` and the installer takes a subset, so this is a build each
  rather than an archaeology exercise.
- **Both measured on the board** by the same script, so the host transport is
  in neither number.

### Record the image version in every capture

`tools/linkbench.py` writes the board serial into each capture header and not
the image it was taken on. `MEASURED.md`'s own preamble asks for the opposite:
a measurement without a version is a measurement of nothing in particular.

That is why the 11-23 clock is unknown today. The reading of 10 MHz was taken
the next day on a named factory image, which is probably what the capture ran
on, and "probably" is why the comparison above has to be argued rather than
read off.

- **What it needs:** the firmware version, the image version and the link
  clock, gathered into the header the capture already writes.
- **Cheap, and it compounds** - every capture taken before it lands is one
  that cannot be placed later.

### The second converter board

Off the critical path by design, with its own lead time. Stages 1 and 2 run
against a synthetic source behind the acquisition seam.

## Defects located and not fixed

### The pulse and analog peripherals' opcode check

`pwm` and `adc` share the wait-then-check shape that was fixed in the clock,
the input expander and the coprocessor's own peripheral. They are left alone on
purpose: **neither checks an opcode at all**, so there is nothing to
discriminate and a stale reply carries the same kind of answer, one sample old
at worst.

Distinct from the error-value defect patch 0006 fixed in the same two files,
and the reason for leaving this one alone does not extend to that one: **not
checking an opcode makes a stale reply harmless; not checking the error value
made a missing reply invisible.**

Recorded so the shape is not rediscovered and mistaken for an oversight. If
either ever grows a second request type, it acquires the defect at that
moment.

### Why the link wedged after a dump-on run, which did not reproduce

The link timed out on every read immediately after about 340 continuous
exchanges with `pkt_debug` set, and `x8h7-resync` brought it back in one
attempt. A later attempt of 600 exchanges in blocks of 100 left it healthy
throughout, so **the mechanism is not established** and the dump may not be
the cause at all.

- **Worth knowing anyway:** a diagnostic session should expect to need a
  resync after it, and that is a second reason `pkt_debug` defaults to off.
- **If it is chased:** the difference between the two runs was continuous
  against interrupted, so try one long block first.
- **Not worth chasing before** the persistent store above, which would say
  what the driver logged while it happened.

### Tidying on the board

The superseded modules from two earlier builds are still parked on the running
bank, and the state bundle has not been re-captured since the configuration
changed.

## Blocked on something outside this project

### Sleeping

The deep state is refused by the secure firmware with `PSCI_RET_DENIED`; the
light state resets the board. The wake-source change in the driver is correct
and has nothing to demonstrate until one of those changes.

- the deep state's refusal is the firmware's decision, not Linux's
- the light state's reset needs the persistent store above before it is worth
  another attempt

### The coprocessor's own console

Not brought out on this carrier. Wanted for firmware work, and the memory
buffer instrument above is the way around it.
