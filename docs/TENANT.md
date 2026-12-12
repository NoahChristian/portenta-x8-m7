# Adding a tenant

A tenant is the code that produces this platform's data: a converter driver,
a filter, a detector. Everything around it is finished. The link, identity,
verb dispatch and coordinated reflash already work and do not need to know
what a sample is. A tenant runs on the Cortex-M7 and reaches the host by one
of two paths. `docs/ARCHITECTURE.md` shows where they sit.

## Make it yours, before the first flash

A fork that keeps this repository's key and names will flash, and the board
will accept anything this repository signs. Three things change that.

1. **Your own signing key.** Run
   `python tools/imgsign.py keygen --out <a directory outside the repository>`.
   It writes `x8update_private_key.pem`, which is never committed, and
   `update_pubkey.h`. Copy `update_pubkey.h` over `tools/update_pubkey.h` and
   commit it; the loader and `checksig` read that file. On a board that
   already pinned this repository's key, run
   `python tools/m7load.py prepare --host <host> --repin`, which pins yours
   in its place. From then on the board refuses images signed with any other
   key, this repository's included.
2. **Your own identity tokens.** `WHOAMI_APP_TOKEN` defaults to
   `portenta-x8-m7` and `portenta-x8-m4` in `shared/whoami_app.h`, and the
   M7's version string in `m7/src/main.c` begins with the same name. A host
   matching on a token takes whichever firmware answered, so two projects on
   one token read as one. Define your own, for each core, and pass it to
   `m7load.py gate` and `confirm` as `--expect-appid`, whose default is this
   repository's.
3. **Your own version line.** `FW_VERSION` is in `shared/fw_version.h`,
   one definition for both cores. Start it where your releases start.

## Pick the path

| | Slow path: the acquisition seam | Fast path: a stream |
|---|---|---|
| What crosses | a block: up to 192 samples, one provenance flag per sample set, start time and **measured** interval | numbered chunks of 4-byte words |
| Who moves it | the host asks with the `block` verb; latest block wins | the firmware fills every exchange and holds the request line while data waits |
| Measured here | 8000 samples/s: eight inputs at 1 ms a set, 417 of 417 joins contiguous over 10.31 s | 2.460 MB/s of samples at a 25 MHz link and 65536-byte exchanges, 0 check errors |
| A loss shows as | a block whose start is one block late, and the slot's `overwritten` count | a jump in the first-word index, and the stream's `dropped` count |
| Use it for | results, reductions, anything with state | raw samples at rates no 1016-byte frame can carry |

Both figures are in `STATUS.md`, with the commands that produced them. The
fast path exists on the M7 only; the M4 answers verbs through the M7 and has
no exchange of its own to fill.

## Slow path: fill the seam

1. **Write a source.** A `struct acq_source` is `start` and `fill`
   (`shared/acq.h`). `fill` calls `acq_begin`, then `acq_push` once per sample
   set with a flag, and returns the sets written. A conversion that did not
   happen is pushed as `ACQ_F_FILLED`, never skipped. `m7/src/p_adc.c`
   (`p_adc_acq_source`) is the working example; `shared/acq_synth.c` is the
   one with a known answer.
2. **Register it.** In `tenant_acq` in `m7/src/tenant.c`, replace
   `p_adc_acq_source` with yours, and set `bounds` to about half and four
   times your nominal block span. A block outside the bounds is refused and
   its time is counted as a gap. There is one source, not a table, because
   the slot holds one block.
3. **Compute anything with memory before `acq_slot_put`.** The slot is depth
   one and overwrites, so a filter run downstream of it changes its own time
   constant whenever a block is dropped.
4. **Read it on the host** with `tools/acq.py`; `tools/adcstream.py` asks for
   `block` on a timer and checks every join.

A block holds 192 samples (`ACQ_MAX_SAMPLES`): 24 sets of eight channels, 48
of four. That bound keeps every block inside one frame.

## Fast path: add a stream

1. **Let hardware fill a ring, and count what it produced.** The count is
   absolute, from the start of the run, because every loss is sized against
   it. `m7/src/adcdual.c` does this with direct memory access (DMA) and
   half-ring interrupts.
2. **Write `pending` and `drain`.** `drain(struct x8h7_builder *b)` is called
   with the builder's spinlock held and interrupts off, so it copies and
   returns; it never waits. Per chunk:
   - take `room = min(x8h7_room(b), X8H7_PEER_SUBPKT_MAX)`, and stop when it
     cannot hold the 8-byte header and one word;
   - build the header and the words in one contiguous buffer: `0xAD`, your
     kind byte, a `u16` word count, and the `u32` index of the first word,
     little-endian;
   - `x8h7_add(b, X8H7_PERIPH_UI, X8H7_OP_DATA, buf, len)`, and advance your
     read position only after it returns `X8H7_OK`;
   - when the producer is more than the ring minus a margin ahead, skip
     forward and count every skipped word as dropped;
   - when the producer passed the chunk's first word during the copy, send
     the torn kind instead of the clean one, and count it.
3. **Register it.** Add a row to `tenant_streams[]` in `m7/src/tenant.c`, and
   add your two kind bytes to the switch below it, which fails the build if
   another stream already has either. Streams drain after verb replies,
   peripheral answers and the return-path generator, so they take only the
   room nobody with a waiting reader wanted.
4. **Give it a verb**, for start, stop and the counters: a `V_` number below
   `0x80`, a handler, a row in `verb_rows` in `m7/src/verbs.c`, and the
   number in the switch below it, which fails the build on a number already
   taken. `verb_adcdual` is the model: every reply carries the counters, so
   the start and stop replies hold the whole run's accounting.
5. **Read it on the host.** On the board, read `/dev/x8h7_ui` raw and split it
   at each boundary: `A5 5A` begins a frame, `AD` plus your kind begins a
   chunk. Check index continuity, and check that produced equals delivered
   plus dropped plus left. `parse` and `continuity` in `tools/adcdual.py` do
   both, and its capture runs on the board.

## Before it runs on the board

- `python tools/selftests.py` and `python tools/linkcheck.py` pass.
- The default build is the production form. It leaves out the verbs that
  make the link or the part misbehave on purpose (`crcpol`, `flowhold`,
  `txfill`, `wdhang`), and `clk` reports without changing the rate.
  `tools/linklen.py` and the clock sweeps need them, so a bench image is
  built with `-DCONFIG_X8_BENCH_VERBS=y`. `m7/Kconfig` has the list.
- Build, sign and load through path 2 of `QUICKSTART.md`: `stage`, `flash`,
  `gate`, `confirm`. The gate is what marks an image good.
- What a tenant costs the bridged peripherals: a peripheral read waits for
  the exchange in progress, and a stream that owns a converter refuses
  Linux's reads of it while it runs (`README.md`, "What it costs").
