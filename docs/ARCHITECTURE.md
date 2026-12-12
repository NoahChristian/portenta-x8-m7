# Architecture

One page: what runs where, the layers data crosses, and how each part is
updated. Why each piece is the way it is lives in the documents this page
points to, and in `docs/notes/`, which holds the reasoning moved out of the
firmware's comments.

## What runs where

```
 i.MX 8M Mini, Linux (4 x Cortex-A53)          STM32H747
 +---------------------------------+          +----------------------------+
 | x8h7_host modules, this project |  serial  | Cortex-M7, Zephyr, MIT     |
 |   /dev/ttyX0, iio, can, gpio,   | <======> |   link transport           |
 |   rtc, pwm      <- bridged      |  link    |   peripheral handlers      |
 |   /dev/x8h7_ui  <- byte pipe    |  i.MX is |   frames, verbs, whoami    |
 | tools: m7load, x8bank, statusd  |  master  |   acquisition seam         |
 | OpenOCD over GPIO = debug port  | -------> |   fast-path streams        |
 +---------------------------------+  flash   +-------------+--------------+
                                                            | inter-core channel
                                              +-------------+--------------+
                                              | Cortex-M4, Zephyr          |
                                              |   verbs 0x80-0xBF          |
                                              +----------------------------+
```

Linux owns both STM32 flashes: it writes them over serial wire debug (SWD),
driving the debug pins from its own general-purpose input/output (GPIO) lines,
so no probe or cable is needed.

## The layers on the link

| Layer | Where | What it guarantees |
|---|---|---|
| Exchange | `m7/src/x8h7_slave*.c`, `shared/x8h7_xchg.*`, `kernel/x8h7_host/`, `kernel/spi-imx/` | both ends clock the same length, 256 to 65536 bytes in multiples of four, with a check field over the whole exchange; both fall back to 256 on their own |
| Superframe | `shared/x8h7.*` | subframes, each tagged with a peripheral identifier and an opcode |
| Peripherals | `m7/src/p_*.c`, `m7/src/periph.c` | identifiers `0x01`-`0x07` answered as the vendor firmware did, so Linux keeps the same devices. On this project's image they are served by its own driver, `kernel/x8h7_host/`; on the vendor's stock image, by the vendor's driver, because the firmware starts in that driver's wire format (`docs/STOCK_STARTUP.md`) |
| Byte pipe | identifier `0x0A`, `/dev/x8h7_ui` | bytes in order, with no message boundaries |
| Frames | `shared/linkframe.*`, `tools/linkframe.py` | `A5 5A`, type, length, payload, checksum; an unknown type is skipped and counted |
| Verbs and identity | `shared/linkverb.*`, `shared/whoami_*`, `m7/src/verbs.c` | a table of verbs with their authorization beside them; `whoami` at every version |
| Data | `shared/acq.*`, `m7/src/tenant.*` | blocks through the seam, or numbered chunks straight into each exchange; `docs/TENANT.md` |

Requests `0x80`-`0xBF` cross the inter-core channel to the M4
(`shared/m4route.h`, `m7/src/m4link.c`, `m4/src/`), and its replies come back
the same way. The wire formats are `docs/PROTOCOL.md`; the link's clock budget
is `docs/timing.md`; the return direction is `docs/returnpath.md`.

## How each part is updated

| Part | Tool | Safety |
|---|---|---|
| M7 image | `tools/m7load.py` | signed per core, staged and hashed, written by OpenOCD on the board, read back, gated by the firmware answering `whoami`, reverted at the next boot unless confirmed |
| M4 image | same signing, bank 2 | `tools/imgsign.py` |
| Linux | `tools/x8bank.py` | two root filesystems, `p2` and `p3`, a trial boot counted by the loader, automatic revert; shared data on `p4` at `/data` |
| Board configuration | `tools/x8state.py` | captured and restored onto a fresh image, never a key |

`docs/OTA.md` covers updating both halves; `docs/RECOVERY.md` covers what to
do when Linux does not boot.

## The source tree

| Directory | Holds |
|---|---|
| `m7/`, `m4/` | each core's Zephyr application |
| `shared/` | standard C with no allocation, clock or input/output, compiled for both cores and tested on the host |
| `boards/` | the Zephyr board definition for this board, which existed nowhere |
| `kernel/` | the Linux image build and the driver patches |
| `tools/` | host and board tools, each with a `--selftest` that `tools/selftests.py` runs |
| `tests/` | the C selftest on an emulated Cortex-M |
| `docs/` | measurements (`MEASURED*.md`, `measured/`), design, and `notes/` |
