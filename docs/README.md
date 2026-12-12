# How the project is put together

The map of the tree: the platform decision, how the pieces talk, the one
procedure that has to be done in order, and where every document and tool
lives. Paths are relative to the repository root. The pitch and its cost are
in the root `README.md`; progress is in `STATUS.md`.

## Zephyr, not Mbed

Arduino's supported path for this board's Cortex-M4 is Mbed. This project
targets Zephyr instead, and **there is no Zephyr board definition for the
Portenta X8 from any source** — upstream Zephyr has the Portenta H7, and
Arduino's Zephyr core does not list the X8.

That is a gap to fill rather than a wall: it is the same STM32H747 silicon, so
the work is a board definition derived from the H7's, with the 112-pin AI
package pin control and this board's flash layout.

It is worth the detour for a reason beyond preference. A Zephyr Cortex-M7
firmware is an independent implementation of a documented wire protocol rather
than a fork of Arduino's GPL-licensed bridge firmware, so the whole tree stays
MIT. **It is not clean-room**: the copyleft works have been read, for the
protocol constants and for the far end's behavior, and `docs/PROVENANCE.md`
records which and what was taken rather than claiming nobody looked. What it
costs - the bridged peripherals Linux gives up - is in the root `README.md`.

## How the pieces fit

The inter-chip link already exists and is worth using rather than replacing.
The i.MX is the serial peripheral interface (SPI) master, the STM32 is the
slave, and Linux kernel modules demultiplex a small framed protocol into
ordinary Linux devices. One of those modules exposes a generic byte pipe at
`/dev/x8h7_ui`, and the application protocol rides that pipe.

The plan was to need no kernel work at all, and that did not hold. The
vendor's bridge driver grew 30 patches - header validation, the check field,
runtime length negotiation, flow control, timing counters and a clean unload
among them - and was then replaced by this project's own MIT modules in
`kernel/x8h7_host/`, which keep its interface. The controller's driver carries
two patches from `kernel/spi-imx/`. The operating-system image is built from this tree,
with every change to the fetched layers in this project's layer `kernel/meta-portenta-x8-m7`;
`kernel/README.md` has how.

The application protocol rides inside that byte pipe. The pipe gives no message
boundaries of its own, so frames self-delimit:

```
A5 5A | type | len | payload (len bytes) | CRC16
         len = 0xFF escapes to a 16-bit extended length
```

Four properties together are what make this extensible without a flag day:
`len` counts the bytes between header and cyclic redundancy check (CRC) so an
unknown frame type is skippable rather than fatal; resync shifts one byte
rather than discarding the buffer; an inter-frame idle timeout bounds a partial
frame; and unknown types are counted rather than dropped silently.

Full detail, including the verb table and the acquisition seam, is in
`docs/PROTOCOL.md`.

### Changing the exchange length, and why the order matters

The link moves a fixed number of bytes per exchange, and **both ends must be
set to the same number at every instant** — the coprocessor arms its transfer
for exactly that many and Linux clocks exactly that many. The number is
negotiable at runtime between 256 and 65536, in multiples of four, and
`tools/linkcheck.py` asserts the arithmetic at every length in the ladder.

It cannot be handshaked. The coprocessor has to be armed at the length Linux
will clock, and it cannot know whether its acknowledgment arrived, so no
message makes the switch atomic. What makes it recoverable instead is that
both ends independently fall back to **256**, a constant every build of both
sides has always known, so having lost each other they meet again.

```sh
# 1. the coprocessor first, over the byte pipe
python tools/x8link.py <host> exch 2048

# 2. then Linux, immediately after
echo 2048 | sudo tee /sys/module/x8h7_drv/parameters/exchange_bytes

# 3. confirm from the coprocessor's own counters, not from the commands
python tools/x8link.py <host> wire        # exchange_bytes, size_reverts, stalls
```

- **That order, not the reverse.** Between the two steps the ends disagree and
  a few exchanges fail, which is expected and is why the fallback tolerates a
  short run rather than firing on the first one.
- **The reply to `exch` is not an agreement.** It says the coprocessor
  accepted the number and will arm it; it cannot say Linux is clocking the
  same one.
- **Keep the check field on.** With `crc_enable=0` a mismatched length can
  still present a plausible header at the start of each exchange, so the
  disagreement is not reliably detected. The check field spans the whole
  exchange and is what notices.
- **If the link goes quiet**, write 256 to `exchange_bytes`: that is where the
  coprocessor will have gone on its own, and it is the one length that needs
  no agreement to reach.
- `tools/linkpair.py` asserts that the two ends' fallback, idle limit, boot
  default and ceiling still match. They live in different trees with no shared
  header, and the boot default matters most: a disagreement there is
  mismatched from the first exchange, with nothing to fall back *from*.

## The documents

| File | What belongs in it |
|---|---|
| `docs/ARCHITECTURE.md` | one page: what runs where, the layers on the link, how each part is updated |
| `docs/TENANT.md` | one page: adding a tenant, through the acquisition seam or the fast path |
| `docs/notes/` | the reasoning and history moved out of the firmware's comments, one file per source, each heading cited by a comment in that source |
| `STATUS.md` | what is done and what is not, one row per claim, each backed by `docs/MEASURED.md` |
| `docs/PLAN.md` | the staging, and what the measurements changed about it |
| `docs/MEASURED.md` | observed here, with the command that produced it |
| `docs/measured/` | what the tools write: the per-rung tables, `sweep_log.csv` (always appended), `length_gate.csv` and the 2026-12-01 sweeps |
| `docs/LICENSING.md` | where the license boundary falls, and why |
| `docs/HOST_DRIVER_REWRITE.md` | scope, built 2026-12-08 as `kernel/x8h7_host/`: replacing the patched vendor modules with an MIT-licensed host driver |
| `docs/STOCK_STARTUP.md` | design, built in 0.2.3 and proved on stock 1007: booting in the stock driver's wire format so path 2 works on a stock image |
| `docs/HARDWARE_FROM_MANUAL.md` | read from a datasheet, never seen on hardware |
| `docs/timing.md` | what governs the link's clock: both parts' published figures, the single edge-to-edge budget they compose into, what each achievable rate costs, and why the rate in use is outside a published number and works |
| `docs/PROTOCOL.md` | frame format, verb table, acquisition seam |
| `docs/returnpath.md` | the coprocessor-to-host direction, which the whole recorded envelope was swept without driving: the counting pattern and its reader, the measured per-exchange build cost, and the traced sequence by which no length above the fallback survives traffic on it |
| `docs/OTA.md` | updating both halves of the board, what the image can and cannot do, and the decision the Linux side needs |
| `docs/JOURNAL.md` | the running log — wrong turns, and the order facts arrived in |
| `acronyms.md` | the glossary, and the list `tools/acrocheck.py` reads |

Moving a fact up that ladder means **deleting it from the page below**, not
copying it. A fact has exactly one home, and which page it is on is a statement
about how much it has been trusted.

## Tools

| File | What it does |
|---|---|
| `shared/acq.{h,c}` | the acquisition seam — blocks, provenance, the depth-one slot |
| `shared/acq_synth.c` | a synthetic source, so the seam runs before a converter exists |
| `m7/src/tenant.{h,c}` | the fast path: the table of streams drained into every exchange |
| `shared/linkframe.{h,c}` | the frame library — one implementation, three targets |
| `tools/linkframe.py` | host mirror of it, checked against the C byte for byte |
| `tools/acq.py` | host block reader, checked against the firmware's own blocks |
| `tools/test_acq.py` | proves the block reader; no hardware needed |
| `tools/test_linkframe.py` | proves the frame library; no hardware needed |
| `tests/linkframe/` | runs the C selftest on a simulated Cortex-M |
| `tools/bringup.sh` | runs on the board, read-only, prints the Stage 1 facts |
| `tools/probe.py` | host side: pushes and runs the above over USB or the network |
| `tools/x8link.py` | host client: verbs, identity, major negotiation |
| `tools/test_x8link.py` | proves the client against the firmware's own output |
| `tools/linkbench.py` | the link cadence measurement, with die temperature |
| `tools/linktable.py` | the exchange length by link clock table, with a check-error count in every cell; drives `linktable_board.py` on the board and fits the clock-dependent and clock-free parts apart |
| `tools/crctable.py` | generates the frame checksum's lookup table from the polynomial, and `--check` asserts the committed table against it from outside the build |
| `tools/linkfill.py` | reads the coprocessor's counting pattern on the return path and reconciles it against the generator's own byte total, since the pattern is eight bits wide and sizes a loss only modulo 256; `--ladder` walks the lengths with it armed and `--idle` holds each length with nothing driving it, which is what tells a length that fails from traffic that fails on it |
| `tools/board/linkfill_board.py` | runs on the board: arms, captures and disarms on one descriptor, so the generator is never running with nothing reading |
| `docs/measured/measured_<N>MHz.md` | **rewritten by `tools/linktable.py` on every run, one file per coprocessor core clock**: clock, processor idle on each core, packet size, drops, both die temperatures and the check errors for one sweep. A snapshot, not a history — the history is `docs/measured/sweep_log.csv`, which is always appended, and `docs/MEASURED.md`. `sweep_results.md` is the last run written under the single-file name, 2026-12-01, kept because `docs/timing.md` argues from it |
| `tools/board/x8relay_board.py` | runs on the board: one request and response against the byte pipe, with a bounded read, because the driver's own read ignores a non-blocking open |
| `tools/board/x8m7frame_board.sh` | runs on the board: reads the bus, frame, verb and output counters either side of one write, so a request that goes unanswered says which handoff lost it |
| `tools/board/x8m7rate_board.sh` | runs on the board: provokes a known number of transfers and reads the completion counter either side, so the completion rate is a measurement |
| `tools/acrocheck.py` | the abbreviations gate |
| `tools/x8image.py` | the local image store: fetch, keep, verify and apply as separate verbs, so a specific image can be pinned |
| `tools/x8state.py` | captures the board's configuration and restores it onto a fresh image; never captures a key, and `verify` re-reads a stored bundle against its own manifest |
| `tools/imgsign.py` | signs a coprocessor image and checks one; the per-core magic is inside the signed hash |
| `tools/ecdsa_p256.py` | verifies a P-256 signature with the standard library alone, because the board has no crypto package |
| `tools/m7load.py` | the Cortex-M7 loader: preflight, prepare, stage, flash, health gate, confirm, revert, and a rehearsal of every refusal; works on the vendor's stock image as well as this project's |
| `tools/x8bank.py` | the two-bank Linux update: layout, the 66 table bytes, the bank artifact, bank write with read-back, trial boot, confirm, revert |
| `tools/uEnv.x8bank.txt` | the loader configuration that selects a bank and counts boots; defaults to today's boot. Installed via `x8bank.py uenv`, which strips what the loader may not tolerate |
| `tools/statusd.py` | runs on the board: a read-only status page, and the same facts as a `whoami` report |
| `tools/x8status.service` | the unit that runs it, unprivileged |
| `tools/x8status.avahi.service` | advertises the page over multicast DNS, so it is found by name |

