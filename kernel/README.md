# Rebuilding the Linux image, and why there is no shortcut

The goal is two things that happen to need the same build: the x8h7 driver's
own **packet dump**, which is the only instrument that can show what the
application processor actually samples off the link, and a **real-time
kernel**, which is a platform property this project wants for its own sake.

## The cheap version is forbidden by the running kernel

`pkt_dump` lives in an out-of-tree module shipped as `/usr/arduino/extra/x8h7_drv.ko`.
The obvious move is to rebuild that one module with debug enabled and insert
it - no kernel replacement, no image, no reboot. The board refuses:

```
CONFIG_MODULE_SIG_FORCE=y
CONFIG_MODULE_SIG_KEY="modsign_key.pem"
CONFIG_MODULE_SIG_ALL=y
# CONFIG_MODULE_FORCE_LOAD is not set
```

Every module must carry a signature made with a key held by whoever built the
image, and there is no override to switch off. So a modified module can only
be loaded by an image that signs it, which means building the image. The
real-time kernel needs that anyway, so one build serves both.

Checked before any of this was set up, which is the only reason an hour was
not spent building a module the kernel would have thrown away.

## Not LmP 97, and the reason is mechanical

A newer release is the obvious instinct - do not deploy a 2022 image if a
current one exists. The blocker is not LmP:

```
LAYERSERIES_COMPAT_meta-partner-arduino = "dunfell gatesgarth hardknott kirkstone"
```

`meta-partner-arduino` is what provides `conf/machine/portenta-x8.conf`.
Nothing else does. It declares compatibility up to **kirkstone**, and LmP 97
is several Yocto releases past that, so using it means porting Arduino's
board support forward - a project of its own with no bearing on the packet
dump. Kirkstone is also what this board already runs (4.0.3-674-88), so the
combination is known to work on this hardware.

Revisit when Arduino update that line.

## The debug gate is one line

From the revision the recipe pins:

```
x8h7_drv.c:49    //#define DEBUG
x8h7_drv.c:123   void pkt_dump(char *title, void *data)      <- the real one
x8h7_drv.c:167   void pkt_dump(char *title, void *data) {}   <- the stub
x8h7_drv.c:414   int x8h7_dbg_set(...)  EXPORT_SYMBOL_GPL
```

Uncommenting line 49 swaps the stub for the real dump and enables
`DBG_ERROR`, including the `"Out of sync %x %x"` that would print exactly
which bytes the application processor read from the coprocessor and rejected.
That message is the whole reason for this build.

## The recipe builds a DIFFERENT protocol from the one on this board

This matters more than anything else here.

```
recipes-kernel/kernel-modules/x8h7.bb
    SRC_URI = git://github.com/arduino/portentax8-x8h7.git;branch=main
    SRCREV  = c0b3550691d234c043b5cd69b36275154cb19a8f
```

At that revision the driver does **one** transfer per exchange, of a constant
size - `grep -c spi_sync` is 1, and `len = FIXED_PACKET_LEN`. The board's
current image runs the **two**-transfer, header-derived variant, which is what
`docs/MEASURED.md` establishes from its own transfer-size histogram and what
the coprocessor firmware in this repository is written against.

So building this image does not merely add observability. **It changes the
protocol**, and in the direction that makes the coprocessor side far simpler:
one armed transfer, no phase boundaries, no re-arming window, and no need for
the phase state machine that exists only to survive that window.

Arduino appear to have iterated on exactly this - there are branches named
`feature/add-fixed-frame` and `fixed_packets_size_512`, and one called
`feature/investigate-spi-cs-hw`.

**That is a decision to take deliberately before building**, because it
decides which firmware is worth finishing.

## What is set up, and what is not

Done:

- Build host: WSL2, Ubuntu 26.04, 22 cores, 954 GB free on ext4. Sources are
  kept on ext4 and never on the Windows drive, which breaks hardlinks and
  case sensitivity and is extremely slow through the translation layer.
- `kernel/lmp_fetch.sh` - fetches the LmP kirkstone layers with `repo`. Needs
  no root, so it runs unattended. Done: 906 MB in `~/lmp`.
- `kernel/running-config-5.10.93-lmp-standard` - the board's own kernel
  configuration, read from `/proc/config.gz`. Useful as a reference for what
  the shipped image enabled.

Not done:

- **The privileged package install.** `kernel/lmp_setup.sh` holds it, and
  `sudo` prompts in this WSL instance, so a person has to run it.
- **Adding the two layers the public manifest lacks**: `meta-partner-arduino`
  for the machine, and `meta-freescale` for i.MX 8M Mini support. LmP's own
  board-support manifest carries only arm, intel, raspberrypi and yocto
  layers, so neither comes down with the fetch.
- **The real-time kernel selection**, and whether it is `linux-lmp-rt` on this
  release.
- **The one-line debug patch** to the pinned driver revision.
- **Any compiling at all.** The first build is hours and tens of gigabytes.
