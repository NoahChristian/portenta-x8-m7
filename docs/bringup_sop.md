# Bring-up standard operating procedure

How to get from a synced build tree to a running board, and what to check at
each step. Written 2026-11-25, after doing it the long way.

**Why this file exists.** Every local change below lives in a layer that
`repo sync` reverts, or in a build directory that a fresh checkout does not
have. Without a list, a re-sync silently undoes the work and nothing says
what was lost. The scripts are individually documented and idempotent; what
was missing was the order and the inventory.

**No addresses, keys or host paths are written here.** The board's hardware
address and the authorized key are arguments to the scripts, because they
identify this bench. Substitute your own wherever a placeholder appears.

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

## 1. Reapply the local fixes, in this order

`kernel/apply_local_fixes.py` runs all eleven in order:

```
python3 apply_local_fixes.py --check --mac AA:BB:CC:11:22:33 --pubkey <path>
python3 apply_local_fixes.py --mac AA:BB:CC:11:22:33 --pubkey <path>
```

It stops at the first step that reports a state it did not expect, says which
step and how to resume (`--from N`), and refuses to start at all when the
build configuration is absent or step 9 has neither an address nor a key - so
a missing argument surfaces before eight steps have written rather than
after. Exit 3 means every step that could be completed was and only step 11's
patch is still owed; that is a result, not a failure.

Order matters where noted, and every script is safe to re-run. **Nine of the
eleven take `--check`; steps 1 and 2 do not have one** and write whenever they
run, which is why the driver names them and does not call them in check mode -
a dry run that called them would change the tree it was asked to leave alone.

| # | script | what it changes | reverted by `repo sync`? |
|---|---|---|---|
| 1 | `fix_parallelism.py --threads N --jobs N --clang-jobs N` | `local.conf`: build concurrency | no |
| 2 | `enable_xeno4_feature.py` | `local.conf`: declares the `xeno4` machine feature | no |
| 3 | `pin_uboot_version.py` | `local.conf`: pins the bootloader to the version the vendor patches target | no |
| 4 | `fix_uboot_config_style.py` | **layer**: machine switches to the `UBOOT_CONFIG` style so the boot image is assembled | **yes** |
| 5 | `add_combined_boot_container.py` | `local.conf` + class: also builds the combined container the flashing tool needs | no |
| 6 | `fix_m7_firmware_toolchain.py` | **layer**: points the coprocessor firmware recipe at its staged toolchain | **yes** |
| 7 | `fix_xenomai4_source.py` | **layer**: follows the real-time userspace to its current host | **yes** |
| 8 | `add_image_packages.py` | `local.conf`: device trees, debug tooling, boot-environment tools, file utilities | no |
| 9 | `pin_board_identity.py --mac AA:BB:CC:11:22:33 --pubkey <path>` | **layer** + class: fixed hardware address, and an authorized key inside the image | address **yes**, key no |
| 10 | `hold_m7_firmware.py` | `local.conf` + class: stops the image reflashing the coprocessor on first boot | no |
| 11 | `fix_x8h7_header_check.py`, then regenerate the patch (below) | **layer**: the driver validates the received header | **yes** |

**Step 3 must precede any work on the bootloader patch series.** Pinned to
the older bootloader the vendor patches apply untouched; against the newer
one they need six separate repairs, which is how that afternoon was spent.

**Step 11 is two actions.** The script edits the fetched source; the patch is
then generated from git and installed into the recipe:

```
bitbake -c unpack x8h7
python3 fix_x8h7_header_check.py
cd <x8h7 source tree> && git diff > <layer>/recipes-kernel/kernel-modules/x8h7/0001-validate-the-received-header.patch
# and add `file://0001-validate-the-received-header.patch` to SRC_URI in x8h7.bb
bitbake -c clean x8h7 && bitbake x8h7
```

Generate the patch with git. Two hand-written patches in this project failed
on hunk arithmetic before that became a rule.

### Confirm the layer edits are present

A re-sync reverts five files. This lists them:

```
git -C layers/meta-partner-arduino status --short
git -C layers/meta-lmp status --short
```

Expect modifications to the machine configuration, `uEnv.txt.in`, the x8h7
recipe, the coprocessor firmware recipe, and the real-time userspace recipe.
If that list is empty after a sync, every layer-side fix is gone.

## 2. Build

```
./lmp_build.sh fetch     # every source, -k so one dead host does not hide others
./lmp_build.sh 2         # the kernel
./lmp_build.sh 3         # the x8h7 driver, and whether the debug flag reached it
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
- **The entry point does not report what was already applied.**
  `kernel/apply_local_fixes.py` applies steps 1 through 11 in order and is
  safe to re-run after a sync. What it does not do is classify a step as
  already-applied, because all nine `--check` modes exit 0 whether the change
  is present or absent and only each script's own wording separates the two.
  Reading that wording would rest the answer on nine pieces of prose, and the
  first reworded message would report a step applied that was not. So the
  driver believes exit codes, and each script says for itself what it found.
- **Five of the eleven have not been applied through the driver.** Steps 1,
  2, 3, 5, 8 and 10 were run twice over a throwaway build tree and the second
  run left it byte-identical. Steps 4, 6, 7, 9 and 11 reach layer files or
  unpacked source that a throwaway tree does not have, so for those only
  `--check` has been run through the driver - against a real build tree, with
  two checksum sets afterwards confirming it wrote nothing. Each of the five
  has been applied by hand; what is unexercised is the driver applying them.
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

