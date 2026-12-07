# Holding chip select asserted across bursts

One patch to the kernel's own serial-peripheral controller driver,
`drivers/spi/spi-imx.c`, plus the device-tree property that turns it on.

**License: GPL-2.0-or-later, not this tree's MIT.** The patch is a diff
against kernel source carrying that identifier, and `LICENSE` in this
directory says so. `kernel/x8h7/` draws the same boundary for the same
reason, and nothing outside these two directories is affected.

## Why this is a separate directory from `kernel/x8h7/`

That series patches the vendor's `x8h7` modules, which are out-of-tree and
built by their own recipe. This patches the kernel itself. The two have
different build paths, different rebuild costs and different review
audiences, so mixing them would make the cheap series look as expensive as
the expensive one.

## What is wrong

The controller asserts and releases chip select **once per 32-bit word**, at
every exchange length. At the 65536-byte ceiling that is 16384 negations
inside a single transfer.

Read out of the driver rather than inferred. Two decisions meet:

- `spi_imx_can_dma()` sets `dynamic_burst = 0` on **every** path that returns
  true, so when the memory-access engine is used - which is always, on this
  link - the burst is never grown past one word.
- `mx51_ecspi_prepare_message()` sets `SBBCTRL` for every master-mode device,
  which is what makes the controller frame each burst with a chip-select
  pulse. The application processor is the master here.

So `mx51_ecspi_prepare_transfer()` programs the burst length as
`bits_per_word - 1` = 31 and the line pulses once per word.

Confirmed against the running controller's registers on 2026-12-05, mapped
and read while the link was up - `ecspi3` is `30840000.spi` per
`/proc/iomem`:

```
CONREG     0x01f030f1      BURST_LENGTH field 31, so one burst is 32 bits
CONFIGREG  0x00000100      bit 8 = SBBCTRL(0), chip select 0
```

and behaviorally at two lengths: 63.99 rising edges per 64-word exchange,
about 17200 per 16384-word exchange.

## Why growing the burst is not the fix

`MX51_ECSPI_CTRL_BL_MASK` is twelve bits and `MX51_ECSPI_CTRL_MAX_BURST` is
512, so a burst reaches 512 bytes at best - a 128th of this link's longest
exchange. Only holding the line asserted scales with the length.

## What it costs, measured

Exchange time against length, taken as a **slope** so the fixed per-transfer
cost differences out. Across five coprocessor core clocks at a 12.5 MHz link:

| core MHz | measured us/word | model |
|---:|---:|---:|
| 480 | 3.343 | 3.343 |
| 240 | 3.563 | 3.560 |
| 120 | 4.019 | 3.994 |
| 64 | 4.743 | 4.753 |
| 32 | 6.380 | 6.380 |

fitting `per word = 3.126 us of wire + 104 core cycles`, within 0.6% at every
rung. Thirty-two bits at 12.5 MHz is **2.56 us**, so **0.57 us a word - 18%
of the wire time - is per-burst overhead**, and the only per-word event on
the wire is the chip-select pulse and the turnaround framing it.

The same edge was an interrupt source at the far end: the coprocessor took
196500 interrupts a second counting them before that handler was removed in
`28073af`.

## Applying it

The patch is against **6.1.24**, which is what the board runs
(`uname -r` reports `6.1.24-lmp-xeno4`). Note that
`kernel/running-config-5.10.93-lmp-standard` in this repository is from an
older kernel and is not the running configuration; `CONFIG_SPI_IMX=y` was
confirmed live rather than taken from that file.

**`CONFIG_SPI_IMX=y`, so this is built into the kernel.** There is no module
to swap: landing it means a kernel rebuild and an image deploy. That is the
real cost of this change and the reason it is written down before being run.

```sh
cd <kernel source>
patch -p1 < 0001-hold-chip-select-asserted-across-bursts-when-asked.patch
```

Verified to apply with no fuzz and no offset against
`tmp-lmp_base/work-shared/portenta-x8/kernel-source`.

## The device-tree property

The patch is **opt-in**. Without the property nothing changes, so no other
peripheral on any board moves - a device driven with `SPI_CS_WORD`, or one
whose own slave select is in hardware mode, still gets its per-word pulse.

The node, read from the live tree rather than from a source file:

```
/soc@0/bus@30800000/spba-bus@30800000/spi@30840000
```

and the property to add to it:

```
fsl,spi-ss-hold;
```

`fdtput`, `fdtget` and `dtc` are all present on the board, so the property
can be set in the booted blob without rebuilding the image - which matters,
because it makes the property the cheap half and the kernel the expensive
half rather than both being expensive.

**It is a controller property, not a per-device one**, and that is a stated
limitation rather than an oversight: `SBBCTRL` is per chip select in the
register, so a controller carrying one device that wants the hold and another
that does not cannot be expressed this way. This board has a single device on
that controller. A per-device property would need somewhere to cache the
parsed value, because `prepare_message` runs per message and a device-tree
lookup there would be charged to every exchange - which is the cost this
patch exists to reduce.

## Why it is safe for the coprocessor

The coprocessor's peripheral is in software slave-select mode -
`LL_SPI_SetNSSMode(spi, LL_SPI_NSS_SOFT)` in `m7/src/x8h7_slave.c` - so it
**ignores the pin completely** and its transfer is bounded by the
transfer-size register alone. That is already why a 65536-byte transfer
survives 16384 negations today with `short_exchanges` at zero. Removing the
negations cannot change its framing.

## The test, and its falsifier

**Run on 2026-12-07, and the link did not survive it.** With the property
set, the controller logged `I/O Error in DMA TX` every few seconds from boot
and the coprocessor answered nothing; removing the property restored the link.
No figure was taken with the hold on. The likely reading, from the controller
documentation as remembered and not yet checked against the reference manual:
in master mode a cleared `SBBCTRL` bit does not mean "keep the line asserted",
it means "send one burst and stop". With the burst at one word, one word goes
out, the transmit side of the memory-access engine starves, and the transfer
times out. If that holds, the hold needs the burst length to cover the
transfer as well, which caps it at the 512-byte burst described above, and the
patch needs redesigning rather than retrying. Details in `docs/MEASURED.md`
under 2026-12-07.

The baseline taken for it on the same image, hold off, 480 MHz core and a
12.5 MHz link: 3.316 ms per exchange at 4096 bytes and 12.831 ms at 16384,
so **3.098 us a word** from the slope.

The prediction as it was written:

- per-word wire time falls from **3.126 us toward 2.56 us**, so about **18%
  more throughput at every core clock**;
- and the **104 core cycles a word** fall as well, if they are burst-triggered
  work rather than something else.

Take it the same way the figures above were taken - `tools/linkcell.py` at
two lengths on one clock, and the slope between them, which writes nothing.

**If neither moves, this account is wrong and the cost is somewhere else.**
That is worth as much as a confirmation, because the 104 cycles a word are
the dominant per-exchange term at the slow rungs and nothing else currently
explains them.
