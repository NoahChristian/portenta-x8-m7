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

### And there is no way to add a trusted key to the running kernel

The obvious follow-up is whether a certificate from the vendor would help.
Two reasons it would not, and the second is the one that matters.

**The board has no mechanism to accept one:**

```
CONFIG_SYSTEM_TRUSTED_KEYRING=y
# CONFIG_SECONDARY_TRUSTED_KEYRING is not set
# CONFIG_SYSTEM_EXTRA_CERTIFICATE is not set
```

No secondary keyring, so nothing can be enrolled at runtime; and no reserved
certificate space, so nothing can be spliced into the kernel image either.
The only trusted key is the one embedded when that kernel was built.

**And a public certificate cannot sign anything.** The public half is already
in the kernel - that is how it verifies modules. Creating a signature needs
the private half, which is never published, because publishing it would make
module signing pointless. So there is no public certificate to want.

### Which is moot, because the build makes its own key

`CONFIG_MODULE_SIG_KEY="modsign_key.pem"` is a path relative to the kernel
build tree. When it does not exist, the kernel's own `certs/Makefile`
generates a fresh key pair during the build; `kernel.bbclass` then carries
`certs/signing_key.*` through the rest of the build. Our kernel embeds our
public key and our modules are signed with our private key, automatically and
with nothing to obtain from anybody.

So the signing obstacle was never "get the vendor's key". It was "a module
cannot be modified for *their* kernel". Replacing the kernel removes it
rather than solving it.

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

- **Accepting the NXP license, which the memory controller forces.** This part
  cannot bring its own memory up without proprietary training firmware:

  ```
  conf/machine/include/portenta-mx8mm.inc
    MACHINEOVERRIDES =. "mx8:mx8m:mx8mm:imx8mm-lpddr4-evk:portenta-mx8mm:"
    DDR_FIRMWARE_NAME = "lpddr4_pmu_train_1d_imem.bin lpddr4_pmu_train_1d_dmem.bin \
                         lpddr4_pmu_train_2d_imem.bin lpddr4_pmu_train_2d_dmem.bin"
  ```

  Four binary blobs that the early boot loader hands to the memory interface's
  own training engine, plus this board's timings on top - Arduino carry
  `0017-Update-lpddr4-timings-with-DBI-enabled.patch` against the boot loader,
  and the machine inherits from the chip vendor's evaluation board.

  Those blobs are redistributed under the chip vendor's end-user license, so
  the build needs `ACCEPT_FSL_EULA = "1"` in `local.conf` and will refuse
  without it. **That is a license a person accepts, not a build flag to set on
  someone's behalf**, and it also governs what may be done with the resulting
  image.

  Worth knowing even though the existing boot loader on the module is not being
  replaced: a full image build produces these whether or not they are deployed.

  **Which license, exactly:** `kernel/NXP-EULA-v49-September-2023.txt`, copied
  out of the layer revision this build actually uses, md5
  `2827219e81f28aba7c6a569f7c437fa7`.

  The version matters and was nearly recorded wrong. A separate clone of
  meta-freescale's kirkstone branch tip carries **v39 August 2022**, which is
  what this file first said. The revision the manifest brings down carries
  **v49 September 2023**. The governing text is the one in the tree being
  built, not the one at a branch tip - the same trap as anything that exists
  in two copies.

  **Use is granted; redistribution is not, by default.** From section 2:

  > 2.1. If you are not expressly granted the distribution license in Section
  > 2.3 in the Software Content Register, then you are only granted the rights
  > in Section 2.2 and not in 2.3.

  > You may not distribute or sublicense the Licensed Software to others under
  > the license granted in this Section 2.2.

  Building and running the image on hardware in hand is within that. Passing
  the built image to anybody else is a separate grant - which matters for a
  repository meant to be a template other people clone.

- **The real-time kernel selection**, and whether it is `linux-lmp-rt` on this
  release.
- **The one-line debug patch** to the pinned driver revision.
- **Any compiling at all.** The first build is hours and tens of gigabytes.
