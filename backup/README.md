# Backups taken before replacing the Linux image

Pulled on 2026-11-24 from the board running `lmp-factory-image` 4.0.3-674-88,
kernel 5.10.93-lmp-standard.

| file | what it is | verified by |
|---|---|---|
| `STM32H747AII6_CM7-lmp-4.0.3-674-88.bin` | the coprocessor bridge firmware, 461,220 bytes | md5 `f02e5bc2aa95e626e39cf22c905c478a`, identical to the board copy |
| `mmcblk2p1-boot-4.0.3-674-88.img.gz` | the 85 MB boot partition - `boot.itb` and `uboot.env` | md5 matched the board copy; decompresses with a valid 0x55AA sector |
| `emmc-full-lmp-4.0.3-674-88.img.gz` | the whole 15,655,239,680-byte device including the partition table | uncompressed length matches the device exactly; contents md5 `cd6e1e8bb92b31c8c6600beccc2dcc53` |

**None of the three is tracked, since 2026-12-01.** The full image never was.
The two small ones were, and stopped being, for a reason that is about
redistribution rather than size: the coprocessor image is the chip partner's
bridge firmware under GPL-3.0-or-later and the boot partition carries the
bootloader, so distributing either obliges the corresponding source to travel
with it - and this tree is MIT, where a reader asking "may I use this?"
should get one answer per directory.

They are all recovery artifacts rather than source. All three remain on disk
beside this file, and the checksums above are what identifies them, so a
recovery has what it needs without this repository carrying the bytes.

## Why the boot partition is worth having separately

It holds `uboot.env`. A board with a mangled boot environment does not boot,
and OSTree's rollback cannot help with that because the thing that would
perform the rollback is the boot loader.

## Why the full image was streamed and not staged

Writing the backup onto the filesystem being imaged would have captured a
partial copy of itself. `/tmp` on the board is also a 978 MB tmpfs, so
staging would have run out of memory once the image passed a gigabyte.

## What verification is and is not possible

The uncompressed length matching the device exactly is what proves the
transfer was not truncated - and that is the realistic failure for a
multi-gigabyte stream. A truncated gzip member usually still decompresses and
simply stops early, so a clean decompression on its own proves nothing.
`gzip -l` is no help either: it stores the length modulo 2**32, so for an
image this size it reports a confidently wrong number.

**Comparing contents against the device is NOT possible.** The filesystem is
mounted and live, so `/var` changes between any two reads and the checksums
would differ for legitimate reasons. The transport was instead proved
byte-exact beforehand on an 8 MB read, where board-side and host-side md5
matched.

For the same reason this image is a slightly fuzzy snapshot: it was taken of a
running root. That matters less here than it would elsewhere, because the
root is OSTree - immutable, content-addressed and barely written - and ext4's
journal resolves torn metadata on first mount.

## Restoring

The coprocessor firmware, from Linux, with no probe or cable:

```
openocd -f /usr/arduino/extra/openocd_script-imx_gpio.cfg   -c "program <this file> verify reset exit 0x8000000"
```

The full device needs the board in serial-download mode and NXP's update
utility, or an external card reader. That path has NOT been exercised, and an
unexercised recovery path is not a recovery path - see docs/MEASURED.md on
why the coprocessor one was tested deliberately.

## Whose binaries these are

Both files here were read off the board as it shipped, so neither is a build
of anything in this repository. They are kept because they are the way back.
Distribution is what triggers a copyleft obligation, and publishing this
repository is distribution - so the provenance of each is recorded here
rather than worked out later.

### The coprocessor firmware: Arduino's, GPL-3.0

`STM32H747AII6_CM7-lmp-4.0.3-674-88.bin` is Arduino's, from

    https://github.com/arduino/portentax8-stm32h7-fw

which GitHub reports as GPL-3.0. That license travels with the binary, so it
governs this copy, and anyone receiving it is entitled to the corresponding
source for **this** version rather than to whatever the branch holds today.

**Which version, and how that was established.** The file name carries the
Linux image version it was pulled from, not the firmware's own. The firmware
reports `0.0.2` - read from the running board, and later read back from
silicon over the debug interface - and upstream publishes tags `0.0.1`
through `0.0.5`, so `0.0.2` is the corresponding tag. That is an
identification from two independent reads plus the upstream tag list, not an
assumption; if it ever has to be settled exactly, Arduino is the party who
can.

This repository does not mirror that source and nothing here is derived
from it.

### The boot partition: two vendor files, and no U-Boot in it

`mmcblk2p1-boot-4.0.3-674-88.img.gz` is a FAT16 filesystem holding exactly
two files:

| file | what it is |
|---|---|
| `BOOT.ITB` | a flattened image tree whose single image is of type `script` - the boot script, in U-Boot's own script language |
| `UBOOT~1.ENV` | the boot environment: variable assignments |

**It contains no U-Boot program and no U-Boot source.** That is worth
stating because a scan of this file finds the string "U-Boot" four times and
the obvious reading of that is wrong: every occurrence is descriptive
metadata inside the image tree - "U-Boot boot script", "Boot using U-Boot
boot script". The bootloader itself lives in the raw sectors ahead of the
partition table, from the offset the machine configuration names
(`IMX_BOOT_SEEK = "33"`), which is in the full-device image and **not** in
this one. Searched and found absent, in the decompressed 87 MB: zero
occurrences of `GPL`, `General Public License`, `Copyright`, or any
upstream project's name.

So what this file carries is the vendor's boot configuration - data that
U-Boot reads, not code taken from it. Arduino holds whatever rights attach
to it; they do not state a license for it and this repository does not
assert one on their behalf. It is reproduced unmodified, as a recovery
artifact for one board, and `## Restoring` above describes how to read a
fresh copy off any board rather than depend on this one.

The full-device image is **not** tracked, deliberately - see `.gitignore`,
where the reason is recorded as licensing and credentials rather than size.
