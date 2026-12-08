# Quickstart

Three paths, each needing more than the one before. Every version below is the
one this tree was last built and tested with, on 2026-12-07; a different
version is untested, not forbidden.

## 1. Host tests only — no board, no toolchain

Python **3.14.6** and **cryptography 50.0.2**, which `tools/imgsign.py` and
`tools/m7load.py` sign their test images with. Everything else is standard
library. Without it, `m7load.py rehearse` refuses to run, and
`imgsign.py selftest` skips its signing checks and still prints a pass.

```sh
pip install -r tools/requirements-ci.txt   # cryptography, at that version
python tools/selftests.py                  # all of them: 29, one line each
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
```

Each prints `RESULT pass` or its own pass line and exits 0.
`tools/crctable.py --check` is **left out on purpose**: it fails against this
tree, because it looks for a lookup table `shared/linkframe.c` no longer holds.

## 2. Flash a prebuilt signed Cortex-M7 image, and revert it

The prebuilt image is `m7-0.1.12.signed.bin`, firmware **0.1.12**, attached to
the [v0.1.12 release](https://github.com/NoahChristian/portenta-x8-m7/releases/tag/v0.1.12)
with its `SHA256SUMS`. It must verify against the committed public key
`tools/update_pubkey.h`, and the `checksig` line below is that check. The bare
image inside it has SHA-256 `938cba92c5427c46ec09a4243d91809d16722e2637af3ed48634779ba876424c`,
and path 3 rebuilds it byte for byte from the tag. An image you built and
signed yourself goes through the same commands.

```powershell
gh release download v0.1.12 -R NoahChristian/portenta-x8-m7 -p 'm7-0.1.12.signed.bin' -p SHA256SUMS
```

Host: Python 3.14.6 with **paramiko 5.1.0**. The board must run an image that
holds the vendor's boot-time coprocessor reflash
(`systemctl cat stm32h7-program.service` lists `hold-m7.conf`), or that
reflash overwrites this image at the next boot. It must also have `/data`
mounted, where the loader keeps its state. Path 3's image meets both conditions.

```powershell
$env:X8_PASSWORD = '<board password>'          # account fio, over secure shell (SSH)
python tools/linkcheck.py                      # mandatory before any flash
python tools/imgsign.py checksig --pub tools/update_pubkey.h --core m7 --in m7-0.1.12.signed.bin
python tools/m7load.py install-revert --host <host>     # once per board
python tools/m7load.py stage   --host <host> --image m7-0.1.12.signed.bin --pub tools/update_pubkey.h
python tools/m7load.py flash   --host <host> --yes-flash
python tools/m7load.py gate    --host <host>   # the firmware must answer for itself
python tools/m7load.py confirm --host <host>   # only this marks the image good
```

**Revert, one line:**

```powershell
python tools/m7load.py revert --host <host> --yes-flash
```

Before `confirm`, it writes back the image that was there before and records
the trial image as failed, so `stage` refuses it again. After `confirm`, or
with nothing on trial, it writes the vendor's bridge firmware,
`/usr/arduino/extra/STM32H747AII6_CM7.bin`. An unconfirmed image also reverts
by itself on the next Linux boot. That needs Linux to boot; if it does not,
`docs/RECOVERY.md` covers recovery over serial wire debug (SWD).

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
      --in build/m7/zephyr/zephyr.bin --out m7-0.1.12.signed.bin
```

**Reproducing the released image.** The only build-dependent bytes are the
`__DATE__ __TIME__` stamp `whoami` reports. Pin it and the tag `v0.1.12`
builds the released image exactly: with `export SOURCE_DATE_EPOCH=1796626795`
before `cmake`, `sha256sum build/m7/zephyr/zephyr.bin` gives
`938cba92c5427c46ec09a4243d91809d16722e2637af3ed48634779ba876424c`. Checked
on 2026-12-08 with the pins in the table above. Your own key gives a
different signature over the same image.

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
<this repo>/kernel/lmp_conf.sh
<this repo>/kernel/lmp_build.sh 1             # parse only: the fixes need it
python3 <this repo>/kernel/apply_local_fixes.py --mac AA:BB:CC:11:22:33 --pubkey <your SSH public key>
<this repo>/kernel/lmp_build.sh               # parse, fetch, kernel, driver, image
```

Then verify the image and write it to the embedded MultiMediaCard (eMMC) with
the chip vendor's Universal Update Utility **uuu 1.5.243** (`libuuu_1.5.243-0-g230f1b1`),
which must run on the computer the board's Universal Serial Bus (USB) cable is
plugged into: `docs/bringup_sop.md`, sections 3 and 4. `apply_local_fixes.py`
exits 3 when its step 11, the driver patch, still needs the hand steps it
prints, including `bitbake -c unpack x8h7` first. Exit 3 means those steps
remain, and the image built without them lacks the driver's header check.
