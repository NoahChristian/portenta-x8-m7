# Notes on `m7/src/p_pwm.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Timers, shared periods, pins and capture

**The wire**, from the host's module (interface fact; docs/**provenance**.md):

```
request   opcode = output number (0..9), payload 8 bytes:
            word 0, little-endian: bit 0 enable, bit 1 polarity,
                                   bits 31..2 duty in nanoseconds
            word 1, little-endian: period in nanoseconds
capture   opcode = 0x60 | output, payload ignored. Reply with the same
          opcode and the same 8-byte layout, carrying the measured high
          time as the duty and the measured period
```

No reply to a setting; the module does not wait for one.

**Why the timers are driven directly** rather than through Zephyr's PWM driver.
That driver fixes each timer's prescaler in the device tree, so a 16-bit timer
at this part's 240 MHz timer clock tops out at a period of
65536 / 240 MHz = 273 us. The host asks in nanoseconds for anything from about
one microsecond to a 20 ms servo frame, so the prescaler has to be chosen per
request, which the driver does not do. Register meanings are ST's (reference
manual, general-purpose and advanced timers).

**Outputs share timers, and therefore periods.** Four outputs are on one timer and
four on another, and a timer has one period. Setting a period on one output
re-times its siblings: each keeps the duty it was given in nanoseconds,
against the new period. The count `pwm_period_shared` says how often a request
moved a sibling's period. The stock arrangement has the same hardware and
therefore the same limit.

**A pin is taken only by an output that has been given a period.** Six of the ten
pins are also expander pins the host may be using as such. The host's module
enables an output the moment it is exported in sysfs, with whatever period and
duty it last sent for **any** output - it keeps one packet for all ten. So
"enabled, period 0" arrives for an output nobody configured, and an export can
arrive carrying another output's settings. An output that has never had a
period leaves its pin alone; once it has run, off means held at the inactive
level, because an undriven pin reads as whatever the load pulls it to, which
is not "off" for a gate driver with no pull resistor.

**The frequency holds across a core clock change.** The timers count a clock
derived from the core clock, so the dividers an output was given are only
right for the clock they were worked out at. `p_pwm_clock_changed()` runs
after every change and re-times each running timer from the period and duty
the host asked for. The new dividers are written to the timer's preload
registers, so they take effect at the end of the period in progress: no period
is cut short, and the one period that straddles the change runs at the old
dividers and the new clock. Between the clock moving and this call - the
change itself, while the core is parked - the outputs run at whatever clock
the timers have. Counted as `pwm_retimed`.

**Capture measures a signal applied to the output's pin.** The timer channel
behind the pin is switched to input capture on both edges and the pin to the
timer's input, so while it measures, that output does not drive. The
measurement waits for a falling edge, then takes three - rising, falling,
rising - timestamped at the full timer clock with overflows counted, so a
period of any length up to the deadline resolves to one timer tick (4.2 ns at
240 MHz). Waiting costs up to one period, so with the deadline
(`CAPTURE_DEADLINE_MS`) a signal is measured whole up to a period of about
300 ms. The timer and the pin are restored afterwards, exactly as they were.

Refused, with no reply, so the host's module reports a timeout and not a
reading nobody took:

- another output on the same timer is running: the capture would stop it and
  change its period (`pwm_capture_shared`);
- a capture is already in progress (`pwm_capture_busy`);
- three edges did not arrive within CAPTURE_DEADLINE_MS: no signal, or one too
  slow (`pwm_capture_no_signal`);
- the core clock moved during the measurement, so its ticks no longer convert
  to nanoseconds (`pwm_capture_clock_moved`).

An edge that cannot be classified - the next one arrived before the interrupt
read the pin - restarts the sequence (`pwm_capture_restarts`), so a signal
whose high or low time is shorter than the interrupt's latency never completes
and times out rather than reporting a guess.

## Pin before channel

**The pin is connected before the channel is enabled.** Connecting it moves the
timer's input from the level an unrouted pin gives it to the pin's real level,
and with the channel already listening that step is captured as an edge.
Measured 2026-12-08: with the pin high at that moment, the capture began
mid-pulse and the period came back short by the time already spent high, the
low time exact every time.
