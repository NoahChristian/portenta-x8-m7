# The envelope as measured with 8-bit words and the check field outside the length

Taken 2026-12-01 to 2026-12-03 on firmware 0.1.5, archived 2026-12-04.

**These are not comparable with anything taken after that date**, and the
reason is the wire rather than the code around it. Three things differ:

| | archived here | from 2026-12-04 |
|---|---|---|
| word on the wire | 8 bits | 32 bits |
| check field | two bytes past the transferred length | the last word inside it |
| transferred length | the exchange plus two | the exchange |
| controller burst, bytes | 2, 6, 17, 25, 27, 29 or 31, by length | 128 at every length |
| top of the ladder | 65532 bytes | 65536 |

The burst is the one that matters most for reading a rate off these tables.
The controller picks it by factorizing the transferred length and taking the
largest divisor up to half its queue, so a length two more than a multiple of
four factorizes badly and is served in small pieces: 258 bytes got 6 and 514
got 2, against the 128 every aligned length gets now. A row-to-row comparison
inside these files therefore mixes the length being varied with a burst that
varied with it, which is why `SIZES_BURST` existed in `tools/linktable.py` and
why it is retired.

`sweep_log.csv` here has 35 columns. The current writer emits 38 - it gained
`flow_pause`, `window_end` and `write_cap` - and refuses to append under a
header it does not match, so the two files cannot be merged by accident.

Kept rather than deleted because they are the only record of the burst
structure the change was made to remove, and because four rungs' worth of
measurement went into them.

## What was open when these were taken, and still is

- **The bimodal cell at 256 bytes and 25 MHz.** Three runs gave 623 of 2179
  bad, 0 of 2260, and 625 of 2090. Both earlier explanations - that the errors
  follow length times clock, and that they follow far-end uptime - were
  withdrawn.
- **Why 32768 bytes carried 25 MHz** where 16384 and 65532 did not.
- **The 32 MHz rung**, which answered nothing while its wire stayed healthy.
  `measured_32MHz.md` here records that as the second kind of failure: a rung
  that stops answering has declared nothing, which is different from a rung
  that refuses a length with its announcement intact.
