# Starting in the stock format: a design

**Built, and proved on both images.** Path 2 on stock 1007 passed on
2026-12-09 (`docs/MEASURED.md`, "path 2 on a stock image passes with the
stock-format startup"). This is the plan for making
path 2 work on the vendor's stock image, written 2026-12-09 and built the
same day. Where the build departed from the plan, the plan's text is kept
and the section "What was built differently" says what changed and why.
Path 2 on a stock image has since been run with it, and passed.

## The goal

The coprocessor firmware should answer the stock image's driver without that
driver changing, and still give this project's driver everything it has
today. On stock image 1007, firmware 0.2.1 runs but never answers, because
the two ends disagree on the wire format (`docs/MEASURED.md`, "path 2 on a
stock image"). If the firmware can talk to both drivers, path 2 needs no
Yocto build, which is what opens the project to someone who will not build
an image.

## What the stock driver does

Read from the vendor's published `x8h7_drv.c`, which matches the module in
image 1007, and from the device tree inside that image's kernel:

| | Stock driver | This project at its fallback |
|---|---|---|
| Exchange length | 256 bytes, always (`FIXED_PACKET_LEN`) | 256 bytes |
| Word size on the wire | 8 bits (no `bits_per_word` set) | 32 bits, most significant bit first |
| Check field | none; the buffer is zeroed after every exchange, so every byte past the frame is zero | 32 bits, in the last four bytes |
| Clock | 20 MHz (`spi-max-frequency` in the image's overlay) | 12.5 MHz |
| When it clocks | on the request line's falling edge, and when one of its own modules sends | the same |
| Header | `size`, `size ^ 0x5555` | the same |
| Subframe | peripheral byte, opcode byte, 16-bit size, data, no padding | the same |
| Largest declared payload | 248 bytes (`X8H7_BUF_SIZE - 8`) | 248 bytes at 256 (four-byte header, four-byte check field) |

Everything above the wire matches. Only the word size, the check field and
the clock differ.

## The design: two formats at one length, and the coprocessor hunts

Two formats, both 256 bytes long:

- **Format S (stock):** 8-bit words, no check field.
- **Format P (project):** 32-bit words with the check field. This is today's
  fallback state, unchanged.

The rules:

1. **The coprocessor boots in format S.** The stock driver never commands
   anything, so the boot state has to be the one it already speaks.
2. **Lengths are negotiated only in format P**, exactly as today. The check
   field is what makes negotiation safe (`shared/x8h7_xchg.h`, "Negotiation
   is safe only with the check field on"), and format S has none.
3. **At 256 bytes the coprocessor hunts between the formats.** After
   `X8H7X_IDLE_LIMIT` (8) consecutive invalid exchanges in one format, it
   arms the other for the next exchange. In format P today, such a run
   already at 256 bytes does nothing; it would now switch to format S.
4. **The revert ladder gains one rung:** any length in format P falls back to
   256 in format P (today's revert), and a run of failures there switches to
   format S. Format S switches back to format P the same way, so a host that
   speaks either one is found within about 16 exchanges.
5. **This project's driver does not change.** It starts in format P, as it
   does now. Against a coprocessor sitting in format S, its first exchanges
   fail the check; it is already at its fallback, so it keeps clocking format
   P, and the coprocessor hunts up to meet it.

**Why hunting is safe here when two meeting points were not.** The 2026-12-03
failure in `docs/PROTOCOL.md` was two different lengths. The peripheral is
armed for an exact count, so nothing completed, and nothing could be tested.
Here both formats move the same 2,048 clocks, so every exchange completes in
either format, and each format is judged on live traffic. That is why only
the format hunts and never the length.

### What counts as valid in format S

Format S has no check field, so the test is structural, and all five parts
must hold:

1. The header is all zero (the stock driver's idle frame), or `size ^ 0x5555`
   equals the check half.
2. `size` is at most 248.
3. The subframes walk to exactly `size`.
4. Every byte from the end of the frame to the end of the 256 is zero. The
   stock driver zeroes its buffer after every exchange, so this always holds
   for real stock traffic.
5. Nothing else is required: no stamp and no announcement.

Part 4 is what keeps format P traffic from passing as format S. A format P
exchange carries its check field in the last four bytes, which are zero only
once in about 4 billion exchanges. Read as format S, a format P header also
lands with its bytes reversed within each word, and the empty format P header
then reads as size `0x5555`, which part 2 refuses.

## What changes on each end

**The coprocessor:**

- The arming already stops the peripheral before every exchange
  (`m7/src/x8h7_slave.c`), and that is the only time the word size and the
  check-field enable may change, so a format switch rides on an arming that
  happens anyway. The arming descriptor gains the format; its length becomes
  a count of the peripheral's data frames (256 in format S, 63 words plus the
  check word in format P), with the unit in the field's name.
- **The memory-transfer engines are set up once, for 4-byte elements.**
  Either the peripheral's data packing keeps them at 4 bytes in format S
  (four 8-bit frames per access, in wire order), or the engines are
  reconfigured at a format switch. Packing touches only the arming and is the
  first choice; the reference manual's conditions on the queue threshold have
  to be checked before it is relied on.
- The completion handler's short-exchange count is in data frames, so its
  comparison has to be made per format. A count in one unit read as another
  is the fault the comments in `m7/src/x8h7_slave_thread.c` record most
  often, so the new field carries its unit in its name.
- Format S frames carry no stamp (`0x22`) and no announcement. The stock
  driver would skip them, as it skips every peripheral it has no handler
  for, but they would spend the 248-byte budget. The announcement goes out on
  the first format P exchange instead, which is where this project's driver
  expects it.
- **Rules the stock parser imposes on every format S frame**, because it
  trusts what it receives:
  - **Never a zero-size subframe.** The stock parser stops at one, so every
    subframe after it would be lost.
  - **The declared size must equal the subframes' total exactly.** Its
    counter is a 16-bit unsigned value, so a mismatch wraps it, and the
    parser reads past its 256-byte buffer.
  - Both already hold for the frame builder in `shared/x8h7.c`. A self-test
    has to assert them for format S.
- New counters: format switches in each direction, and exchanges seen in
  each format.

**This project's driver:** no change is needed. An optional `stock_format`
module parameter, which clocks format S at 256 bytes, would let format S be
tested on path 3's image without writing a stock image to the board.

**Tools and documents:**

- `tools/linkpair.py` asserts that each end's boot state is the fallback
  state. That becomes: the coprocessor's format P constants equal the
  driver's fallback, and its format S constants equal the stock driver's
  values, which are recorded with their source.
- `docs/PROTOCOL.md`, "The fallback is one state", becomes two formats at one
  length, with the argument above.
- QUICKSTART's path 2 section, once it passes.

## What was built differently

- **Format S frames keep the stamp.** The frame builder adds it first in
  either format. The stock driver skips its peripheral (`0x0B`) as it skips
  every peripheral it has no handler for, so it costs 6 of the 248 bytes (a
  4-byte subframe header and 2 bytes of data) and nothing else. Leaving it
  out would have put a format test inside the builder for those 6 bytes.
- **The announcement is sent again on every switch into format P**, rather
  than held back until the first format P exchange. The coprocessor cannot
  know at boot which format it will end in, so the boot announcement goes
  out in format S, where this project's driver cannot read it, and is
  marked due again when the switch lands (`x8h7_link_now_project` in
  `m7/src/main.c`).
- **The coprocessor asks for exchanges while the format is in doubt.** The
  hunt advances only on exchanges, and a driver in the other format clocks
  only when asked. After an invalid exchange the coprocessor raises the
  request line, within a budget of
  `2 * (X8H7X_SETTLE_LIMIT + 2 * X8H7X_IDLE_LIMIT)` that a valid exchange
  refills, so nothing on the other end can keep it asking forever
  (`m7/src/x8h7_slave_thread.c`, "Asking for exchanges while the format is
  in doubt").
- **The counters are different.** The coprocessor's `stats` verb reports
  `link_format`, `to_stock`, `to_project`, `format_programmed` (times the
  peripheral was reprogrammed for a format), `stock_invalid` (format S
  exchanges that failed the structural test) and `hunt_solicits`. Exchanges
  per format were not added: `stock_invalid` and the switch counts answer
  the questions they were for.
- **The switch takes effect one exchange late.** It is staged by the eighth
  invalid exchange and applied when the next one is set up, which is already
  clocking. So a hunt from format S to format P counts 9 invalid exchanges,
  not 8.
- **`tools/linkpair.py` reads the format S width out of `apply_format` in
  `m7/src/x8h7_slave.c`**, and checks it against the stock driver's 8 bits
  and the format S length against the fallback; a planted 16-bit width in
  its self-test is refused.

## The clock

The stock overlay asks for 20 MHz; this project's fallback is 12.5 MHz,
chosen as the fastest clean rate at a 32 MHz core clock, while 25 MHz failed
there. The coprocessor is the peripheral and cannot choose the rate, so
format S has to be serviced at 20 MHz at whatever core clock it boots at.
That has not been measured. If it fails at slower core clocks, the firmware
has to stay at a fast core clock while in format S.

## Mixed versions

| Coprocessor | Linux driver | Result |
|---|---|---|
| New | stock | format S from boot |
| New | this project's | hunts up to format P within about 8 exchanges after boot |
| 0.2.x | stock | fails, as measured; the revert restores the vendor firmware |
| 0.2.x | this project's | works, as today |

## Risks

- **The structural test is weaker than a check field.** Corruption that
  keeps the header, the walk and the zero tail intact is delivered in format
  S. That is the stock driver's own exposure today, not a new one, but it
  means format S is for compatibility, not for this project's own traffic.
- **A repeated frame is not caught in format S.** The stamp is the fix for
  the coprocessor resending a frame Linux already took, and format S has no
  stamp. The repeat was only ever seen with the core halted by a debugger.
- **The hunt can oscillate** when neither format validates, for example at a
  clock the core cannot service. Each switch costs exchanges, not a stall,
  and the switch counters make it visible. `shared/x8h7_hunt_selftest.c`
  measures it on the emulator: under noise the format switches once every 8
  exchanges, every exchange is still armed, and nothing is delivered.
- **A thread that falls behind can make the hunt oscillate by itself.** A
  switch comes into force before the thread has judged the exchanges
  clocked in the old format, so their failures count against the new
  format. With a backlog of L exchanges, L + 1 of them land there, and at a
  backlog of 7 the new format is abandoned before any exchange in it is
  judged, whatever the peer speaks. The firmware's ring is at most 4 deep
  (`rx_carve_plan`), so the backlog stays at 4 or less, and the hunt
  self-test fails if the ring depth or the run limit moves until the two
  meet.
- **The extra 7.5 MHz** is unmeasured, as above.

## How it would be proved

1. **Self-tests in `shared/`:** the format S validity test (all five parts,
   including the reversed format P header and a nonzero tail); the hunt in
   both directions; the ladder from a long length down to format S; the
   stock parser's two rules on built frames.
   Since 2026-12-10, also the hunt driven by frame bytes
   (`shared/x8h7_hunt_selftest.c`): a peer sending whole exchanges in format
   S, in format P, or noise, each judged in the format armed for it, at
   every backlog from 0 to 8 exchanges.
2. **The emulator job** runs them.
3. **On path 3's image:** linkcheck and linklen, to show format P is
   unchanged. Then the driver's `stock_format` parameter: the gate in
   format S, and the coprocessor's switch counters rising by exactly one
   each way when it is toggled.
4. **Path 2 on stock 1007 again:** back up and restore through
   `docs/RECOVERY.md`; `prepare`, `stage`, `flash`, then `gate` must pass, then
   a reboot, then one read through each vendor peripheral module.

Steps 3 and 4 each need a coprocessor flash; step 4 also needs the boot
switches and the whole-device backup and restore again, about an hour and a
half at the board.
