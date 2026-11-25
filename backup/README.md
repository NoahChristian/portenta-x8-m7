# Backups taken before replacing the Linux image

Pulled on 2026-11-24 from the board running `lmp-factory-image` 4.0.3-674-88,
kernel 5.10.93-lmp-standard.

| file | what it is | verified by |
|---|---|---|
| `STM32H747AII6_CM7-lmp-4.0.3-674-88.bin` | the coprocessor bridge firmware, 461,220 bytes | md5 `f02e5bc2aa95e626e39cf22c905c478a`, identical to the board copy |
| `mmcblk2p1-boot-4.0.3-674-88.img.gz` | the 85 MB boot partition - `boot.itb` and `uboot.env` | md5 matched the board copy; decompresses with a valid 0x55AA sector |
| `emmc-full-lmp-4.0.3-674-88.img.gz` | the whole 15,655,239,680-byte device including the partition table | uncompressed length matches the device exactly; contents md5 `cd6e1e8bb92b31c8c6600beccc2dcc53` |

The full image is gitignored - it is a recovery artifact, not source. The two
small ones are tracked.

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

The coprocessor firmware is **Arduino's**, licensed GPL-3.0-or-later. That
license travels with the binary, so it governs this copy too. The
corresponding source is Arduino's to publish and they do - look for their
`portentax8-stm32h7-fw` repository rather than here. This repository does not
mirror it, and nothing here is derived from it.

The boot partition image is likewise the vendor's, captured unmodified.
