# ADC1 and ADC2 together, streamed to the host: the top transfer rate

Measured 2026-12-08 with `python tools/adcdual.py --host H --sizes 65536
--clocks 12500000,16700000,25000000 --smp 7,6,5,4,3,2,1,0 --seconds 3`.

Terms, in the order they first appear:

- **ADC**: analog-to-digital converter. ADC1 and ADC2 are the coprocessor's
  pair that shares one clock and one trigger.
- **dual regular simultaneous mode**: one start converts on both at once,
  continuously. Each completed **pair** is one 32-bit word: ADC1's 16-bit
  reading from A0 (PF11) in the low half, ADC2's from A1 (PA6) in the high.
- **DMA**: direct memory access. One DMA channel copies every pair into a
  128 KiB ring in uncached memory, so the processor touches no sample until
  it sends it.

## Conditions

- Firmware 0.2.0, image `a1763322`, gated and confirmed; `tools/linklen.py`
  passed 9 of 9 lengths in both directions on this image the same day.
- Coprocessor core clock 480 MHz. Converter clock 16.0 MHz, worked out from
  the slowest point: 19.5 thousand pairs/s × (810.5 + 8.5) cycles a 16-bit
  conversion. The fastest point confirms it: 1.5 + 8.5 = 10 cycles gives
  1.600 million pairs/s, exactly as measured.
- Exchanges of 65536 bytes, 3 s a point.
- Inputs A0 and A1 unconnected. The values are not the subject here; the
  count and the order of every pair are.

## Columns and units

- `link_MHz`: requested link clock in megahertz. The clock actually reached
  is lower; see `measured_480MHz.md`.
- `smp_cyc`: sampling time in converter clock cycles.
- `kpairs/s`, `ksamp/s`: thousands of pairs, and of samples (two a pair),
  **produced** per second by the converters. Counted from the DMA engine's
  half-ring interrupts and its remaining-length register, over the
  coprocessor's own cycle counter between the start and stop commands.
- `produced`, `delivered`, `dropped`: pairs over the run. **Dropped** pairs
  were skipped on the coprocessor because the converters outran the link
  and the ring was about to be overwritten. They are never sent, and they
  are counted.
- `sample_MB/s`: megabytes per second (10^6 bytes) of sample data
  **delivered**, four bytes a pair, over the same window. `wire_MB/s` adds
  the 8-byte header in front of each chunk.
- `chk_bad`: frame check-field errors counted by the host's driver during
  the window.
- `verdict`: `lossless` means no pair dropped, no chunk overwritten while it
  was being copied, no converter overrun, every chunk index contiguous as
  received, and pairs received on the host equal to pairs the coprocessor
  says it delivered. Every row, dropped or not, met the last two: no pair
  the coprocessor sent was lost on the link.

## Result

```
  length  link_MHz  smp_cyc  kpairs/s  ksamp/s   produced  delivered    dropped  sample_MB/s  wire_MB/s  chk_bad  verdict
   65536     12.50    810.5      19.5     39.1      60541      59636          0        0.077      0.078        0  lossless
   65536     12.50    387.5      40.4     80.8     127069     125198          0        0.159      0.161        0  lossless
   65536     12.50     64.5     219.2    438.4     670576     660447          0        0.863      0.870        0  lossless
   65536     12.50     32.5     390.2    780.5    1198014    1052363     119150        1.371      1.382        0  119150 pairs dropped
   65536     12.50     16.5     640.0   1280.0    1965451    1052371     874976        1.371      1.382        0  874976 pairs dropped
   65536     12.50      8.5     941.2   1882.4    2889590    1052382    1785159        1.371      1.382        0  1785159 pairs dropped
   65536     12.50      2.5    1454.6   2909.1    4466614    1052404    3338337        1.371      1.382        0  3338337 pairs dropped
   65536     12.50      1.5    1600.0   3200.0    4912813    1052404    3777818        1.371      1.382        0  3777818 pairs dropped
   65536     16.70    810.5      19.5     39.1      59777      59072          0        0.077      0.078        0  lossless
   65536     16.70    387.5      40.4     80.8     123667     122209          0        0.160      0.161        0  lossless
   65536     16.70     64.5     219.2    438.4     671897     663975          0        0.866      0.873        0  lossless
   65536     16.70     32.5     390.2    780.5    1200157    1186040          0        1.543      1.555        0  lossless
   65536     16.70     16.5     640.0   1280.0    1949615    1343792     574300        1.765      1.778        0  574300 pairs dropped
   65536     16.70      8.5     941.2   1882.4    2868553    1343802    1482335        1.764      1.778        0  1482335 pairs dropped
   65536     16.70      2.5    1454.6   2909.1    4432400    1343820    3028493        1.764      1.778        0  3028493 pairs dropped
   65536     16.70      1.5    1600.0   3200.0    4876769    1343824    3466660        1.764      1.778        0  3466660 pairs dropped
   65536     25.00    810.5      19.5     39.1      59546      59041          0        0.077      0.078        0  lossless
   65536     25.00    387.5      40.4     80.8     123176     122132          0        0.160      0.162        0  lossless
   65536     25.00     64.5     219.2    438.4     668478     662805          0        0.869      0.876        0  lossless
   65536     25.00     32.5     390.2    780.5    1185095    1174986          0        1.548      1.560        0  lossless
   65536     25.00     16.5     640.0   1280.0    1955686    1878062      52622        2.458      2.478        0  52622 pairs dropped
   65536     25.00      8.5     941.2   1882.4    2875453    1878072     964540        2.459      2.478        0  964540 pairs dropped
   65536     25.00      2.5    1454.6   2909.1    4444727    1878090    2520443        2.458      2.478        0  2520443 pairs dropped
   65536     25.00      1.5    1600.0   3200.0    4886320    1878095    2958234        2.460      2.479        0  2958234 pairs dropped

TOP TRANSFER RATE  2.460 MB/s of samples (614978 pairs/s delivered), at 65536 bytes an exchange, 25.00 MHz link, sampling 1.5 cycles
TOP LOSSLESS RATE  390248 pairs/s = 780495 samples/s, at 65536 bytes, 25.00 MHz link, sampling 32.5 cycles
```

## What it shows

- **The link sets the ceiling, and it is flat once reached.** At each link
  clock the delivered rate stops rising as soon as the converters produce
  more than it can carry, and stays put within 0.001 MB/s from there to the
  fastest sampling: 1.371 MB/s at 12.5 MHz, 1.764 at 16.7, 2.460 at 25.
- **Top transfer rate: 2.460 MB/s of samples**, 615 thousand pairs/s,
  1.23 million samples/s, at 25 MHz with no check errors.
- **Top lossless rate: 390 thousand pairs/s, 780 thousand samples/s**, at
  32.5 cycles. That holds at 16.7 and at 25 MHz. The next code up, 640
  thousand pairs/s (2.56 MB/s of samples), exceeds even the 25 MHz ceiling,
  and dropped 52622 of 1.96 million pairs. A continuous rate between those
  two would need a sampling time this part does not offer: the codes jump
  from 32.5 cycles to 16.5.
- **Nothing the coprocessor sent was lost.** In every row the pairs received
  equal the pairs delivered, the index jumps add up exactly to the dropped
  count, and the driver counted no check errors. Every loss in the table
  happened on purpose, at the source, and was counted there.
- At 12.5 MHz this stream moved 1.382 MB/s including its chunk headers. The
  return-path generator's counting pattern moved 1.416 MB/s of payload at
  the same length, link clock and core clock (`STATUS.md`). The 2.4% between
  them is not accounted for here: the 8-byte chunk headers are already in
  the 1.382, and the two were measured on different images and days.
