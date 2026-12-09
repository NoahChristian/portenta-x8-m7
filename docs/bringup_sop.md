# Bring-up standard operating procedure

How to get from a synced build tree to a running board, and what to check at
each step. Written 2026-11-25, after doing it the long way.

**Why this file exists.** It is the order and the inventory: what to build,
how to write it to the board, and what to check at each step. The build's own
changes live in this project's layer, `kernel/meta-portenta-x8-m7`, since
2026-12-09; before that they were scripts a `repo sync` undid.

**No addresses, keys or host paths are written here.** The board's hardware
address and the authorized key go in `local.conf`, because they identify
this bench. Substitute your own wherever a placeholder appears.

## Read this before you put the board on a network

That line above is about what this repository discloses. This section is
about what the board does, which is a different question and the more
important one.

**THE BOARD COMES UP WITH A KNOWN USERNAME AND PASSWORD, AND THEY ARE
COMPLETELY GUESSABLE.** They are the vendor's documented defaults, the same
on every unit shipped, published in the vendor's own getting-started
material and therefore known to everyone including anyone scanning your
network. The password grants `sudo`, so it is root. Nothing in this
procedure changes it, and step 9 installing a key does not disable it -
password login still works afterwards.

**Run this on a trusted, isolated private network.** Not a shared office
network, not a lab network with other people's machines on it, and not
anything reachable from the internet. An adversary with a foothold anywhere
on the same local area network needs no exploit and no skill to take this
board: they need the manufacturer's documentation. Everything below
compounds it -

- the board answers ssh,
- it serves the vendor's web application on port 80,
- step 9 pins the hardware address so the board stops moving, which spares
  an attacker the trouble of finding it as surely as it spares you,
- and the bootloader this procedure flashes has verified boot off, so a
  one-time compromise can install a kernel that survives every reboot.

**Minimum hardening, and do it before the board is reachable by anything
else:** change the default password, and once key login is proved working
from step 9, set `PasswordAuthentication no` in the board's ssh
configuration. That ordering matters - proving the key first means a changed
password cannot lock you out.

None of the individual facts here are secret; all of them are in the
vendor's documentation. What is easy to miss is that following this
procedure end to end leaves all of them true at once.

## 0. What has to be true first

- A build host with the layers fetched, and `bitbake` parsing (`lmp_build.sh 1`).
- The environment bootstrap from the first session - WSL setup, layer
  addition, the bitbake fork patches, the Xenomai kernel selection. **Those
  scripts exist in `kernel/` but their order is not recorded here**, because
  it was not re-derived in the session that wrote this file. Treat step 0 as
  a gap to close rather than as done.

## 1. The project's layer

Every change the build makes is in `kernel/meta-portenta-x8-m7`, and
`kernel/lmp_conf.sh` adds it and the `local.conf` line that turns it on. The
fetched layers are left exactly as pinned, so a `repo sync` reverts nothing
and there is nothing to reapply. The layer's README lists each change and
why. Two values stay in `local.conf`, per bench and never committed:
`PX8_ETHADDR` and `PX8_SSH_PUBKEY`. Build parallelism stays there too, set by
`kernel/fix_parallelism.py`, because it belongs to the build machine.

Confirm the layer is in force:

```
bitbake-layers show-layers | grep portenta-x8-m7
bitbake -e u-boot-fio | grep -E '^(UBOOT_MACHINE|UBOOT_CONFIG)='
git -C layers/meta-partner-arduino status --short   # expect nothing
git -C layers/meta-lmp status --short               # expect nothing
```

`UBOOT_MACHINE=" portenta-x8_config"` and `UBOOT_CONFIG="emmc"` mean the
layer's bootloader change took.

### Before 2026-12-09: twelve scripts

Until the layer, twelve scripts edited `local.conf` and the fetched layers,
run in order by `kernel/apply_local_fixes.py`, and a sync reverted six of
them. The scripts are retired and in git history; this table maps each to
where its change lives now.

| # | script | what it did | where it lives now |
|---|---|---|---|
| 1 | `fix_parallelism.py` | build concurrency | unchanged: still a script, writing `local.conf` |
| 2 | `enable_xeno4_feature.py` | the `xeno4` machine feature | `conf/portenta-x8-m7.inc` |
| 3 | `pin_uboot_version.py` | the bootloader version the vendor patches target | `conf/portenta-x8-m7.inc` |
| 4 | `fix_uboot_config_style.py` | edited the machine to the `UBOOT_CONFIG` style, so the boot image is assembled | `conf/portenta-x8-m7.inc` and `classes/px8m7-uboot-config.bbclass` |
| 5 | `add_combined_boot_container.py` | the combined container the flashing tool needs | `conf/portenta-x8-m7.inc` |
| 6 | `fix_m7_firmware_toolchain.py` | edited the coprocessor firmware recipe to find its compiler | `recipes-kernel/linux-firmware/` |
| 7 | `fix_xenomai4_source.py` | edited the real-time userspace recipe to its current host | `recipes-kernel/xenomai4/` |
| 8 | `add_image_packages.py` | device trees, debug tooling, boot-environment tools | `conf/portenta-x8-m7.inc` |
| 9 | `pin_board_identity.py` | edited `uEnv.txt.in` for a fixed address; a class for the key | `PX8_ETHADDR`, `PX8_SSH_PUBKEY`; `recipes-bsp/u-boot/`, `classes/pin-ssh-key.bbclass` |
| 10 | `hold_m7_firmware.py` | stops the image reflashing the coprocessor on first boot | `classes/hold-m7.bbclass` |
| 11 | `install_x8h7_host.py` | copied the MIT bridge driver recipe over the vendor's | `kernel/x8h7_host/x8h7.bb`, built in place at a higher priority |
| 12 | `install_kernel_extras.py` | the kernel's direct memory access (DMA) burst patch, tracing, oops-log store and speed control | `recipes-kernel/linux/` |

Switching an existing build tree was proved on 2026-12-09: every variable
the scripts set expanded identically through the layer, and of 5,826 task
signatures the ones that changed were the kernel and what builds against it,
the boot environment, the driver and the image (`docs/MEASURED.md`).

## 2. Build

```
./lmp_build.sh fetch     # every source, -k so one dead host does not hide others
./lmp_build.sh 2         # the kernel
./lmp_build.sh 3         # the x8h7 driver
./lmp_build.sh 4         # the image
```

**Run `fetch` first and do not skip it.** Sources otherwise arrive scattered
through hours of compiling, and a dependency on an unreachable host is found
after thousands of tasks rather than in minutes. It also leaves the rest of
the build able to run with the network down.

## 3. Verify the image before writing it

This is the step that matters, and the one that was skipped on the first
flash. A build that reports success, a staged file whose checksum matches,
and a configuration that parses are all evidence about earlier steps - not
about the artifact. Look inside it:

```
wic ls <image>.wic:2/boot/devicetree/ | grep x8h7      # overlays, or the bridge never binds
wic ls <image>.wic:2/usr/lib/modules/<kver>/extra/     # x8h7_drv.ko and x8h7_ui.ko
wic ls <image>.wic:2/usr/bin/ | grep -E "openocd|fw_printenv"
wic ls <image>.wic:2/home/<user>/.ssh/                 # the key, or a flash costs you access
wic ls <image>.wic:2/usr/lib/systemd/system/stm32h7-program.service.d/
grep ethaddr deploy/images/<machine>/uEnv.txt
```

**The debug dump is distinguished by size, not by its symbol.** The driver
defines the function twice - a real one and an empty stub - behind
`#if defined(DEBUG)`, so the symbol is present either way:

```
nm -S x8h7_drv.ko | grep pkt_dump
  real implementation:  size 0x178
  stub:                 size 0x018
```

Checking only that the symbol exists reports success on a build with the dump
compiled out.

## 4. Flash

The two boot-mode switches select what the mask ROM does. Both **ON** is
serial download: the eMMC is ignored entirely and the chip waits to be handed
code over the cable, which is why it works with a blank or corrupt eMMC and
why this is also the recovery path. Both **OFF** is normal boot. The pins are
sampled only at reset, so set them **before** the power cycle.

1. Power off. Both switches **ON**. Power on.
2. Confirm the chip appeared as a serial-download device - vendor identifier
   `1fc9`. Do not run the flashing tool before seeing it.
3. `uuu -b emmc_all <combined-boot-container> <image>.wic`
   Expect `100%`, then the bootloader write, the eMMC partition
   configuration, and `done`, all `Okay`.
4. Both switches **OFF**. Power cycle.

**The flashing tool must run where the USB device is**, not inside a build
environment without USB passthrough.

**The combined container, not the SPL-only one.** The flashing script reads
the bootloader proper out of the same file at offset `0x57c00`, and the
SPL-only container is smaller than that offset, so the upload runs off the
end. The size alone tells you which file you have.

**This flashes a bootloader with verified boot switched off.** That is what
makes a self-built kernel bootable at all; `MEASURED_signing.md` says why,
and how to turn signing back on if you want it.

## 5. Verify on the board

```
uname -r                                   # the kernel you built
cat /proc/device-tree/model
find /proc/device-tree -iname "*x8h7*"     # the overlay applied
ls -l /dev/x8h7_ui                         # the bridge bound
cat /sys/kernel/x8h7_firmware/version      # the coprocessor's version, if the link works
lsmod | grep x8h7_drv                      # expect the core plus its dependents
systemctl cat stm32h7-program.service      # the hold, if one is in place
```

Two cautions learned the hard way:

- **The utilities are busybox**, one binary standing in for most commands,
  with a reduced set of options. `head -n 5` works where `head -5` is
  rejected, and a rejected option kills the pipeline and takes its output
  with it - which once read as a missing device-tree node.
- **There is no debug bridge daemon in this image.** Its absence says
  nothing about whether the board booted. Network reachability is the signal.

## 6. Iterating on the driver - no flash needed

The kernel is built without module signature enforcement, so a rebuilt module
can be pushed over the network. **But a live unload and reload of the x8h7
core wedges this board**, whatever module is loaded back - confirmed by
reloading the original, bit-identical module and watching it hang the same
way, with the watchdog resetting about sixteen seconds later.

So install to disk and reboot, which is the path the board uses anyway:

```
cp <new>.ko <modules>/extra/x8h7_drv.ko && sync      # sync, or a reset loses the write
systemctl reboot
```

Keep the module you replaced beside it. A reset during an unsynced write
leaves the old one on disk and the new one nowhere, which looks like the copy
never happened.

## 7. Recovery

| situation | remedy |
|---|---|
| bad image, board will not boot | both switches **ON**, flash the eMMC backup with the same tool |
| bad driver module | the previous module is on disk; replace it and reboot |
| coprocessor firmware suspect | read its flash over the bit-banged debug interface and compare against the binary the image carries - a read, not a write |
| boot environment mangled | the boot partition is in the backups separately, because the loader is what would perform a rollback |

The backup is verified by uncompressed length equal to the device size
exactly, plus a content checksum. A recovery path that has never been run is
not a recovery path - this one has, in the write direction, every time the
board was flashed.

## What this procedure does not yet do

- **Step 0 is unordered.** The first-session environment scripts are present
  and individually documented; their sequence is not recorded.
- **The layer has not configured a fresh build tree.** It was proved by
  switching this bench's existing tree (section 1); `lmp_conf.sh` adding it
  to a tree from a fresh `repo sync` has not been run.
- **The handshake is not implemented.** The driver clocks the bus without
  consulting either handshake line, and the flow-control line's meaning is
  unknown - see `MEASURED_link.md`.
- **The host-key refusal is not exercised.** `tools/sshtrust.py` replaces a
  policy that recorded nothing, so a reflashed board's new key should now be
  refused rather than accepted silently. The claim here used to be that
  paramiko was not installed; it is - 5.1.0 - and `configure()` has now been
  run against it, confirming it sets the field the old code left unset. What
  has still never happened is a real handshake recording a key and a changed
  key being refused, because that needs a board. The three-step check is in
  that file's docstring; do it on the next run against one.
- **The minimum hardening at the top of this file is advice, not a step.**
  Changing the default password and disabling password authentication are
  described but not performed by any script here, so a board built from this
  procedure still has both until someone does it by hand.

