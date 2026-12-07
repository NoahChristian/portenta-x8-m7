# Fewer, longer bursts on the inter-chip link

Patches to the kernel's own serial-peripheral controller driver,
`drivers/spi/spi-imx.c`, each with the device-tree property that turns it
on.

**Two patches, and only the second is built.**

- `0001` holds chip select across bursts. **It does not work, and cannot be
  made to:** with its property set the link died on every transfer
  (2026-12-07), and the reference manual says why - in master mode this
  controller has no setting that holds chip select across several bursts.
  It stays in the tree as the record of what was tried, and
  `kernel/install_kernel_extras.py` removes it from the kernel build.
- `0002` makes each memory-access burst one transmit refill long instead of
  one word, which is the fix - see "Growing the burst is the fix" below.
  **Run on 2026-12-07: 2.798 us a word against 3.126, about 11.6% more
  throughput, no bad checks.** Short of the predicted 2.58; see the test
  section.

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

## Growing the burst is the fix

This section said the opposite until 2026-12-07: that a burst reaches 512
bytes at best, a 128th of the longest exchange, so only holding the line
asserted would scale. That was the wrong measure. What costs wire time is the
gap between bursts, paid once per burst, so its share falls with the burst
length whatever the exchange length is: about 18% of the wire time at one
word a burst, about 0.6% at 32 words, about 0.14% at 128 words.

**Holding the line is not available on this controller in master mode.**
From the i.MX 8M Mini Applications Processor Reference Manual, Rev. 3,
11/2020:

- The ECSPI chapter's description of master mode: with `SS_CTL` set, "the current operation is
  multiple bursts transfer"; with it cleared, "the current operation is
  single burst transfer", and the burst's length is "defined by the
  `BURST LENGTH`" field.
- `ECSPIx_CONREG` field descriptions, `SS_CTL`: "0 In master mode - only one
  SPI burst will be transmitted. 1 In master mode - Negate Chip Select (SS)
  signal between SPI bursts. Multiple SPI bursts will be transmitted."
- The same table: `SS_CTL` "is ignored if the SMC bit is set".

So clearing `SBBCTRL` - which is `SS_CTL` - with the burst still one word
sends one word per start and stops. That is the failure seen on hardware.

**Why the start mode matters here.** The device tree gives this controller
`fsl,imx51-ecspi`, a device type without `tx_glitch_fixed`, so the driver
keeps `SMC` clear on the memory-access path and programs a transmit watermark
of zero. That is the workaround for erratum ERR009165 in the i.MX 8M Mini
mask set errata (`IMX8MM_0N87W`, Rev. 1.3): "a modified SDMA script with
TX_THRESHOLD = 0 and using only the XCH (SPI Exchange) bit to initiate
transfers". The SDMA script, not the driver, starts each burst - which is
why `SS_CTL` took effect at all.

**Constraints on a longer burst**, from the same two documents:

- The burst-length field is twelve bits, so 4096 bits - 512 bytes - at most.
- ERR009606: in master mode a burst of 32n+1 bits sends part of the first
  word twice. Whole-word bursts are not affected.
- The FIFO is 64 words, and the SDMA script refills it and then sets `XCH`.
  A burst longer than one refill runs the FIFO empty mid-burst, and what the
  exchange bit then does is not described for this start mode. One burst per
  refill - the driver's watermark of 32 words, 128 bytes - is the length that
  needs nothing undocumented. Every exchange length the 32-bit word work
  allows is a whole number of 32-word bursts.

**Upstream has since done this.** Carlos Song's series "Support ECSPI
dynamic burst feature for DMA mode" (v3, December 2025, applied to the SPI
maintainer's tree that month) sets the burst length per memory-access
request, up to 512 bytes, splitting a longer transfer into a 512-byte-burst
body and a tail, and leaves `SS_CTL` set. Four points before backporting it
to 6.1.24:

- It depends on four preparatory patches in the same series.
- It refuses the memory-access path for transfers of `MAX_SDMA_BD_BYTES` or
  more, which is 32768 in this tree, so this link's 32768- and 65536-byte
  exchanges would move to programmed input/output (PIO). That would have to
  change in a backport.
- It does not mention `SMC`, `XCH` or ERR009165, and its stated test platform
  is not named, so whether 512-byte bursts survive the refill on a device
  type without `tx_glitch_fixed` is untested here.
- As posted in v3, `spi_imx_dma_max_wml_find()` tests
  `!dma_data->dma_len % (i * bytes_per_word)`, which C reads as
  `(!len) % x` - always zero - so the watermark falls to one word. Check the
  version that was applied before relying on it.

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
`c42ea87`.

## Applying it

The patch is against **6.1.24**, which is what the board runs
(`uname -r` reports `6.1.24-lmp-xeno4`). Note that
`kernel/running-config-5.10.93-lmp-standard` in this repository is from an
older kernel and is not the running configuration; `CONFIG_SPI_IMX=y` was
confirmed live rather than taken from that file.

**`CONFIG_SPI_IMX=y`, so this is built into the kernel.** There is no module
to swap: landing it means a kernel rebuild and an image deploy. That is the
real cost of this change and the reason it is written down before being run.

`kernel/install_kernel_extras.py` copies `0002` into the build layer and
lists it in the kernel's append, and takes `0001` out of that list. By hand:

```sh
cd <kernel source>
patch -p1 < 0002-burst-one-dma-refill-at-a-time-when-asked.patch
```

`0002` is written against pristine 6.1.24 - the work-shared source with
`0001` reverse-applied - and is in `git am` form, which the build's patch
step tries first. `0001` was not: it carried no `From` line, `git am`
refused it, and it went in only through the build's plain-apply fallback.
`0002` was checked by `git am` onto the pristine file, and the result
compared equal to the intended edit.

## The device-tree property

Both patches are **opt-in**. Without the property nothing changes, so no
other peripheral on any board moves.

`0002` acts only when all of these hold, and otherwise leaves the one-word
burst exactly as the driver sets it: the property is present, the controller
is in master mode, it is an ECSPI device type, the transfer is going over
the memory-access path with 32-bit words, and the watermark is more than one
word.

The node, read from the live tree rather than from a source file:

```
/soc@0/bus@30800000/spba-bus@30800000/spi@30840000
```

and the property for `0002`:

```
fsl,spi-dma-long-burst;
```

(`0001`'s property was `fsl,spi-ss-hold;`. Do not set it: with `0001` out
of the build it is ignored, and on a kernel that still carries `0001` it
stops the link.)

`fdtput`, `fdtget` and `dtc` are all present on the board, so the property
can be set in the booted blob without rebuilding the image - which matters,
because it makes the property the cheap half and the kernel the expensive
half rather than both being expensive.

**It is a controller property, not a per-device one**, and that is a stated
limitation rather than an oversight: the burst length is one field for the
whole controller, so a controller carrying one device that wants long
bursts and another that does not cannot be expressed this way. This board
has a single device on that controller. A per-device property would need
somewhere to cache the parsed value, because the setup runs per transfer
and a device-tree lookup there would be charged to every exchange - which
is the cost this patch exists to reduce.

## Why it is safe for the coprocessor

The coprocessor's peripheral is in software slave-select mode -
`LL_SPI_SetNSSMode(spi, LL_SPI_NSS_SOFT)` in `m7/src/x8h7_slave.c` - so it
**ignores the pin completely** and its transfer is bounded by the
transfer-size register alone. That is already why a 65536-byte transfer
survives 16384 negations today with `short_exchanges` at zero. `0002` still
negates the line between bursts, 512 times instead of 16384 at that length,
and fewer negations cannot change its framing either.

## The test for 0002, and its falsifier

**Run on 2026-12-07, and it works, by less than predicted.** Same kernel
both times, booted from the spare bank, so the property is the only
difference. 480 MHz core, 12.5 MHz link, the coprocessor reset before each
length, `tools/linkcell.py` five runs of 30 s, exchange time taken as 30 s
over the exchanges counted:

| property | 4096 bytes | 16384 bytes | per word, from the slope | bad checks |
|---|---:|---:|---:|---:|
| absent | 3.343 ms | 12.946 ms | 3.126 us | 0 of 56,134 |
| set | 2.998 ms | 11.593 ms | **2.798 us** | 0 of 62,648 |

Exchanges a second rose 11.5% at 4096 bytes and 11.7% at 16384. The burst
field read 1023 in 99.9% of 2.5 million reads during the 16384-byte run
with the property set, and 31 in 99.9% with it absent; the remainder is the
driver's setup between transfers. `tools/linklen.py` passed all nine
lengths, 65536 included, with no bad check.

The 3.126 us reference is this kernel with the property absent. It matches
the five-rung fit below; the 3.098 us figure taken for `0001` used a
different window and is not set beside it.

**The prediction was about 2.58 us** - 2.56 us of wire time plus the old
per-word gap paid once per 32 words. The measurement leaves 0.238 us a word
over wire time, about 7.6 us per 32-word burst, so the gap between bursts
is now about thirteen times the old gap between words. Two figures fit two
unknowns exactly, so this is an account and not a finding: about 0.33 us a
word was the controller's own gap and is gone, and about 7.6 us per refill
is the SDMA script waiting for an empty FIFO, writing 32 words and setting
`XCH` - the ERR009165 workaround - which a longer burst does not shorten.
**Untested.** It predicts that 16-word bursts would leave about 0.48 us a
word, and a probe on the clock line would show the gaps directly: 32 clean
words, then about 7.6 us of idle.

The coprocessor's cycles per arming did not move (755 and 808 at the two
lengths, both ways), so nothing here says whether the 104 cycles a word in
the cross-clock fit are burst-triggered. That needs the slow rungs.

The prediction as it was written: per-word time falls toward **about
2.58 us**, and the frame layer's per-word cost on the coprocessor falls too,
if it is burst-triggered work.

The burst length is readable while the link runs, in the controller's own
register at `30840000` (`CONREG`, bits 31-20). With the property set it
should read 1023 - 32 words - during a memory-access transfer, where it reads
31 today. **A per-word time that does not move with 1023 in that field
means the gap is not where this account puts it. One that does not move
with 31 in it means the patch never acted** - those are different results,
and only the register tells them apart.

Order of the run, so a failure is undone the way `0001`'s was: set the
property in the booted bank's own blob with `fdtput`, keeping the original
beside it; reboot; check the link answers; then `linklen`, then the
measurement. If the link dies, put the original blob back and reboot.

## The test of 0001, and why it failed

**Run on 2026-12-07, and the link did not survive it.** With the property
set, the controller logged `I/O Error in DMA TX` every few seconds from boot
and the coprocessor answered nothing; removing the property restored the link.
No figure was taken with the hold on. **Confirmed against the reference
manual the same day:** in master mode a cleared `SBBCTRL` bit means "only one
SPI burst will be transmitted", not "keep the line asserted". With the burst
at one word, one word goes out, the transmit side of the memory-access engine
waits on a controller that has stopped, and the transfer times out. Citations
and the redesign are under "Growing the burst is the fix"; the run is in
`docs/MEASURED.md` under 2026-12-07.

The baseline taken for it on the same image, hold off, 480 MHz core and a
12.5 MHz link: 3.316 ms per exchange at 4096 bytes and 12.831 ms at 16384,
so **3.098 us a word** from the slope.

The prediction for `0001` as it was written:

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
