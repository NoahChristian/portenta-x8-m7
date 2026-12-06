# The inter-chip link's clock, and what the two datasheets allow

What governs how fast this link can run, where the numbers come from, and why
the rate it runs at is outside a published figure and works anyway.

**Scope.** This is about the serial clock on the link between the i.MX 8M Mini
(controller) and the STM32H747 (peripheral), in full duplex, mode 0. Measured
throughput at each rate is in `sweep_results.md` for the 2026-12-01 sweep this
document argues from, and in the per-rung `measured_<N>MHz.md` files for every
sweep since; the history of how each figure was arrived at is in `MEASURED.md`.
This document is the timing argument alone.

## The figures, from the two datasheets

Read on 2026-12-01 with `pdftotext -layout`; before that date every statement
in this project about how fast the bus could go was a measurement or a forum
report.

**i.MX 8M Mini**, `IMX8MMIEC` Rev. 2, 11/2022, Table 30, **ECSPI master mode**
- the role the i.MX has here:

| line | parameter | symbol | min | unit |
|---|---|---|---:|---|
| CS1 | SCLK cycle time **- read** | `tclk` | **43** | ns |
| CS1 | SCLK cycle time - write | | 15 | ns |
| CS2 | SCLK high or low time - read | `tSW` | 21.5 | ns |
| CS2 | SCLK high or low time - write | | 7 | ns |
| CS7 | MOSI propagation delay (CLOAD 20 pF) | `tPDmosi` | -1 to +1 | ns |
| CS8 | **MISO setup time** | `tSmiso` | **18** | ns |
| CS9 | **MISO hold time** | `tHmiso` | **0** | ns |

**STM32H747xI/G**, `DS12930` Rev 3, January 2026, Table 110, `fSCK` maximum
and the slave output timing:

| mode or parameter | value |
|---|---:|
| master, SPI1/2/3, 2.7 to 3.6 V | 100 MHz |
| slave **receiver** | 100 MHz |
| **slave transmitter / full duplex**, 2.7 to 3.6 V | **31 MHz** |
| slave transmitter / full duplex, 1.62 to 3.6 V | 29 MHz |
| `tv(SO)` data output valid, slave | 12.5 ns typical, **16 ns max** |
| `ta(SO)` data output access, slave | 9 / 13 / 27 ns |

This link is slave full duplex, so **31 MHz** is the coprocessor's figure, not
the 100 MHz that slave receiver mode allows.

## What actually governs, and it is not pulse width

Both parts are edge driven. Data is launched on one clock edge and captured on
the other, and nothing latches on a level - so a clock period is not a
functional requirement in its own right. What has to hold is one chain, once
per bit:

```
  coprocessor drives MISO after the falling edge      tv(SO)    12.5 to 16 ns
  controller needs MISO stable before the rising edge  tSmiso    18 ns
  controller needs MISO stable after the rising edge   tHmiso    0 ns
  ------------------------------------------------------------------------
  so tv(SO) + tSmiso must fit in HALF a clock period
```

Three things follow, and together they are why raising this clock is a
different kind of risk from raising a bus with real pulse-width requirements.

**The hold requirement is zero.** `tHmiso` is 0 ns, so there is no hold-side
cliff at any frequency, and nothing to erode. The read path has exactly one
edge-related constraint.

**Only setup erodes with frequency.** Hold is referenced to the capture edge
and does not scale with the period. Propagation delay on the outgoing line is
plus or minus a nanosecond. So shortening the period eats into setup margin
and nothing else - which makes the failure mode single and predictable rather
than a combination.

**The pulse-width row is not an independent constraint.** CS2 does specify a
minimum high or low time of 21.5 ns, which looks like a pulse-width
requirement until you notice it is exactly half of CS1's 43 ns. It is the
cycle time restated for a half period, not a separate latching rule. At 25 MHz
the half period is 20 ns, so CS2 is short by 1.5 ns - the same exceedance as
CS1, counted once.

## The arithmetic, per rate this controller can produce

Only 50/n is available, because the controller divides a 50 MHz module clock
by an integer. Setup available at the capture edge is the half period minus
the coprocessor's output valid time:

| rate | half period | setup available (typ) | (worst) | against the 18 ns specified |
|---|---:|---:|---:|---|
| 10 MHz | 50 ns | 37.5 | 34 | **inside**, 16 to 19.5 ns spare. The factory image's setting |
| 12.5 MHz | 40 ns | 27.5 | 24 | **inside**, 6 to 9.5 ns spare. The fastest rate that is |
| 16.67 MHz | 30 ns | 17.5 | 14 | short by 0.5 to 4 ns |
| 25 MHz | 20 ns | 7.5 | 4 | short by 10.5 to 14 ns. **The fastest rate this link is driven at** |
| 50 MHz | 10 ns | -2.5 | -6 | the data is not valid at all |

**The rate is an axis, not a setting, and it was one when this table was
written.** Driver patch 0013 made `link_hz` writable, so every sweep drives all
six rates above and each timed point sets its own. What the link boots and
recovers at is **12.5 MHz** - `X8H7_FALLBACK_HZ`, the fastest rate measured
clean at the slowest core clock swept - and this table's row for it says why
that choice costs nothing in margin: it is the fastest rate inside both
worst-case budgets.

### 50 MHz is a different category from 25 MHz

At 50 MHz the half period is 10 ns and the coprocessor takes 12.5 ns typical
to make MISO valid. **The controller samples before the data exists**, with no
setup requirement involved at all - so this is not a thin margin, it is a
violated sequence, and it cannot be fixed by anything on either side.

That matches what was measured exactly. At 50 MHz every exchange failed its
check field, and the corruption was **deterministic**: the received check
value alternated between two fixed values and the value computed over the
payload between two others, one pair per buffer set. A marginal setup time
gives errors that vary with temperature and data; sampling a line that has not
been driven yet gives the same wrong answer every time.

At 25 MHz the data **is** valid before the capture edge, with 4 to 7.5 ns to
spare. What is short is the controller's *specified* setup requirement, not
the sequence.

## What the specified numbers are, and are not

`tSmiso` 18 ns is a **guarantee across the whole operating envelope** - every
part the vendor ships, across its full temperature and voltage range, over
its lifetime. It is not a measurement of what silicon needs on a bench.

Two things follow for the table above.

**Adding two vendors' worst-case figures is doubly pessimistic.** The 34 ns
worst-case column assumes the coprocessor is at its slowest output corner at
the same moment the controller is at its most demanding input corner. Those
are independent parts; the probability of both is the product of two
tail probabilities, and no single board is characterized that way.

**A zero hold requirement beside an 18 ns setup requirement is the shape of a
conservative number.** A part that genuinely needed 18 ns of setup to resolve
a bit would usually need some hold as well. Zero hold with large setup reads
as an input path that samples late with margin folded in.

## What the board measures

A sweep on 2026-12-01 across five exchange lengths and the six rates from
6.25 to 25 MHz, with the check field on in every cell - the run recorded in
`sweep_results.md`:

**43607 exchanges over 30 points, zero check errors, zero dropped.** At 25 MHz
alone, 10905 exchanges with no error, on top of roughly 560000 cumulative at
that rate since it was set.

So the controller is capturing correctly with **4 to 7.5 ns of setup where 18
is specified**. Taken at face value that puts the real requirement on this
board at or below 4 ns, which is a guardband of about four and a half times.
That is the quantity the table above is arguing about, and the board says it
is large.

### What that buys, from the same sweep

Wire rate, megabytes a second:

| rate | at 1024 bytes | at 65532 bytes | against the factory 10 MHz |
|---|---:|---:|---:|
| 10 MHz | 0.616 | 0.547 | 1.00 |
| 12.5 MHz | 0.720 | 0.639 | 1.17 |
| 16.67 MHz | 0.874 | 0.790 | 1.44 |
| 25 MHz | 1.099 | 1.086 | **1.99** |

25 MHz is almost exactly double the factory rate. 12.5 MHz, the fastest rate
inside both worst-case budgets, is 17% above it.

The rate scales almost exactly with the clock, which is what a wire-bound
transfer should do and is worth noting as a check on the whole table: the
coprocessor's own cost per exchange is flat across every rate - 99
microseconds at 1024 bytes and 640 at the ceiling, unchanged from 6.25 to
25 MHz - so nothing in these figures is the coprocessor being the limit.

## The honest risk statement

**What is established.** 25 MHz works on this board, at room temperature, on
this part, with no check error in hundreds of thousands of exchanges. The
check field spans every exchange and has been seen to fire, so a clean run is
evidence rather than an absence of looking.

**What is not underwritten.** Nothing in the datasheets promises 25 MHz at
temperature extremes, under supply droop, or on a different part lot. The
guardband being large on this board is a measurement of this board. A unit
shipped to a hot enclosure is outside what either vendor will stand behind,
and the failure would appear as check errors rather than as silence - which is
at least a fault that announces itself.

**What the choices are.** 12.5 MHz is the fastest rate inside both worst-case
budgets and costs 41% of the throughput 25 MHz delivers. 16.67 MHz is short by
0.5 to 4 ns, which is inside what this method can resolve, and costs 27%.
There is no compliant rate between 12.5 and 25, because the achievable set is
50/n.

## What this document does not establish

- **The edge relationship is taken from the parameter names**, not from the
  timing diagrams, which are images in both documents. The assumption is the
  ordinary mode-0 one: the peripheral drives on the falling edge, the
  controller samples on the rising edge, so the window is half a period. If
  that is wrong the whole table shifts.
- **Whether the deterministic 50 MHz pattern is identical at both coprocessor
  kernel clocks.** The kernel clock was tried at 64 and 120 MHz and 50 MHz
  failed both times, but the log's rate limiter suppressed the values on the
  second run, so only the pass and fail were compared.
- **Any figure for signal integrity on this board's routing** - trace length,
  impedance and crosstalk between the two parts are not characterized here,
  and at 20 ns bit periods they would matter.
