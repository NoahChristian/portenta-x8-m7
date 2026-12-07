# Portenta X8 - M7 Interface — a compute-on-every-core acquisition platform

## The problem this exists to solve

The Portenta X8 carries two processors and four programmable cores, and ships
in a configuration that uses one of them for application code.

An NXP i.MX 8M Mini runs Linux on four Cortex-A53 cores and has a Cortex-M4 of
its own. An STMicroelectronics STM32H747 sits beside it with a 480 MHz
Cortex-M7 and a 240 MHz Cortex-M4. In the stock arrangement the M7 runs
Arduino's bridge firmware, whose job is to present the STM32's peripherals to
Linux as kernel devices; user sketches go on the slower M4; and the i.MX's own
M4 is not wired up at all.

So the fastest microcontroller unit (MCU) core on the board forwards messages,
and the application runs on the slowest.

This repository builds the inverse split:

| Core | Stock role | Role here |
|---|---|---|
| 4 x Cortex-A53, Linux | everything | aggregate, store, report, own both MCU flashes |
| Cortex-M7, 480 MHz | peripheral bridge | acquisition and signal processing |
| Cortex-M4, 240 MHz | user sketch | hard real time |
| i.MX Cortex-M4 | unused | unresolved — see `docs/MEASURED.md` |

**The two columns are exclusive — one or the other, never a mixture.** In the
stock arrangement both STM32 cores belong to Arduino's ecosystem: the M7
operates the STM32's own peripherals on Linux's behalf and ferries the M4's
data across the link, and the M4 runs the sketch. Here both belong to ours. So
the cores change role together, and the choice is of a whole arrangement
rather than of a role per core.

**That exclusivity is a consequence of the Zephyr decision below, not a
property of the board.** A middle arrangement exists: fork Arduino's firmware,
keep every peripheral handler, and add application opcodes beside them, so the
M7 bridges and computes at once. It was declined because that firmware's
license would then govern the whole M7 image. Once the M7 is Zephyr instead,
nothing answers the vendor peripheral identifiers and no Mbed sketch has an
inter-core channel to reach, which is what removes the middle.

**Only what is worth sending crosses the link.** Versions are held together by
a `whoami` handshake, and because Linux owns the flash of both STM32 cores over
serial wire debug (SWD), a version mismatch is repaired rather than merely
refused.

## What this is, and what it is not

**It is a template taken to proof of concept.** The transport, identity,
dispatch and coordinated-reflash layers are the product. Later projects clone
this and drop a tenant into the acquisition seam.

The demonstration tenant is a high-resolution streaming acquisition platform: a
24-bit simultaneous-sampling converter on the M7, streaming continuously, with
the reduction boundary placed where measurement says it belongs rather than
where it was guessed.

**It is not a finished instrument.**
Nothing here controls what it measures. The line is between
*measuring* and *acting on what is measured*, and this repository stays on the
measuring side of it.

## Status

Nothing in this table may be taken on faith; each row is claimed only once
`docs/MEASURED.md` carries the capture that proves it.

| | |
|---|---|
| Repository scaffolding and gates | done, each gate proved to fire |
| Board identity captured | done, over secure shell on Ethernet |
| i.MX M4 availability settled | done — kernel ready, device tree not |
| Both probe transports proved on hardware | done — debug bridge and secure shell |
| Link cadence measured | done — 2380 exchanges/s, no throttling |
| Stock firmware self-reflash proved | done — erase, write, verify, reset; Linux never restarted |
| Zephyr board definition for this board | done — both cores build; none existed anywhere |
| Acquisition seam | done — four invariants, each proved |
| Host client and block reader | done — both checked against firmware output |
| M4 firmware | builds — layers wired |
| M7 firmware | builds, flashes, and **runs** — our own Zephyr image, not a fork of the vendor's |
| The inter-chip transport, our side | **done — every exchange the application processor offers completes, measured at 100% against its own byte counter.** Single-phase, completion-driven, with valid frames received in both buffer sets |
| Replies to the bridged peripherals | **done** — `0x09` answers our own version string 10 of 10 and the part's unique identifier, and a framed request round-trips through the `0x0A` byte pipe. Three defects sat above the working transport, all in the queueing: a request line released while a built reply still waited to be clocked, an outbound queue sized to one exchange where an answer is 258 bytes, and an answer that had to be split across exchanges because the driver accepts 248 bytes of declared payload |
| The health gate | **passes** — `whoami` read off the board reports `appid 'portenta-x8-m7 fw 0.1.0'`, which only our firmware can produce. The gate is the only thing that may mark an image good, and it did not pass until the firmware actually answered |
| What is still open | **Not a document, as of 2026-12-05.** `docs/NEXT.md` was deleted: 958 lines, two thirds settled, two defects the tree had already fixed presented as live, and three items written one afternoon were stale by that evening — one refuted by an instrument built the same day. Checked against the code, one of three defect items survived. What replaces it is `tools/linkgaps.py`, which names every claim this project has **not exercised** and is printed by `tools/linkcheck.py` — the gate that must pass before any flash, so every flash reads the list. It is loud, not blocking: a gap is work not yet done, and a gate that refused a flash over one would be bypassed on the first flash anybody needed. Its selftest refuses an entry that describes itself as closed, which is the rot that killed the document. Live work sits beside the code; measurements are dated in `docs/MEASURED.md`; intent is in `docs/PLAN.md` |
| Where the two systems live, and why there is no "bank 1" | `p1` is the shared boot partition (kernel, device tree, boot script, loader environment). The two root filesystems are **`p2`** at sector 196608 and **`p3`** at sector 8585216, 4 GiB each, with `p4` a 6.5 GiB shared data partition. They are named after their partition numbers because that number is what the loader stores in `rootpart` and what the kernel mounts — renumbering them from 1 would put a translation between what a person says and what is stored, which is the off-by-one that has cost this project time more than once |
| The removable card | **present and unused.** It was needed once, to boot from while the internal storage was repartitioned, and nothing references it now: no mount, no `fstab` entry, and the loader points at the internal device throughout (`rootdev 2`, `mmcdev 2`, `devnum 2`). It can be removed |
| The inter-chip link | **working** — 10 of 10 attribute reads answered, framed packets parsed with correct checksums, 0 out-of-sync errors, and a live reading out of the bridged analog input |
| Why it carried nothing for days | the shipped driver was right all along: the coprocessor arms a 256-byte transfer, which is what that revision sends. The earlier diagnosis read the protocol document and inverted the fix. What was missing is that **the coprocessor has its own reset line, so rebooting Linux leaves a desynchronized link desynchronized** — it survived two banks and several reboots |
| Keeping it working | done — a boot-time unit resets the coprocessor when the link is silent and verifies it answers afterwards. Proved on a reboot: the link came up silent and the unit repaired it, needing two resets, so the retry limit is three |
| Flashing the coprocessor | done, **with no Linux downtime** — erase, write and verify from the application processor over the debug port in 9 s, while the bridge driver stayed loaded: uptime unbroken, 9 modules loaded, 0 oopses, services up. No probe, no cable, no jumper |
| The flow control line | wired, claimed and **never used** — the driver reads it once at probe under a comment calling itself an example, and the transfer path does one unconditional exchange. A protocol here cannot rely on the coprocessor applying back pressure. **Measured 2026-12-01: this costs four exchanges in five at a 1024-byte length and 25 MHz.** The coprocessor's thread is at 99% of its core and overwrites the receive buffers it has not read yet, so the bytes are clocked and nothing receives them |
| The coprocessor's interrupt | works — it asks for a transfer rather than sending one, so a block of samples waits on the host noticing. Idle adds nothing; one question adds exactly one |
| Reading the coprocessor's identity | fixed, 20 of 20 for both attributes alternated. A reply arrives **346 ms** after its request and the driver waited 100, so each read was answered with the previous read's reply; one attribute read twice appeared to work by coincidence of opcode |
| Waking from the coprocessor | the driver now registers the device as a wake source (`power/wakeup: enabled`) — correct and **undemonstrable**, because the secure firmware refuses every suspend |
| Suspending the application processor | not available: the deep state is refused by firmware with `PSCI_RET_DENIED`, which surfaced as a raw `-3` and read as "Bad address"; the light state resets the board and leaves no record, since `pstore` has no backing region |
| A console without the network | done — a serial gadget on the device port gives a login prompt on a host port with no daemon on either side. The vendor's route needs a debug bridge this image does not carry |
| Vendor state restorable | done — vendor firmware and the automatic reflash both restored and exercised from a cold boot, then the reflash held again, which is the resting state |
| Second path to the board | done — wireless configured on the i.MX and proved to associate unprompted from a cold boot |
| Network failover proved | done — Ethernet carrier removed with no reboot; wireless held the session and took the default route by itself, and Ethernet restored itself |
| Board reachable by name | done — one multicast responder instead of two conflicting ones; resolution went from 8 of 10 at 10.8 s to 10 of 10 at 39 ms |
| Name survives dual-homing | done — with both interfaces on one subnet the responder had renamed the board to `portenta-x8-2`, and the old name went on resolving at 6.8 s, 7 times in 10, through a second responder speaking the other protocol. The responder now follows the wired carrier, proved by removing it: the name moved to wireless and came back, 10 of 10 at 21 ms |
| One name owner, both protocols | done, then lost in the reflash, and **the reason recorded for it was wrong**. The earlier fix set `MulticastDNS=no` and left link-local resolution at its default, so `systemd-resolved` kept answering for the hostname on every link with every address; turning that off too gave one family and one interface, page load 3.5 s → 1.9 s. What the entry then claimed — that the responder was offering an IPv6 address no client here could reach — does not hold: measured 2026-12-01, port 8080 over the board's global IPv6 address answered in 27 ms. The stall came from the page listening on IPv4 alone while IPv6 was advertised, so a client took the advertised address first and waited for a port with nothing bound. Cured in the listener instead, which keeps the name fast whichever family a client prefers: by name, 4170 ms → 95 ms over five runs. On this board now, link-local resolution is back on and the responder is back to its stock settings, because none of those files survived the reflash |
| Status page generation time | done — 1506 ms to 28 ms. The report and the HTML tables each gathered every section, so a load paid for all of it twice; that duplicate was the larger half. Values are now kept by what they answer, and anything kept longer than the page's refresh prints its own age |
| Coprocessor loader | done — signed images, per-core magic inside the hash, independent read-back, health gate, boot-time revert; every refusal rehearsed. The gate refused every image until the firmware answered the link, and passed the first one that did |
| Link survives a reboot of the application processor | done — the coprocessor has its own reset line, so a serial transfer left out of step outlives every reboot and nothing on the board clears it, least of all with the vendor's reflash unit held. `tools/x8h7-resync` reads the version attribute first and leaves a healthy link alone, pulses up to three times when it is silent, and reports the firmware it got. **It is intermittent, not every boot**: one boot came up answering and needed nothing, the next came up silent and took two resets — one has been short twice now, which is why the limit is three |
| Two-bank layout carved on the eMMC | done — two 4 GiB banks and a 6.5 GB data partition, carved with the root running from a clone on a card; the shrink was verified to fit before the table was written |
| Two-bank update for the i.MX | done — the chain runs from the loader's stored environment, and every verb has run on hardware: fill, activate, trial boot with the kernel read out of the bank by `ext4load`, automatic revert, and confirm. Bank 3 is the current system and the fallback |
| Automatic revert proved | done — observed firing, 1 → 2 → 3 → return; it counts boot *attempts*, so a board stopped in the loader needs the power cycled and `bootlimit` sets how many times |
| Where the loader's chain actually lives | settled — the stored environment. A stored `bootcmd` replaces the built-in default, which is the only thing that sources `/boot.scr`, so `/uEnv.txt` is a first-boot seed the loader never rereads |
| Data partition's filesystem | **not yet** — p4 is carved and empty, and `mkfs.ext4` is absent from the installed image and from a clone of it, so no tool on the board can create one |
| Status page on the i.MX | done — read-only, served over raw sockets because the image's standard library is trimmed, reporting in the `whoami` grammar with the vendored reference parser checking its own output. One socket carries both address families, because answering only one while the responder advertised two cost 4170 ms per fetch by name against 95 ms now. **Destroyed by the reflash and reinstalled**: it is four files on the board and no part of the image, so a reflash takes it every time |
| Inter-core channel | done — upstream pattern, crossing checked by `tools/ipccheck.py` |
| Superframe protocol | done — bounds-checked, proved. Implemented from the vendor's published protocol document; **not clean-room**, and `docs/PROVENANCE.md` records which copyleft works were read and what was taken from each |
| Framing library | done — C and host mirror, both proved, gate wired |
| Verb dispatch table | done — fail-closed authorization, proved |
| `whoami` negotiation | done — registered tokens, refusal proved |

| Converter board built up | not yet — one of three boards is populated and in use elsewhere |

| Coordinated update demonstrated | not yet — needs both images flashed |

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
records which and what was taken rather than claiming nobody looked. The cost is that nothing answers the vendor's peripheral identifiers any
more, and Linux gives up the bridged peripherals — a deliberate reduction that
`docs/PROTOCOL.md` records rather than a side effect.

## How the pieces fit

The inter-chip link already exists and is worth using rather than replacing.
The i.MX is the serial peripheral interface (SPI) master, the STM32 is the
slave, and Linux kernel modules demultiplex a small framed protocol into
ordinary Linux devices. One of those modules exposes a generic byte pipe at
`/dev/x8h7_ui`, which is what lets this project carry an application protocol
with no kernel module, no device-tree change and no operating-system image
rebuild.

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

## Licensing, and where the boundary falls

This tree is MIT except for one place, which has its own `LICENSE` saying so:

- **`kernel/x8h7/`**, the patch series for the vendor's Linux kernel modules,
  which is GPL-2.0-or-later because those modules are. These are diffs against
  out-of-tree kernel modules, applied during an image build; nothing in them is
  linked into or shipped with the MIT host tools.

**The boundary is the binary**, and **this paragraph used to say the M7 image
was the GNU General Public License (GPL) side of it.** That was written while
the M7 was going to be a fork of the vendor's GPL-3.0 firmware. It is not:
since the Zephyr decision the M7 image is one statically linked bare-metal
binary built from this tree's own MIT sources and Zephyr's permissive ones,
with nothing copyleft compiled into it. The GPL side of the boundary is
`kernel/x8h7/` alone, which builds into Linux kernel modules on the other
processor.

The host tools are separate programs in separate processes talking through a
device node, and the M4 firmware is a separate binary in a separate flash bank
on a separate core.

Copyleft triggers on distribution, not on use, so a bench proof of concept that
is never conveyed to anyone carries no obligation at all.

A `shared/` directory compiled into both coprocessor images is therefore an
ordinary MIT-to-MIT arrangement rather than the mixed one described before. It
is recorded here so that it stays a decision rather than becoming a discovery,
and so the next reader does not go looking for the GPL binary this section
named.

## The documents

| File | What belongs in it |
|---|---|
| `docs/PLAN.md` | the staging, and what the measurements changed about it |
| `docs/MEASURED.md` | observed here, with the command that produced it |
| `docs/HARDWARE_FROM_MANUAL.md` | read from a datasheet, never seen on hardware |
| `docs/timing.md` | what governs the link's clock: both parts' published figures, the single edge-to-edge budget they compose into, what each achievable rate costs, and why the rate in use is outside a published number and works |
| `docs/PROTOCOL.md` | frame format, verb table, acquisition seam |
| `docs/returnpath.md` | the coprocessor-to-host direction, which the whole recorded envelope was swept without driving: the counting pattern and its reader, the measured per-exchange build cost, and the traced sequence by which no length above the fallback survives traffic on it |
| `docs/OTA.md` | updating both halves of the board, what the image can and cannot do, and the decision the Linux side needs |
| `notes.md` | the running log — wrong turns, and the order facts arrived in |
| `acronyms.md` | the glossary, and the list `tools/acrocheck.py` reads |

Moving a fact up that ladder means **deleting it from the page below**, not
copying it. A fact has exactly one home, and which page it is on is a statement
about how much it has been trusted.

## Tools

| File | What it does |
|---|---|
| `shared/acq.{h,c}` | the acquisition seam — blocks, provenance, the depth-one slot |
| `shared/acq_synth.c` | a synthetic source, so the seam runs before a converter exists |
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
| `tools/linkfill_board.py` | runs on the board: arms, captures and disarms on one descriptor, so the generator is never running with nothing reading |
| `measured_<N>MHz.md` | **rewritten by `tools/linktable.py` on every run, one file per coprocessor core clock**: clock, processor idle on each core, packet size, drops, both die temperatures and the check errors for one sweep. A snapshot, not a history — the history is `sweep_log.csv`, which is always appended, and `docs/MEASURED.md`. `sweep_results.md` is the last run written under the single-file name, 2026-12-01, kept because `docs/timing.md` argues from it |
| `tools/x8relay_board.py` | runs on the board: one request and response against the byte pipe, with a bounded read, because the driver's own read ignores a non-blocking open |
| `tools/x8m7frame_board.sh` | runs on the board: reads the bus, frame, verb and output counters either side of one write, so a request that goes unanswered says which handoff lost it |
| `tools/x8m7rate_board.sh` | runs on the board: provokes a known number of transfers and reads the completion counter either side, so the completion rate is a measurement |
| `tools/acrocheck.py` | the abbreviations gate |
| `tools/x8image.py` | the local image store: fetch, keep, verify and apply as separate verbs, so a specific image can be pinned |
| `tools/x8state.py` | captures the board's configuration and restores it onto a fresh image; never captures a key, and `verify` re-reads a stored bundle against its own manifest |
| `tools/imgsign.py` | signs a coprocessor image and checks one; the per-core magic is inside the signed hash |
| `tools/ecdsa_p256.py` | verifies a P-256 signature with the standard library alone, because the board has no crypto package |
| `tools/m7load.py` | the Cortex-M7 loader: stage, flash, health gate, confirm, revert, and a rehearsal of every refusal |
| `tools/x8bank.py` | the two-bank Linux update: layout, the 66 table bytes, the bank artifact, bank write with read-back, trial boot, confirm, revert |
| `tools/uEnv.x8bank.txt` | the loader configuration that selects a bank and counts boots; defaults to today's boot. Installed via `x8bank.py uenv`, which strips what the loader may not tolerate |
| `tools/statusd.py` | runs on the board: a read-only status page, and the same facts as a `whoami` report |
| `tools/x8status.service` | the unit that runs it, unprivileged |
| `tools/x8status.avahi.service` | advertises the page over multicast DNS, so it is found by name |

## License

MIT, except `kernel/x8h7/` (GPL-2.0-or-later), which holds patches to the
vendor's Linux kernel modules — a patch to a copyleft work travels under it.
See "Licensing, and where the boundary falls" above and the `LICENSE` file
there.

**There is no GPL-3.0 code here.** An earlier version of this line named an
`m7-fw/` directory for a fork of the vendor's GPL-3.0 firmware. That fork was
not taken: the coprocessor firmware is ours, written against the published wire
format - **not clean-room**, as `docs/PROVENANCE.md` sets out - and the
directory has never existed. A license note naming a directory that is not in
the tree tells a reader to look for a boundary they cannot find.
