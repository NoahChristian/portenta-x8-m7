# Rebuilding the Linux image, and why there is no shortcut

**The bridge driver described below is the vendor's, and it has been
replaced.** Since 2026-12-08 the host runs this project's own MIT modules,
`kernel/x8h7_host/`, built by `kernel/build_x8h7_host.sh` or by the image
build, and installed with `kernel/deploy_x8h7_modules.py`. Their packet dump
is always compiled in (`pkt_debug`). Where this file names the vendor's
module or its recipe, read it as the history of how this started.

**Every change to the build now lives in one layer,
`kernel/meta-portenta-x8-m7`**, since 2026-12-09; its README lists them. Where
this file names a script that edited the fetched layers or `local.conf`,
that script is retired, and its fix is in the layer. So are the U-Boot
2023.04 repairs and survey tools (`fix_uboot_*.py`, `survey_uboot_patches.py`,
`show_patch_hunks.py`), since the build pins 2022.04 and uses none of them,
and the one-off repairs to `bblayers.conf` and to BitBake under Python 3.14,
which `add_layer.py` and `pyfix/sitecustomize.py` replaced. All are in git
history.

**What is still in `kernel/`:** the build scripts `lmp_*.sh`,
`bootstrap2204.sh`, `add_layer.py` and `fix_parallelism.py`; the driver
build and install, `build_x8h7_host.sh` and `deploy_x8h7_modules.py`; and
read-only diagnostics for a running or failed build: `build_status.sh`,
`link_watch.sh`, `probe_parse.sh`, `resumed_or_restarted.sh`,
`stop_build.sh`, `verify_stage2.sh`, `verify_pktdump.sh`, `why_failed.sh`,
`why_stage_failed.sh`, `check_tools.py` and `check_pkgs.py`.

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

The flag is not set by uncommenting that line here. It is set in the build
configuration, as `EXTRA_OEMAKE:append:pn-x8h7 = " CFLAGS_MODULE=-DDEBUG"`,
so the vendor's source needs no patch. Worth saying twice because it was
looked for in the recipe, the module's Makefile, every patch in the series
and the module class before anybody looked in the configuration - or in this
file, which had recorded it from the start.

**Since patch 0005 the flag only compiles the dump in.** Whether it runs is a
module parameter that defaults to off, because writing both 256-byte buffers
to a serial console on every exchange paced the link at three round trips a
second. `DBG_ERROR` is unaffected and stays on.

```
echo 1 > /sys/module/x8h7_drv/parameters/pkt_debug
```

That file exists only in a build where `DEBUG` was defined, so its presence
is also the answer to "is the real dump in this module or the stub" - a
question `verify_pktdump.sh` was written to settle by measuring the symbol's
size, and which the parameter now answers by existing.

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

- Build host: a Linux environment under WSL2. Sources are kept on its own
  filesystem and never on the Windows drive, which breaks hardlinks and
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

## The master side is patched in ways that explain a lot

Found while locating the debug gate, and it reframes the coprocessor work.
`meta-partner-arduino` carries `0001-spi-test.patch` against
`drivers/spi/spi-imx.c` - the controller's own driver - for this machine.

**Direct memory access is switched off on the controller.**

```c
static bool spi_imx_can_dma(struct spi_controller *controller,
                            struct spi_device *spi,
                            struct spi_transfer *transfer)
{
        return false;
}
```

The real function is renamed `__spi_imx_can_dma` and left unreachable. So
every transfer on this link is programmed input/output: the application
processor feeds the transmit queue a word at a time from its own processor.

**That settles a question `docs/MEASURED.md` left open.** The measured cost was
about 1.79 microseconds per byte, where eight bits at 10 MHz is 0.8, and the
two candidate explanations were a slower clock than the device tree claims or
10 MHz with gaps between bytes. It is the gaps, they belong to the controller,
and they are neither a slow clock nor anything the coprocessor does.

Worth noting they tried to make the engine work first: the same patch adds
temporary engine buffers and byte-swapping for 8- and 16-bit words before
giving up and disabling it.

**And chip-select is native, with the framework's handler stubbed out.**

```c
/* override set_cs from spi-bitbang.c for native CS.
 * spi-bitbang.c tries to toggle CS itself when CS GPIO is not valid,
 * introducing unneeded delay and CPU usage with two ndelay() calls */
static void spi_imx_dummy_set_cs(struct spi_device *spi, bool enable)
{
}
```

with `mode_bits = SPI_CPOL | SPI_CPHA | SPI_CS_HIGH | SPI_NO_CS`.

Chip-select is therefore driven by the controller peripheral itself and no
software toggles it. **The coprocessor firmware in this repository takes
slave-select rising edges as its phase boundaries**, so the peripheral's
native behavior - not the framework's - is what defines those boundaries.
That wants checking against the reference manual before the next flash,
because the current design assumes one edge per phase.

## The real-time kernel question has a different answer than expected

`meta-partner-arduino` appends to these kernels:

```
linux-lmp-fslc-imx_%.bbappend         the plain i.MX kernel
linux-lmp-fslc-imx-xeno4_%.bbappend   Xenomai 4
linux-lmp-dev-mfgtool_%.bbappend
```

**There is no append for `linux-lmp-fslc-imx-rt`**, which does exist in
meta-lmp. So selecting the preemption-based real-time kernel builds without
this board's patches - and the plain kernel's patch list is not decoration:
the device tree fragment, a voltage and frequency scaling patch, a peripheral
express fix, modem support, and the serial interface patch above.

Arduino's supported real-time path on this board is **Xenomai 4**, a co-kernel
rather than a preemption model - different guarantees, different programming
interface. Its append carries fewer board patches than the plain kernel: the
Xenomai fragment, the board configuration, and one regulator patch. Notably
**not** the serial interface patch, which means the link would behave
differently under it.

So "build the real-time kernel" turns out to be a choice between two things
that are not interchangeable, and which one is wanted is recorded here rather
than guessed at.

## State of the build

Configured and ready apart from one privileged step:

- `MACHINE = portenta-x8`, `DISTRO = lmp-base`, confirmed by setup-environment.
- All three extra layers registered in `bblayers.conf`.
- `ACCEPT_FSL_EULA = "1"`, accepted by the hardware owner on 2026-11-24 with
  the version and the use-not-redistribution clause on the record.
- `EXTRA_OEMAKE:append:pn-x8h7 = " CFLAGS_MODULE=-DDEBUG"` - the packet dump,
  enabled through a build flag so their source needs no patch.
- 22 build threads.

Blocked on: the package install, which needs a password. Twelve of nineteen
host tools are missing, including the compilers.

The kernel is deliberately left at the machine default until the question
above is settled.

## Decision, 2026-11-24: Xenomai 4, with the plain kernel as the fallback

Taken by the hardware owner, with the plan stated in order:

1. Build Xenomai 4 with the packet dump enabled.
2. Exercise the link on it.
3. If the link cannot be made to work, fall back to the plain kernel, which
   carries all of this board's patches.
4. If it does work, apply the remaining patches - peripheral express and the
   rest - afterwards.

The ordering matters: the fallback is chosen in advance rather than discovered
under pressure, and the link is exercised before anything else is piled on.

### What the build is configured with

```
MACHINE                            portenta-x8
DISTRO                             lmp-base
ACCEPT_FSL_EULA                    1
PREFERRED_PROVIDER_virtual/kernel  linux-lmp-fslc-imx-xeno4
IMAGE_INSTALL:append               xenomai4
EXTRA_OEMAKE:append:pn-x8h7        CFLAGS_MODULE=-DDEBUG
```

Kernel 6.1.24 from the platform vendor's fork, branch `6.1-1.0.x-imx-xeno4`.
The board ran 5.10.93 when this was written, so this was a large jump as
well as a different scheduling model. It now runs `6.1.24-lmp-xeno4`, built
from this tree; `docs/MEASURED.md` records it from the board.

### The prediction worth writing down before the first boot

This kernel does **not** get `0001-spi-test.patch`, because that patch is
attached to the plain kernel's recipe name and a bbappend matches on name.
Two consequences, and both change the link rather than the scheduler:

- **The controller will use its transfer engine** instead of feeding the queue
  a word at a time. The measured 1.79 microseconds per byte was that feeding,
  so the inter-byte gaps should largely disappear and the link should get
  faster and more regular.
- **Chip-select returns to framework handling**, where the patch had stubbed
  it out in favour of the peripheral's native behavior. The coprocessor
  firmware takes slave-select rising edges as its phase boundaries, so this is
  the part that could break: the framing it depends on is exactly what
  changes.

So the honest expectation is that the link's timing improves and its framing
moves. Which of those dominates is the experiment.

**The packet dump is what makes the experiment readable.** It prints the bytes
the application processor actually read, which is the one thing no measurement
on the coprocessor side could reach - and the reason three separate attempts
at that diagnosis each stayed consistent with more than one explanation.

## The build host had to change, and three bugs were mine

### A current distribution is too new for this BitBake

LmP's kirkstone release pins BitBake 2.0, from 2022. Python 3.14 changed the
default multiprocessing start method on Linux from `fork` to `forkserver`,
which pickles the object handed to the child, and BitBake's parser cannot be
pickled:

```
_pickle.PicklingError: Can't pickle local object
    CoreRecipeInfo.init_cacheData.<locals>.<lambda>
...
when serializing bb.cooker.Parser object
```

Three attempts at fixing that in place:

1. A `sitecustomize.py` setting the start method globally. No effect - BitBake
   discards `PYTHONPATH` set before `setup-environment`, and the parsing
   happens in a server process that this did not reach.
2. A patch to `bitbake/bin/bitbake` itself. No effect, for the same reason:
   the client is not where the Parser is created.
3. An explicit fork context in `bb/cooker.py`, applied to the `Parser` class,
   its base-class call and both of its queues. **This worked** - and revealed
   the next failure: parser workers dying with no traceback, deprecated
   `re.sub` positional arguments, `resource_tracker: process died
   unexpectedly`.

Three patches in with no end in sight. Kirkstone's supported hosts are Ubuntu
18.04 to 22.04 with Python 3.8 to 3.10. On a distribution inside that range
the patching is unnecessary, so the build moved to one.

**Which is the right way round.** Running a build tool on an interpreter five
years newer than itself was the workaround; using a supported host is not.

### Three bugs of my own, and one of them twice

**Duplicate layers.** The setup added `meta-freescale` and
`meta-freescale-3rdparty` by hand. LmP's manifest already brings both and
lists them through `${BSPLAYERS}`, so bitbake refused to parse anything:

```
ERROR: Found duplicated BBFILE_COLLECTIONS 'freescale-3rdparty'
```

The clone step had printed "already present" for both. That was read as
reassurance when it was the warning.

**A layer directory called backslash, found twice.** The insertion used a
`sed` whose escaping produced `path \ \` rather than `path \`, so bitbake
reported:

```
ERROR: The following layer directories do not exist:
ERROR:    \
```

It was repaired in the generated file on the first host and **the generator
was left alone** - so a clean host reproduced it exactly. Now done by
`kernel/add_layer.py`, which parses the assignment and rewrites it. Fixing the
artifact instead of the thing that writes it is how one bug gets found twice.

**A build stage that reported success while doing nothing.** `run_stage` ran
the stage inside an `if` condition, where `set -e` is suspended, and stage 1
ended in a `|| echo` that always succeeds. So a stage whose every command
failed printed OK. The status is captured and tested explicitly now.

That is the project's own recurring lesson appearing in its own build script:
a check that cannot fail is not a check.

### The lesson worth keeping: an override beats an operator

Setting the kernel in `local.conf` did nothing:

```
PREFERRED_PROVIDER_virtual/kernel = "linux-lmp-fslc-imx-xeno4"
```

and bitbake replied with a message that reads like a contradiction:

```
ERROR: Nothing PROVIDES 'linux-lmp-fslc-imx-xeno4'
linux-lmp-fslc-imx-xeno4 was skipped: Set PREFERRED_PROVIDER_virtual/kernel
to linux-lmp-fslc-imx-xeno4 to enable it
```

Because meta-lmp sets an **override-qualified** value for this silicon:

```
lmp-machine-custom.inc:354
  PREFERRED_PROVIDER_virtual/kernel:mx8mm-nxp-bsp ?= "linux-lmp-fslc-imx"
```

An override-qualified assignment wins over an unqualified one whatever the
operator, so their `?=` beat a plain `=`. The cure is to match the override:

```
PREFERRED_PROVIDER_virtual/kernel:mx8mm-nxp-bsp = "linux-lmp-fslc-imx-xeno4"
```

### Stage 1 passes, and one worry was unfounded

```
MACHINE="portenta-x8"       LINUX_VERSION="6.1.24"
DISTRO="lmp-base"           LINUX_KERNEL_TYPE="xeno4"
ACCEPT_FSL_EULA="1"         KERNEL_BRANCH="6.1-1.0.x-imx-xeno4"
PREFERRED_PROVIDER_virtual/kernel="linux-lmp-fslc-imx-xeno4"
```

And the board support **did** reach this kernel, which the earlier note
doubted - `portenta-x8-xeno4.scc`, `portenta-x8.cfg` and `portenta-mx8mm.cfg`
are all in its sources. The bbappend matched by name correctly.

### The transfer engine is already wired, which is better news than expected

The controller's node carries its channels:

```
/proc/device-tree/.../spi@30840000/
  dma-names = "rx", "tx"
  dmas      = <&sdma 4 7 1>, <&sdma 5 7 2>
```

So the link is not running without the engine because the device tree lacks
it. It is running without it because Arduino's patch returns `false` from the
decision function unconditionally - and that patch is attached to the plain
kernel's recipe name, so **this kernel will not have it**.

The engine therefore becomes available for large transfers at no extra cost,
which is the stated prerequisite for getting this link past a few hundred
kilobytes a second.

**With one consequence for the coprocessor.** That decision is made per
transfer and gated on size, so the four-byte header phase will stay in
programmed input/output while the payload phase uses the engine - two phases
of one exchange with different timing. The exact size predicate is elided in
the patch's context, so it will be read from the kernel source once the build
has unpacked it rather than guessed at here.

## Arduino's u-boot patch is stale against this u-boot, and is fixed locally

`0001-Added-Portenta-X8-hw-support-need-to-test.patch` in meta-partner-arduino
was written against an older u-boot and fails two hunks on u-boot-fio
imx-2023.04:

```
Hunk #1 FAILED at 981.   rejects in arch/arm/dts/Makefile
Hunk #2 FAILED at 344.   rejects in arch/arm/mach-imx/imx8m/Kconfig
```

The context did not merely move - lines inside the context window changed, so
fuzz cannot follow it. Three pure insertions are wanted: the device tree in
the ARCH_IMX8M list, a `TARGET_PORTENTA_X8` stanza, and a `source` line for
the board Kconfig.

`kernel/fix_uboot_patch.py` regenerates those two hunks against the tree as
fetched, anchored on unique lines rather than on line numbers. It keeps a
timestamped backup, is idempotent, and **`repo sync` reverts it** - the same
caveat as the BitBake patches above, and re-running it is the fix.

Verify it with a dry run before spending a build on it:

```sh
cd <work>/u-boot-fio/imx-2023.04-r0/git
patch -p1 --dry-run --fuzz=0 --forward < <layer>/...0001-Added-Portenta-X8....patch
```

Two defects were found that way rather than by building, and both exited 0
while doing nothing:

- Substituting `index 0000000..0000000` for the real blob hashes. An
  all-zeros hash on the old side is how git encodes a NEW FILE, so `patch`
  announced it would create `arch/arm/dts/Makefile`, asked `Assume -R?`, and
  skipped both sections.
- Emitting the hunks in the order they were declared rather than by line.
  A unified diff must list them ascending; a hunk at 450 before one at 215
  makes `patch` search forward and miss the second anchor entirely.


## The whole u-boot patch series, surveyed once instead of one build at a time

`do_patch` reports only the FIRST patch that fails, because the task stops
there. With 26 patches in the series, fixing one and rebuilding to discover
the next costs a full dependency resolution per patch.
`kernel/survey_uboot_patches.py` applies the series in `SRC_URI` order to a
throwaway `git clone` of the fetched tree and reports every result at once.

Two details make it trustworthy:

- **The order comes from `SRC_URI`**, read out of the layer's own include
  file, not from the file names. They agree here; the names are not the
  contract.
- **The patches are really applied, not dry-run.** They are cumulative -
  0025 edits lines 0001 introduces - so a dry run would test every later
  patch against an unpatched tree and fail for reasons that do not exist.
  That is why it needs a copy and must not touch the tree BitBake owns.

Result against u-boot-fio imx-2023.04, after the two local fixes below:

```
0 FAILED, 2 applied with fuzz, 24 clean
  0025-Enables-boot-from-both-emmc-and-sdcard   fuzz  hunk 2 (fuzz 2)
  0052-Modify-env-in-ram-only-if-carrier_custom fuzz  hunk 1 (fuzz 1)
```

The two `fuzz` results apply and are a warning rather than a problem: the
patches and the tree have drifted, and the next upstream bump may turn either
into a failure.

## Patch 0025 needed a ported hunk, not a regenerated one

`kernel/fix_uboot_0025.py`. The patch replaces a compile-time constant with a
run-time call so one image boots from eMMC or SD card:

```
     err = spl_load_image_fat(spl_image, bootdev, mmc_get_blk_desc(mmc),
 -                            CONFIG_SYS_MMCSD_FS_BOOT_PARTITION,
 +                            spl_boot_device(),
                              filename);
```

u-boot 2023.04 refactored that code for the same purpose, so the line the
patch wants to REMOVE no longer exists - a local `partition` variable is
passed instead. The hunk is stale in its removal line, not just its context,
which is why fuzz cannot find it.

**Upstream's own mechanism was not adopted.** Setting
`CONFIG_SYS_MMCSD_FS_BOOT_PARTITION=-1` makes SPL scan for the first bootable
MBR partition and arguably supersedes the patch. That is a different boot
behavior from the one the rest of this board support was written against, and
it is a bootloader change on a board with a single OSTree deployment and
therefore no rollback slot - recovery is a full eMMC restore. The vendor's
semantics were kept because they can be reasoned about from what already
works.

**The anchor matters more than the line number.** The argument appears at two
call sites:

```
329  err = spl_load_image_fat(spl_image, bootdev, mmc_get_blk_desc(mmc),
330                           partition,
344  err = spl_load_image_ext(spl_image, bootdev, mmc_get_blk_desc(mmc),
345                           partition,
```

The vendor changed only the FAT path. A uniqueness check caught the ambiguity
instead of silently taking the first match, and the fix anchors on the CALL
line, which is unique. Anchoring on the argument alone would have been a coin
toss between the intended boot path and a different one.

Both u-boot fixes are local patches to a fetched layer: **`repo sync` reverts
them**, both are idempotent, and each keeps a timestamped backup. Verify with
the survey before spending a build.

## "Every patch applies" was never the same claim as "the recipe builds"

The survey reported 0 failures and the build then stopped on the next task.
`do_patch` succeeded; `do_configure` failed at once:

```
board/arduino/portenta-x8/Kconfig:12: can't open file
    "board/freescale/common/Kconfig"
```

The earlier two fixes repaired hunks whose **context** had drifted, so the
patch would not apply. This hunk applies perfectly, because it creates a new
file and a new file has no context to drift against. What was stale was the
**content** it writes: a path that no longer exists in the tree receiving it.
A patch series can be fully applicable and still produce a tree that does not
configure, so the survey's clean result was true and did not mean what it was
being read to mean.

The file had been renamed, not deleted — `nxp: Rename
board/freescale/common/Kconfig to arch/Kconfig.nxp`. The line is **deleted
rather than repointed** at the new name, because the renamed file is already
pulled in for every board from `arch/Kconfig` line 488, and no other board in
the tree sources it. That was settled by generating both arrangements and
comparing them: the two configurations differ only in where the shared-NXP
section is emitted, and not one setting differs. A measured result rather
than an argument.

### Then the failure that does not announce itself

An unknown symbol in a defconfig is **not an error**. Kconfig drops it and
carries on, so the build succeeds and produces a bootloader configured
differently from the one the vendor described. There is nothing to grep for.

The only way to see it is to compare what the defconfig **asked for** against
what reached `.config`:

```
requested: 189   dropped: 17
```

Two dead symbol names from before u-boot 2023.01 accounted for 15 of them:

| vendor's defconfig | this u-boot | what it governs |
|---|---|---|
| `CONFIG_SYS_TEXT_BASE` | `CONFIG_TEXT_BASE` | the bootloader's link address |
| `CONFIG_DM_VIDEO` | `CONFIG_VIDEO` | the display gate, and 14 symbols behind it |

The first is the serious one. `CONFIG_SYS_TEXT_BASE` no longer exists, so the
link address was dropped and the live symbol left **empty**:

```
CONFIG_TEXT_BASE=
CONFIG_HAVE_TEXT_BASE=y
```

Neither value is invented here. `imx8mm_evk_defconfig`, a board in the same
tree, carries `CONFIG_TEXT_BASE=0x40200000` — byte-identical to what Arduino
sets under the dead name — and gates the identical display driver set with
`CONFIG_VIDEO=y`. Same part, same tree, same values, different spelling.

After both renames: **189 requested, 3 dropped**, each explained by its own
`depends on` rather than waved through:

- `CONFIG_ENV_OFFSET` needs one of the EEPROM, MMC, NAND, SPI-flash or SATA
  environment backends. This board uses FAT, which is in none of them.
- `CONFIG_CSF_SIZE` needs `IMX_HAB`, the high-assurance boot support, which
  this defconfig never enables.
- `CONFIG_RESET_DISPMIX` names a symbol that **does not exist in this u-boot
  at all** — no Kconfig entry, no driver source, and no patch adds one. It is
  carried over from a downstream tree where the display-mix reset block
  belongs to a different part in the family.

### The risk this leaves, stated rather than buried

Turning the display gate back on enables code this combination has
**not previously built**, since the symbol has been dead for the whole life
of this u-boot version here. The drivers do build in this tree — the
reference board above compiles the same set — but if `do_compile` ever fails
inside display code, the minimal retreat is to revert **that rename only** and
keep the link-address fix, which is the one that decides whether the board
boots.

### What to run, and why it costs seconds

The failing command can be reproduced on a throwaway tree without a build:

```
python3 survey_uboot_patches.py --keep        # apply the series, keep the tree
cd <tree> && make portenta-x8_defconfig       # the task that failed
```

Then compare the defconfig against `.config` symbol by symbol. **Put a symbol
that cannot exist through the same comparison**, so a low drop count is
something the check asserts rather than something it fell into: the first
version of that comparison was a shell loop whose variable never expanded, so
it tested all 189 symbols against an empty pattern and pronounced every one
of them present, including the missing link address.

### And that check was still looking at the wrong thing

`make portenta-x8_defconfig` is not what the recipe runs. The real sequence
is three steps, and only the first is the one being reproduced above:

```
oe_runmake portenta-x8_config                      # defconfig -> .config
merge_config.sh -m .config <lmp fragments>         # LmP merges its own
cml1_do_configure  ->  yes '' | oe_runmake oldconfig
```

Two things follow that the defconfig alone cannot show.

**The display rename is inert here, and the earlier worry about it was
misplaced.** `lmp-base-common.cfg` carries `# CONFIG_VIDEO is not set`, and
the fragments merge *after* the defconfig, so LmP turns the display off
deliberately whatever the board asks for. Renaming the dead gate is still
right - the defconfig should say what it means - but it changes nothing in
the configuration that gets built, so it carries none of the compile risk
flagged above. The link-address rename is in neither fragment and does take
effect, confirmed in the merged result: `CONFIG_TEXT_BASE=0x40200000`.

**The third step can loop forever.** `yes ''` answers every new symbol with
"take the default", which works for a bool and for any hex that HAS a
default. `CONFIG_SPL_BSS_MAX_SIZE` has none on this part - its defaults cover
only `ARCH_MX6`, `RISCV`, `ARCH_OMAP2PLUS` and `ARCH_SUNXI`, and
`SPL_BSS_LIMIT` is y - so Kconfig
rejects the empty answer and asks again, forever:

```
Out of memory: Killed process 6973 (u-boot-fio:conf)
    total-vm:27226036kB, anon-rss:10870288kB
```

That arrived as `do_configure` exit code **137**, which reads as a memory
problem and is not one. A Kconfig front end at 10.8 GB resident is a runaway,
and it would have died at any cap. Bounded at 45 seconds it asked **199,971
times**; the cure is one value, taken from the two NXP reference boards in
the same tree that both set `CONFIG_SPL_BSS_MAX_SIZE=0x2000`. It is a safe
one to set because the symbol only arms a linker assertion, so a wrong number
breaks the build rather than shipping a bootloader that misbehaves.

**Collect every prompt before fixing any of them**, the same reasoning as
surveying the patch series. Bound the loop, capture the output, and count the
distinct symbols. Of the thirteen it asks about, twelve arrive with a usable
default; two others print an empty `[]` and are harmless because they are
*strings*, where empty is a valid answer — `CONFIG_SPL_TARGET=""` and
`CONFIG_DEVICE_TREE_INCLUDES=""`. **The count is the evidence, not the empty
bracket:** one symbol asked 199,971 times and the rest asked once each. After
the fix the capture is 421 lines and ends `configuration written to .config`.

## None of the six u-boot fixes are applied, and that is the point

Everything in the two sections above is recorded because it was learned, not
because it is in use. After the sixth failure of the same shape, the question
stopped being "what is the next symbol" and became "why is every symbol
wrong". The answer was the version:

```
layers/meta-lmp/meta-lmp-base/recipes-bsp/u-boot/u-boot-fio_imx-2022.04.bb
layers/meta-lmp/meta-lmp-base/recipes-bsp/u-boot/u-boot-fio_imx-2023.04.bb

lmp-machine-custom.inc:356
    PREFERRED_VERSION_u-boot-fio:mx8mm-nxp-bsp ?= "imx-2023.04"
```

Arduino's series was written against the older one. Every failure found sat
on the far side of a rename that landed between the two.

**Measured, with every local fix reverted so the series was pristine:**

|                 | imx-2023.04          | imx-2022.04 |
|---|---|---|
| failed hunks    | 2 patches            | 0 |
| rejects         | yes                  | 0 |
| fuzzed hunks    | 2                    | 1 |
| `do_patch`      | failed               | Succeeded |
| `do_configure`  | failed twice         | Succeeded |
| `do_compile`    | failed               | Succeeded |

And the symbols that had to be renamed are simply correct there, because the
vendor's spellings are the live ones - `CONFIG_SYS_TEXT_BASE=0x40200000` with
`CONFIG_HAVE_SYS_TEXT_BASE=y`, and `CONFIG_DM_VIDEO=y` bringing the whole
display stack with it. On the newer u-boot the display gate was a dead name
and then explicitly disabled by an LmP fragment, so the bootloader was coming
out headless and nobody had decided that.

`kernel/meta-portenta-x8-m7/conf/portenta-x8-m7.inc` applies the pin. It repeats the machine
override, because bitbake resolves by override specificity rather than file
order and a plain `PREFERRED_VERSION_u-boot-fio` in `local.conf` would
silently lose to the layer's.

**The lesson is about when to stop fixing.** Each of the six fixes was
mechanical and backed by a reference board in the same tree, so each looked
like the last one needed. What made them a class rather than a list was that
they were being discovered one build at a time - and that is the signal to go
looking for the shared cause instead of the next instance.

## The bootloader is assembled by a loop that never runs

Reached after the pin, and NOT caused by it - `UBOOT_CONFIG` is unset
whichever u-boot is selected, so this was always waiting.

`imx-boot` reported `do_compile: Succeeded` having done nothing at all: its
log is two lines, with no `make` in between. Both its compile and deploy
bodies iterate `for type in ${UBOOT_CONFIG}`, and that variable is never set
for this machine, so the loop runs zero times and no boot image is built.
`do_deploy` then fails on the first thing it installs unconditionally:

```
install: cannot stat '.../git/iMX8M/mkimage_imx8': No such file or directory
```

The deployed filenames show the same emptiness, consistently, and this is
what makes it survivable rather than loud - every stage interpolates
`${UBOOT_CONFIG}` into its names and they all agree on nothing:

```
u-boot-portenta-x8.bin-
u-boot-spl.bin-portenta-x8-
imx-boot-tools/u-boot-spl-nodtb.bin-portenta-x8-
```

So u-boot deploys, `copy_uboot_spl` finds its inputs by those trailing-dash
names, and only the assembly step is missing. Fixing it means setting
`UBOOT_CONFIG` in its flags form, which changes u-boot's build layout and
every one of those filenames - a further round of discovery, in service of a
bootloader this project does not need to replace.

### Fixed, after a kernel-only deployment turned out to be impossible

The first attempt was to avoid this entirely by putting the kernel and
modules onto the board's existing deployment and keeping the bootloader that
works. **The signature chain makes that impossible**, and the measurement is
in `docs/MEASURED_signing.md`: u-boot's own control device tree, read out of
the eMMC backup, carries

```
key-ubootdev {
    required = "conf";
    algo = "sha256,rsa2048";
};
```

`required = "conf"` means every FIT configuration must verify against a key
whose private half nobody here has. So no self-built kernel can boot under
the board's current bootloader, and replacing the bootloader is the only way
in - which puts `imx-boot` back on the critical path.

**Why neither local.conf nor a class could set `UBOOT_CONFIG`.** Both were
tried, and the second failure is the more interesting one.
`uboot-config.bbclass` refuses the two styles together, so `UBOOT_MACHINE`
has to be empty first:

- A plain `UBOOT_MACHINE = ""` loses to the machine's
  `UBOOT_MACHINE:portenta-x8 = ...`, because bitbake resolves by override
  specificity and not by which file was read last. Measured: `imx-boot was
  skipped: You cannot use UBOOT_MACHINE and UBOOT_CONFIG at the same time.`
- An override of equal specificity, or `:forcevariable`, WOULD win and would
  break u-boot instead. The class rebuilds the variable with
  `d.appendVar('UBOOT_MACHINE', ...)`, which appends to the base name, and
  any override assignment masks that at expansion - so `UBOOT_MACHINE` would
  expand empty and u-boot's own `for config in ${UBOOT_MACHINE}` would run
  zero times. The same silent no-op, moved from the bootloader image to the
  bootloader.

So the machine's own line has to go, and
the layer's `px8m7-uboot-config` class deletes that line before the check runs. Two
details that would have caused quiet damage:

- **The type is named `emmc`, never `fspi` or `nand`.** Both `imx-boot` and
  this machine branch on those exact words to select a different build
  target, so reusing one would change what gets built without saying so.
- **The flag's second field is left empty.** `UBOOT_CONFIG[type]` is
  `"config,images,binary"` and the second field is appended to
  `IMAGE_FSTYPES`, so writing anything there adds an image type to the build
  as a side effect of naming a bootloader config.

Verified by parse rather than by hope, since the failure being fixed was
itself a task that reported success: `UBOOT_CONFIG="emmc"` and
`UBOOT_MACHINE=" portenta-x8_config"` on both recipes, `IMXBOOT_TARGETS` and
`IMAGE_FSTYPES` unchanged. Then `imx-boot-portenta-x8-emmc.bin-flash_evk_spl`
really appeared, at 213,504 bytes.

One thing improves as a side effect: the `UBOOT_CONFIG` branch of u-boot's
`do_configure` does not call `cml1_do_configure`, so the `yes '' | make
oldconfig` path - the one that spent 10.8 GB on a prompt it could not answer
- is no longer used at all.

**The M7 hold is now explicit rather than structural.** A full image carries
firmware 0.0.5 in its rootfs, so `program-h7.sh` would see a mismatch against
the board's 0.0.2 and reflash on first boot. That is what
the layer's `hold-m7` class is for, and on this route it is load-bearing -
unlike the kernel-only route, where leaving the rootfs alone would have held
the M7 by itself.

## The M7 firmware recipe only ever built on a contaminated host

```
/bin/bash: line 1: arm-none-eabi-gcc: command not found
make: *** [Makefile:228: ...] Error 127
```

This recipe matters more than its size suggests: besides the bridge firmware
binary it installs `program.sh`, `program-h7.sh`, `reset.sh` and
`openocd_script-imx_gpio.cfg` — the bit-banged debug path from Linux into the
STM32, which is this project's whole way back from a bad firmware image.

The recipe is not missing the dependency. It declares
`DEPENDS += " gcc-arm-none-eabi-native "`, and the compiler really is staged:

```
recipe-sysroot-native/usr/share/gcc-arm-none-eabi/bin/arm-none-eabi-gcc
```

`PATH` reaches `recipe-sysroot-native/usr/bin`, not that. The toolchain recipe
is `inherit native` over an include that copies the unpacked vendor tarball
into `${datadir}`, and stages nothing into `bindir` — deliberately, with
consumers expected to point at it. The only other consumer of it in the layer
that provides it does exactly that, with `CROSS_COMPILE=`. So this recipe has
only ever worked where the bare-metal toolchain happened to be installed
system-wide, which is the contamination Yocto exists to prevent and is
invisible on a machine that has the tool. Installing it into the build
environment would make the build work and leave the recipe just as dependent
on the environment, so the staged path is used instead.

**`EXTRA_OEMAKE` would do nothing here** — the recipe calls plain `make`, not
`oe_runmake`, so that variable is never read. The override goes on the make
line. One variable covers everything, because the Makefile derives `CC`,
`CXX`, `AS` and `OBJCOPY` all from `$(CROSS_COMPILE)` and the string
`arm-none-eabi` appears nowhere else in it. The plain `make` is kept: the
recipe unsets `LDFLAGS`, `CFLAGS`, `CPPFLAGS` and `CFLAGS_ASM` first, so
switching to `oe_runmake` would hand those flags back to a bare-metal build
for no reason connected to this failure.

### What that recipe will do to the board on first boot

`stm32h7-program.service` runs `program-h7.sh` at `sysinit.target`, before
`docker.service`. That script compares the M7's running version from
`/sys/kernel/x8h7_firmware/version` against the string embedded at offset
`0x40000` of the image it ships, and on any difference runs OpenOCD and
**reflashes the M7 automatically**.

| | version |
|---|---|
| on the board now | `0.0.2-next-0980463-20221013` |
| in this build | `0.0.5-next-53df799-20250314:072359` |

So booting this image reflashes the M7 without being asked. That is the
vendor's supported path and it keeps the pair consistent, but it moves the
M7 at the same moment the kernel moves — two changes at once underneath an
experiment whose entire purpose is to find out which side of the link is
rejecting a header. Decide it deliberately; do not discover it.
