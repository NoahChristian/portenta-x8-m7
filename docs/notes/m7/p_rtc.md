# Notes on `m7/src/p_rtc.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Why registers and not Zephyr's driver

The host's module checks for exactly 7 bytes and converts the weekday both
ways, so the chip's own weekday numbering is what crosses.

**Why this is registers and not zephyr's RTC driver.** The clock lives in the
backup domain, and so does this firmware's restart count (m7/src/bootepoch.c,
the top three backup registers). Selecting a clock source for the RTC is only
possible after a backup-domain reset once one has been chosen, and a driver
that resets the domain to get the source it wants takes the restart count with
it - the one record that says how many times this part has restarted and why.
So this file **never** resets the backup domain. If the clock already runs from
the low-speed external crystal (LSE) it is used as it is; if no source was
ever chosen, the crystal is selected, which needs no reset; if some other
source is in force it is left alone and reported as `rtc_source`.

Register meanings are ST's reference manual for this part.
