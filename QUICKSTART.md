# Quickstart

Three paths, each needing more than the one before. Where a version is given
as "tested with", it is the one this tree was last built and tested with; a
different version is untested, not forbidden.

Commands run the same in PowerShell and in sh or bash, except where a
block shows both forms.

## 1. Host tests only — no board, no toolchain

Python **3.13 or newer** and the **cryptography** package, which
`tools/imgsign.py` and `tools/m7load.py` sign their test images with.
Continuous integration runs Python 3.13 and 3.14; tested with 3.14.6 and
cryptography 50.0.2. Everything else is standard library. Without
cryptography, `m7load.py rehearse` refuses to run, and `imgsign.py selftest`
skips its signing checks and still prints a pass.

```sh
pip install -r tools/requirements-ci.txt   # cryptography, at that version
python tools/selftests.py                  # all of them: 32, one line each
```

`tools/selftests.py` is what continuous integration runs. It finds every tool
with a `--selftest` and every `tools/test_*.py` by itself; these are the ones
worth knowing by name:

```sh
python tools/test_linkframe.py        # frame library, host mirror against the C
python tools/test_acq.py              # block reader
python tools/test_x8link.py           # host client against the firmware's own output
python tools/linkcheck.py --selftest  # length gate: 7 planted faults refused
python tools/linklen.py --selftest    # length-axis gate
python tools/linkpair.py              # both ends agree on fallback and boot default
python tools/imgsign.py selftest      # image signing and checking
python tools/m7load.py selftest       # loader logic
python tools/m7load.py rehearse       # every loader refusal, rehearsed off-board
python tools/crctable.py --selftest   # frame checksum table, including the committed one
```

Each prints `RESULT pass` or its own pass line and exits 0.

## 2. Flash a prebuilt signed Cortex-M7 image, and revert it

The prebuilt image is `m7-0.2.5.signed.bin`, firmware **0.2.5**, attached to
the [v0.2.5 release](https://github.com/NoahChristian/portenta-x8-m7/releases/tag/v0.2.5)
with its `SHA256SUMS`. Use 0.2.3 or later: earlier releases fail the gate on
the vendor's stock image (end of this section). It must verify against the
committed public key `tools/update_pubkey.h`, and the `checksig` line below
is that check. The bare image inside it has SHA-256
`b3fefa973178631c3b27bd4ba0f9e8bca2eda84a1532385e9be2b6d4b19aec71`, and
path 3 rebuilds it byte for byte from the tag. An image you built and signed
yourself goes through the same commands.

```sh
gh release download v0.2.5 -R NoahChristian/portenta-x8-m7 -p 'm7-0.2.5.signed.bin' -p SHA256SUMS
```

Host: path 1's Python, plus the **paramiko** package (tested with 5.1.0).

**This works on the vendor's stock image.** The firmware starts in the stock
driver's wire format, so it answers the vendor's driver; see the end of this
section. The stock Linux microPlatform (LmP) image cannot be published from here: it
carries the chip vendor's binaries under a license that grants use and not
redistribution (`kernel/README.md`). So the loader adapts to the image
instead. `prepare` adds what a stock image lacks, once per board:

- **a hold on the vendor's boot-time reflash**, as a drop-in in `/etc` that
  empties only the flashing step of `stm32h7-program.service`, which still
  loads the bridge modules. Without it the next boot writes the vendor's
  image over this one. Path 3's image ships the hold, and nothing is written.
- **the boot-time revert**, `x8m7confirm.service`.
- **the signing key the board checks against**, `tools/update_pubkey.h` by
  default, pinned at `/etc/x8m7` with the checker beside it. `flash`
  verifies the image on the board against it before writing, and refuses a
  board with no key pinned. A board prepared before 2026-12-11 needs
  `prepare` again. A different key replaces it only with `--repin`.

The loader keeps its record in `/data/x8m7` where `/data` is mounted (path
3's image), and in `/var/lib/x8m7` otherwise. `preflight` reads the board and
says what is missing; `flash` refuses until every row is ok. It also needs
`python3`, OpenOCD and `/dev/x8h7_ui` on the board, which the gate and the
writer use.

The board password, for account `fio` over secure shell (SSH), goes in an
environment variable:

```powershell
$env:X8_PASSWORD = '<board password>'          # PowerShell
```

```sh
export X8_PASSWORD='<board password>'          # sh or bash
```

Then:

```sh
python tools/linkcheck.py                      # mandatory before any flash
python tools/imgsign.py checksig --pub tools/update_pubkey.h --core m7 --in m7-0.2.5.signed.bin
python tools/m7load.py prepare   --host <host> # once per board; read-only check: preflight
python tools/m7load.py stage   --host <host> --image m7-0.2.5.signed.bin --pub tools/update_pubkey.h
python tools/m7load.py flash   --host <host> --yes-flash
python tools/m7load.py gate    --host <host>   # the firmware must answer for itself
python tools/m7load.py confirm --host <host>   # only this marks the image good
```

**Revert, one line:**

```sh
python tools/m7load.py revert --host <host> --yes-flash
```

Before `confirm`, it writes back the image that was there before and records
the trial image as failed, so `stage` refuses it again. After `confirm`, or
with nothing on trial, it writes the vendor's bridge firmware,
`/usr/arduino/extra/STM32H747AII6_CM7.bin`. An unconfirmed image also reverts
by itself on the next Linux boot. That needs Linux to boot; if it does not,
`docs/RECOVERY.md` covers recovery over serial wire debug (SWD).

**On the vendor's stock image it passes.** Run on 2026-12-09 on stock
version 1007, through the vendor's own driver: `prepare`, `stage`, `flash`,
`gate` and `confirm` all pass, the image survives a reboot, and the clock,
analog inputs, a GPIO line and a serial loopback all answer through the
vendor's modules. The firmware starts in the stock driver's format (8-bit
words, no check field) and moves to this project's only when this project's
driver asks for it (`docs/STOCK_STARTUP.md`). That arrived in release 0.2.3;
releases before it expect this project's format from the start, and 0.2.1
failed the gate on stock. Run again on 2026-12-11 with image `8d21e8d8`,
which differs from the released 0.2.4 image in 8 bytes, the version digit
and the build stamp: `prepare`, `stage`, `flash`, `gate` and `confirm`
passed. On stock the link's serial clock is **16.67 MHz**: the stock device
tree asks for 20 MHz, and the controller divides its 50 MHz clock by 3.
This project's image runs it at 12.5 MHz. Pulse-width modulation (PWM) and
controller area network (CAN) traffic were not exercised on the stock
image. The measurements are in `docs/MEASURED.md`, "path 2 on a stock image
passes with the stock-format startup" and "the stock bus clock, measured".
Release 0.2.5 has not been run on the stock image. Its firmware changes are
listed in `docs/notes/m7/main.md`, "0.2.5", and with the default build none
of them changes what the stock driver sees.

## 3. Full build: the Cortex-M7 image and the Linux image

Build host: **Ubuntu 22.04.5 LTS** (long-term support) under the Windows Subsystem for Linux
(WSL2), as a non-root user. BitBake 2.0 needs Python 3.8 to 3.10, and this
distribution's 3.10.12 is inside that range.
`kernel/bootstrap2204.sh` sets the distribution up, run once as root.

### The Cortex-M7 image

| | |
|---|---|
| Zephyr | **v4.5.0**, `41d10b59730406bbab4ca9f1fbbe9e96aafb4966` |
| `hal_stm32` / `cmsis` modules | `c9550199186236d610092f4005f8c9bae2a6bfcf` / `512cc7e895e8491696b61f7ba8066b4a182569b8` |
| Zephyr software development kit (SDK) | **1.0.1** |
| CMake / Ninja | **4.4.5** / **1.13.2** |
| Build Python, a virtual environment | **3.13.18**: west 1.5.0, jsonschema 4.26.0, pyelftools 0.33, pykwalify 1.8.0, PyYAML 6.0.4, packaging 26.4 |

`tools/buildpins.py` reads the first three rows of this table and fails
continuous integration when `west.yml`, the workflow's SDK version, or the
revisions west fetched disagree with them. Reword those rows and it fails
until its patterns follow.

Zephyr 4.5 needs Python 3.12 or newer, which is why the build gets an
interpreter of its own beside the distribution's 3.10. The commands below
drive CMake and Ninja directly, and that pair is what produced the tested
image. Continuous integration builds the same sources with `west build`
instead, from a workspace `west.yml` describes.

```sh
export ZEPHYR_BASE=~/zephyrproject/zephyr ZEPHYR_SDK_INSTALL_DIR=~/zephyr-sdk-1.0.1
cmake -GNinja -S m7 -B build/m7 -DBOARD=arduino_portenta_x8/stm32h747xx/m7 \
      -DBOARD_ROOT=$PWD -DPython3_EXECUTABLE=<venv>/bin/python
ninja -C build/m7                              # -> build/m7/zephyr/zephyr.bin
python tools/imgsign.py sign --key <private key> --core m7 \
      --in build/m7/zephyr/zephyr.bin --out m7-0.2.5.signed.bin
```

The Cortex-M4 image builds the same way, with `m4` in place of `m7` in the
source directory, the board name and `--core`.

**Reproducing the released images.** The only build-dependent bytes are the
`__DATE__ __TIME__` stamp `whoami` reports. Pin it and the tag `v0.2.5`
builds the released images exactly: with `export SOURCE_DATE_EPOCH=1797038538`
before `cmake`, `sha256sum build/m7/zephyr/zephyr.bin` gives
`b3fefa973178631c3b27bd4ba0f9e8bca2eda84a1532385e9be2b6d4b19aec71`, and the
M4's gives `effdbc603f666474dd74e087430b26723b76e4db7bb090855f1a2ae760e2c4e2`.
Checked on 2026-12-11 from a fresh clone, with the pins in the table above.
Your own key gives a different signature over the same image.

The C selftest on an emulated Cortex-M3 uses the same toolchain. The emulator
does not exit on its own, so the timeout ends it and its exit status means
nothing. A pass is one `RESULT pass` line at the end of the output, and no
`RESULT fail`:

```sh
cmake -GNinja -S tests/linkframe -B build/t -DBOARD=qemu_cortex_m3 -DPython3_EXECUTABLE=<venv>/bin/python
timeout 120 ninja -C build/t run
```

### The Linux image

Linux microPlatform (LmP) on Yocto kirkstone, `DISTRO_VERSION` **4.0.22**,
BitBake **2.0.0**, kernel `linux-lmp-fslc-imx-xeno4` **6.1.24**. Every layer is
pinned in `kernel/lmp-pinned.xml`; the one it cannot carry is pinned by hand
below. **`lmp_conf.sh` writes `ACCEPT_FSL_EULA = "1"`**, which accepts the
chip vendor's end-user license `kernel/NXP-EULA-v49-September-2023.txt` in your name.
Read it before running that script: it grants use and not redistribution, and
`kernel/README.md` says why nobody can accept it on your behalf.

```sh
cd ~/lmp
repo init -u https://github.com/foundriesio/lmp-manifest -b kirkstone
cp <this repo>/kernel/lmp-pinned.xml .repo/manifests/pinned.xml
repo init -m pinned.xml && repo sync --no-clone-bundle --no-tags
<this repo>/kernel/lmp_layers.sh
git -C layers/meta-partner-arduino checkout ddfd1b4342a1b76e1b5e3a7ac78ad95d5f84d6db
<this repo>/kernel/lmp_conf.sh               # adds this project's layer
<this repo>/kernel/lmp_build.sh               # parse, fetch, kernel, driver, image
```

Every change the build makes to the pinned layers is in this project's layer,
`kernel/meta-portenta-x8-m7`, whose README lists them: the real-time kernel
and its patches, this project's MIT bridge driver, processor speed control,
and the bootloader settings. `lmp_conf.sh` adds the layer and the one
`local.conf` line that turns it on. Two optional values go in `local.conf`
by hand, per bench and never committed: a fixed hardware address and your
secure shell (SSH) public key, as its README shows. Without the key, the
image has no login over SSH.

Then verify the image and write it to the embedded MultiMediaCard (eMMC) with
the chip vendor's Universal Update Utility **uuu 1.5.243** (`libuuu_1.5.243-0-g230f1b1`),
which must run on the computer the board's Universal Serial Bus (USB) cable is
plugged into: `docs/bringup_sop.md`, sections 3 and 4.
