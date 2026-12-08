#!/usr/bin/env python3
"""Two-bank root filesystem updates for the i.MX side of the Portenta X8.

    python tools/x8bank.py layout                   the partition plan; no board
    python tools/x8bank.py carve                    the scripted install; no board
    python tools/x8bank.py status --host H          what the loader is set to
    python tools/x8bank.py write --host H --image F fill the inactive bank
    python tools/x8bank.py clone-bank --host H      fill it from the running one
    python tools/x8bank.py install-env --host H     put the chain where it runs
    python tools/x8bank.py install-uenv --host H    and in the seed file
    python tools/x8bank.py activate --host H        boot the inactive bank next
    python tools/x8bank.py confirm --host H         the health gate; keep it
    python tools/x8bank.py revert --host H          go back to the good bank
    python tools/x8bank.py selftest                 the arithmetic and the rules

WHY THIS EXISTS. The Linux side of this board SHIPPED with one root
filesystem, no second slot and no rollback, and a reflash is still the only
documented way to change the kernel. So every kernel change was an event that
could leave the board unbootable, and recovering an unbootable board here
needs the universal serial bus (USB) path that has never once enumerated this
unit on this bench.

A two-bank arrangement removes that. An update is written to the bank that is
not running, the loader is pointed at it for a limited number of boots, and
the bank that was running is kept until the new one proves itself.

WHAT IS IN PLACE ON THIS UNIT, as of 2026-11-28: the layout is carved, the
chain runs from the loader's stored environment, both banks hold bootable
filesystems, a bank switch has been performed with the kernel read out of the
bank, and the automatic revert has been observed firing. The captures are in
docs/MEASURED.md. The data partition carries a filesystem since 2026-12-07,
mounted at /data by both banks. The board still has no `mkfs`, so it was
written as a small image made off the board and grown in place with
`resize2fs`, which images built from this tree do carry.

WHAT WAS MEASURED TO MAKE THIS POSSIBLE, all 2026-11-28 and all in
docs/MEASURED.md:

  * the loader reads /boot.scr from the FAT partition and that script does
    `env import -t` on /uEnv.txt, so the boot logic is a text file on a
    filesystem Linux can mount - no bootloader rebuild is needed
  * the environment is `uboot.env`, a 16 KB file on that same FAT partition,
    and `fw_printenv -c` reads it with a one-line configuration file, so
    Linux can write what the loader reads
  * this u-boot has no CONFIG_BOOTCOUNT_LIMIT, so the boot counting is done
    in the boot script, which has `setexpr` and `saveenv`
  * the root filesystem uses 573 MB and the vendor's factory image ships a
    2.28 GB root partition, so two 4 GiB banks and a shared data partition
    fit the 14.58 GiB device

WHAT THIS TOOL WILL NOT DO. It will not carve the partitions. The root
filesystem cannot be shrunk while it is mounted, so the layout has to be
installed with the eMMC offline - `carve` prints that procedure and refuses to
run any of it. Until the layout exists, `write`, `activate`, `confirm` and
`revert` all refuse by name rather than operating on the single-bank board.
"""

import argparse
import hashlib
import io
import json
import os
import posixpath
import re
import struct
import sys
import threading
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

REPO = os.path.dirname(HERE)
USER = "fio"

DEVICE = "/dev/mmcblk2"
# The multimedia card device number the banks live on, taken from the device
# path rather than written twice. Both the loader and Linux call the eMMC 2 -
# measured, and the loader's own boot commands say so: `bootcmd_mmc1=devnum=1`
# and `bootcmd_mmc2=devnum=2`, with devnum 2 on a board rooted on mmcblk2p2.
EMMC_DEVNUM = int(re.search(r"(\d+)$", DEVICE).group(1))
BOOT_PART = "/dev/mmcblk2p1"
MOUNT = "/run/x8bank-boot"
ENV_CONFIG = "/run/x8bank-fw_env.config"
ENV_FILE_SIZE = 0x4000

SECTOR = 512
# Measured on this unit: 30,576,640 sectors of 512 bytes.
DEVICE_SECTORS = 30576640
# The FAT partition is left exactly where it is. Moving it would mean
# rewriting the bootloader's own load path, and the bootloader is the one
# component this board cannot recover from losing.
P1_START = 16384
P1_SECTORS = 170392
# The first bank starts where the current root starts, so bank 2 keeps its
# identity across the install and `root=/dev/mmcblk2p2` keeps meaning what it
# means today.
BANK_START = 196608
# 4 GiB. The vendor factory image's root partition is 2.28 GB, so a vendor
# image fits with room; the running system uses 573 MB.
#
# THE FIRST VERSION OF THIS LINE SAID 8 GiB, because it was written as
# 8 * 1024 * 1024 * 1024 while the comment above it said 4 GiB. Two banks of
# 8 GiB do not fit a 14.58 GiB device, and the data partition came out at a
# negative size. The selftest refused the layout; without that check the
# number would have reached `sfdisk` by way of a printed plan.
BANK_SECTORS = 4 * 1024 * 1024 * 1024 // SECTOR
ALIGN = 2048                      # 1 MiB, in sectors

BANKS = (2, 3)
DATA_PART = 4


# ----------------------------------------------------------------- layout
def layout():
    """The partition table, computed rather than written down.

    Returns a list of dicts and a list of problems. A problem here is a
    refusal to print a plan: a table that overruns the device or overlaps
    would be copied into a partitioning command by hand later.
    """
    rows = []
    problems = []
    rows.append({"n": 1, "name": "boot", "start": P1_START,
                 "sectors": P1_SECTORS, "type": "c", "boot": True,
                 "note": "FAT: bootloader, environment, fallback kernel"})
    start = BANK_START
    for i, part in enumerate(BANKS):
        # NAMED p2 AND p3 RATHER THAN "bank 2" AND "bank 3". The number is the
        # PARTITION number - it is what the loader stores in rootpart and what
        # the kernel mounts - so it cannot be renumbered from 1 without
        # putting a translation between what a person says and what is
        # stored. Calling it a bank number instead invents a bank 1, which
        # does not exist: partition 1 is the shared boot partition. Writing
        # p2 keeps the number meaningful and stops the question.
        rows.append({"n": part, "name": "p%d" % part, "start": start,
                     "sectors": BANK_SECTORS, "type": "83", "boot": False,
                     "note": "root filesystem, slot %s" % "AB"[i]})
        start += BANK_SECTORS
    data_sectors = DEVICE_SECTORS - start
    rows.append({"n": DATA_PART, "name": "data", "start": start,
                 "sectors": data_sectors, "type": "83", "boot": False,
                 "note": "survives a bank write; where state belongs"})

    if data_sectors <= 0:
        problems.append("the two banks leave no room for a data partition")
    prev_end = 0
    for r in rows:
        if r["start"] % ALIGN:
            problems.append("partition %d starts at sector %d, which is not "
                            "a multiple of %d" % (r["n"], r["start"], ALIGN))
        if r["start"] < prev_end:
            problems.append("partition %d starts at %d, inside the previous "
                            "one which ends at %d"
                            % (r["n"], r["start"], prev_end))
        prev_end = r["start"] + r["sectors"]
    if prev_end > DEVICE_SECTORS:
        problems.append("the table ends at sector %d and the device has %d"
                        % (prev_end, DEVICE_SECTORS))
    if len(rows) > 4:
        problems.append("%d partitions, and a master boot record holds four "
                        "primaries" % len(rows))
    return rows, problems


def mb(sectors):
    return sectors * SECTOR / 1e6


def cmd_layout(args):
    rows, problems = layout()
    print("the device, measured on this unit: %d sectors of %d bytes "
          "(%.2f GB)" % (DEVICE_SECTORS, SECTOR, DEVICE_SECTORS * SECTOR / 1e9))
    print("")
    print("%-3s %-8s %10s %12s %12s  %s"
          % ("n", "name", "type", "start", "sectors", "size"))
    for r in rows:
        print("%-3d %-8s %10s %12d %12d  %8.1f MB  %s"
              % (r["n"], r["name"], r["type"], r["start"], r["sectors"],
                 mb(r["sectors"]), r["note"]))
    print("")
    tail = DEVICE_SECTORS - (rows[-1]["start"] + rows[-1]["sectors"])
    print("unallocated after the last partition: %d sectors" % tail)
    print("")
    print("the numbers this was sized against:")
    print("  the running root filesystem uses                 573 MB")
    print("  the vendor factory image's root partition is    2285 MB")
    print("  one bank here is                                %4.0f MB"
          % mb(BANK_SECTORS))
    if problems:
        print("")
        for p in problems:
            print("REFUSED: %s" % p)
        return 1
    if args.sfdisk:
        print("")
        print("# the same table as input for sfdisk, which is what `carve`")
        print("# feeds it. Units are sectors.")
        print("label: dos")
        print("device: %s" % DEVICE)
        print("unit: sectors")
        print("")
        for r in rows:
            print("%sp%d : start=%12d, size=%12d, type=%s%s"
                  % (DEVICE, r["n"], r["start"], r["sectors"], r["type"],
                     ", bootable" if r["boot"] else ""))
    return 0


TABLE_OFF = 0x1be          # where the four 16-byte entries begin
TABLE_LEN = 66             # the entries plus the 0x55AA signature


def chs(lba):
    """Classic 255-head, 63-sector cylinder/head/sector triple.

    Returned as the out-of-range marker beyond what the fields can express.
    Nothing in this boot path reads these - u-boot and Linux both use the
    logical block fields beside them - and they are filled rather than
    zeroed only so that a tool which does read them sees the same convention
    every other partitioner writes.
    """
    heads, sectors = 255, 63
    cyl = lba // (heads * sectors)
    if cyl > 1023:
        return bytes([0xfe, 0xff, 0xff])
    rem = lba % (heads * sectors)
    head = rem // sectors
    sect = rem % sectors + 1
    return bytes([head & 0xff,
                  ((cyl >> 2) & 0xc0) | (sect & 0x3f),
                  cyl & 0xff])


def build_table(sector0, rows):
    """Produce the 66 table bytes, keeping partition 1's entry byte for byte.

    PARTITION 1 IS COPIED, NOT REGENERATED. It is the bootable FAT partition
    the first-stage loader is found through, and it is unchanged by this
    layout. Rewriting its entry from computed values would risk changing a
    byte - a status flag, a type, a cylinder field - that something in the
    boot path reads, for no benefit, since the entry already exists and is
    known to work.
    """
    if len(sector0) < 512 or sector0[510:512] != b"\x55\xaa":
        raise ValueError("the input is not a 512-byte master boot record")
    out = bytearray(sector0[TABLE_OFF:TABLE_OFF + TABLE_LEN])
    live_p1 = bytes(out[0:16])
    for r in rows:
        n = r["n"]
        if n == 1:
            continue
        if not 2 <= n <= 4:
            raise ValueError("partition %d has no entry in a master boot "
                             "record" % n)
        entry = (bytes([0x00])
                 + chs(r["start"])
                 + bytes([int(r["type"], 16)])
                 + chs(r["start"] + r["sectors"] - 1)
                 + struct.pack("<II", r["start"], r["sectors"]))
        if len(entry) != 16:
            raise ValueError("built a %d-byte entry" % len(entry))
        out[(n - 1) * 16:(n - 1) * 16 + 16] = entry
    present = {r["n"] for r in rows}
    for n in (2, 3, 4):
        if n not in present:
            out[(n - 1) * 16:(n - 1) * 16 + 16] = bytes(16)
    if bytes(out[0:16]) != live_p1:
        raise ValueError("partition 1's entry changed, and it must not")
    return bytes(out)


def parse_table(table66):
    """Read back what build_table produced, from the bytes alone."""
    if len(table66) != TABLE_LEN or table66[-2:] != b"\x55\xaa":
        raise ValueError("not a %d-byte table with a boot signature"
                         % TABLE_LEN)
    found = []
    for i in range(4):
        off = i * 16
        ptype = table66[off + 4]
        start, count = struct.unpack_from("<II", table66, off + 8)
        if count:
            found.append({"n": i + 1, "type": "%x" % ptype,
                          "start": start, "sectors": count})
    return found


def cmd_mbr(args):
    """Emit the 66 partition-table bytes, to be written with dd.

    WHY NOT sfdisk. The factory image that an SD card would run was searched
    for sfdisk's own operational strings and none matched, so its presence is
    not established - and a carve that depends on a tool which turns out to
    be missing is a carve abandoned half way, with the root filesystem
    already shrunk. `dd` is on every image here. Computing the bytes on this
    host also makes them reviewable before anything writes them.
    """
    rows, problems = layout()
    if problems:
        for p in problems:
            print("REFUSED: %s" % p, file=sys.stderr)
        return 1
    with open(args.sector0, "rb") as fh:
        sector0 = fh.read(512)
    try:
        table = build_table(sector0, rows)
    except ValueError as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        return 1

    live = parse_table(sector0[TABLE_OFF:TABLE_OFF + TABLE_LEN])
    print("the table now on the device")
    for p in live:
        print("  p%-2d type %-3s start %12d  %12d sectors  %8.1f MB"
              % (p["n"], p["type"], p["start"], p["sectors"],
                 mb(p["sectors"])))
    print("")
    print("the table these bytes would install")
    for p in parse_table(table):
        print("  p%-2d type %-3s start %12d  %12d sectors  %8.1f MB"
              % (p["n"], p["type"], p["start"], p["sectors"],
                 mb(p["sectors"])))

    # The one check that stops this being written to the wrong device. When
    # the board is booted from an SD card the eMMC may not be mmcblk2, and
    # dd does not ask.
    disk_id = struct.unpack_from("<I", sector0, 0x1b8)[0]
    print("")
    print("IDENTIFY THE TARGET BEFORE WRITING. This sector came from a disk")
    print("whose signature is 0x%08x. Booted from an SD card the eMMC may" % disk_id)
    print("not be %s, and dd will not ask which device it was handed."
          % DEVICE)
    print("Confirm all three before the write:")
    print("  blockdev --getsize64 <device>   must be %d"
          % (DEVICE_SECTORS * SECTOR))
    print("  dd if=<device> bs=1 skip=440 count=4 2>/dev/null | od -An -tx1")
    print("                                  must be the signature above")
    print("  the first partition must start at sector %d" % P1_START)

    if args.out:
        with open(args.out, "wb") as fh:
            fh.write(table)
        print("")
        print("wrote %s (%d bytes)" % (args.out, len(table)))
        print("")
        print("to install it, with the device confirmed:")
        print("  dd if=%s of=<device> bs=1 seek=%d count=%d conv=notrunc"
              % (os.path.basename(args.out), TABLE_OFF, TABLE_LEN))
        print("")
        print("This writes the four entries and the boot signature and")
        print("leaves the %d bytes of boot code before them untouched."
              % TABLE_OFF)
    return 0


def cmd_extract(args):
    """Pull the root filesystem out of a factory image, as a bank artifact.

    WHY THIS IS THE UPDATE UNIT. `mkfs.ext4` is absent from the board,
    measured, so the board cannot create a filesystem. A bank is therefore
    filled with a whole filesystem image rather than populated from an
    archive - and the factory image already contains exactly such a
    filesystem, in its second partition.

    THE OUTPUT IS GZIP, not xz: `xz` is absent from the board too, and the
    artifact has to be decompressed there.

    The archive is streamed. Nothing is unpacked to disk first, so this costs
    one pass and the space of the output.
    """
    import gzip as gziplib
    import tarfile

    out = os.path.abspath(args.out)
    if os.path.commonpath([out, REPO]) == REPO:
        print("REFUSED: %s is inside the repository. A root filesystem image "
              "is a credential-bearing disk image of one board's vendor "
              "system; .gitignore excludes image forms by name and this "
              "refusal does not depend on that." % out, file=sys.stderr)
        return 1
    if os.path.exists(out) and not args.force:
        print("REFUSED: %s exists. Pass --force to replace it." % out,
              file=sys.stderr)
        return 1

    with tarfile.open(args.archive, "r|gz") as tar:
        member = None
        for m in tar:
            if m.isfile() and m.name.endswith(".wic.gz"):
                member = m
                break
        if member is None:
            print("REFUSED: no .wic.gz member in %s" % args.archive,
                  file=sys.stderr)
            return 1
        print("source   %s" % member.name)
        fh = tar.extractfile(member)
        with gziplib.GzipFile(fileobj=fh) as gz:
            head = gz.read(512)
            if len(head) < 512 or head[510:512] != b"\x55\xaa":
                print("REFUSED: the image does not begin with a master boot "
                      "record", file=sys.stderr)
                return 1
            parts = []
            for i in range(4):
                off = 0x1be + 16 * i
                ptype = head[off + 4]
                start, count = struct.unpack_from("<II", head, off + 8)
                if count:
                    parts.append((i + 1, ptype, start, count))
            target = None
            for n, ptype, start, count in parts:
                if n == args.part:
                    target = (start, count)
            if target is None:
                print("REFUSED: the image has no partition %d. It has %s"
                      % (args.part, ", ".join("p%d" % p[0] for p in parts)),
                      file=sys.stderr)
                return 1
            start, count = target
            begin, length = start * SECTOR, count * SECTOR
            print("partition p%d   start sector %d, %d sectors, %.1f MB"
                  % (args.part, start, count, length / 1e6))
            if length > BANK_SECTORS * SECTOR:
                print("REFUSED: that partition is %.1f MB and a bank holds "
                      "%.1f MB" % (length / 1e6, mb(BANK_SECTORS)),
                      file=sys.stderr)
                return 1

            # Skip to the partition. The stream is sequential, so the only
            # way forward is to read and discard.
            skipped = 512
            while skipped < begin:
                chunk = gz.read(min(1 << 20, begin - skipped))
                if not chunk:
                    print("REFUSED: the image ended before partition %d "
                          "began" % args.part, file=sys.stderr)
                    return 1
                skipped += len(chunk)

            digest = hashlib.sha256()
            written = 0
            tmp = out + ".partial"
            with gziplib.open(tmp, "wb", compresslevel=6) as gzout:
                while written < length:
                    chunk = gz.read(min(1 << 22, length - written))
                    if not chunk:
                        break
                    digest.update(chunk)
                    gzout.write(chunk)
                    written += len(chunk)
                    if (written % (256 << 20)) < (1 << 22):
                        print("  %6.2f GB of %.2f GB"
                              % (written / 1e9, length / 1e9), flush=True)
            # A SHORT READ IS REFUSED, NOT RECORDED. An artifact that is
            # almost the partition produces a bank that almost mounts, and
            # the shortfall would be found at the first boot from it.
            if written != length:
                os.remove(tmp)
                print("REFUSED: read %d of %d bytes and kept nothing"
                      % (written, length), file=sys.stderr)
                return 1
            os.replace(tmp, out)

    meta = {
        "source_archive": os.path.basename(args.archive),
        "source_member": member.name,
        "partition": args.part,
        "uncompressed_bytes": length,
        "uncompressed_sha256": digest.hexdigest(),
        "compressed_bytes": os.path.getsize(out),
    }
    with open(out + ".json", "w", encoding="utf-8") as fh:
        json.dump(meta, fh, indent=2, sort_keys=True)
        fh.write("\n")
    print("")
    print("wrote %s" % out)
    print("  uncompressed   %d bytes (%.1f MB)" % (length, length / 1e6))
    print("  sha256         %s" % digest.hexdigest())
    print("  compressed     %d bytes (%.1f MB)"
          % (meta["compressed_bytes"], meta["compressed_bytes"] / 1e6))
    print("  sidecar        %s.json" % out)
    print("")
    print("The sidecar hash is of the UNCOMPRESSED bytes, which is what")
    print("`write` compares the bank against after writing it.")
    return 0


UENV_SOURCE = os.path.join(HERE, "uEnv.x8bank.txt")


def uenv_installable(text):
    """Strip comments, and refuse anything the loader would silently cut.

    Returns (installable text, list of problems). A non-empty list means
    nothing may be installed.

    THE INSTALLED FILE CARRIES NO COMMENTS AND NO BLANK LINES, and that is a
    deliberate removal of a dependency rather than tidiness. /boot.scr runs
    `env import -t` on this file, and whether that command skips a line
    beginning with `#` was NOT verified here - the stock uEnv.txt contains no
    comment and no blank line, so nothing on this board demonstrates either
    way. A wrong guess is a loader that imports a malformed environment at
    every boot, and the board that results cannot be recovered without the
    universal serial bus path that has never enumerated this unit.

    A CONTINUED VALUE IS KEPT. An earlier version of this function refused
    one, on a reading of the stored environment that is retracted in
    docs/MEASURED.md: the capture it compared against had been sorted, which
    separated all 57 continuation lines from the variables they belong to. The
    loader stores a continued value whole - `set_envsave` is 14 physical lines
    in the environment, complete - so the vendor's style is correct and this
    file carries three of the vendor's own values verbatim.

    A LINE THAT IS NEITHER A CONTINUATION NOR AN ASSIGNMENT IS REFUSED,
    because the loader skips it: a stray line of prose is deleted rather than
    reported.
    """
    out = []
    problems = []
    continuing = False
    for num, raw in enumerate(text.splitlines(), 1):
        if continuing:
            out.append(raw)
            continuing = raw.rstrip().endswith("\\")
            continue
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if not re.match(r"^[A-Za-z_][A-Za-z0-9_]*=", raw):
            problems.append(
                "line %d is neither an assignment nor a continuation of one; "
                "the loader would skip it without reporting anything" % num)
            continue
        out.append(raw)
        continuing = raw.rstrip().endswith("\\")
    return ("\n".join(out) + "\n" if out else ""), problems


def uenv_assignments(text):
    """Every `name=` at the start of a line that is not a continuation."""
    names = []
    continuing = False
    for raw in text.splitlines():
        if not continuing:
            stripped = raw.strip()
            if stripped and not stripped.startswith("#"):
                m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)=", raw)
                if m:
                    names.append(m.group(1))
        continuing = raw.rstrip().endswith("\\")
    return names


def uenv_values(text):
    """Every variable in the source, mapped to its list of physical lines.

    Used to hold the managed set to one line each. The unmanaged ones are the
    vendor's own multi-line values and are carried as they are.
    """
    values = {}
    name = None
    for raw in text.splitlines():
        if name is None:
            stripped = raw.strip()
            if not stripped or stripped.startswith("#"):
                continue
            m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)=", raw)
            if not m:
                continue
            name = m.group(1)
            values[name] = [raw]
        else:
            values[name].append(raw)
        if not raw.rstrip().endswith("\\"):
            name = None
    return values


def cmd_uenv(args):
    if not os.path.isfile(UENV_SOURCE):
        print("REFUSED: %s is missing" % UENV_SOURCE, file=sys.stderr)
        return 1
    with open(UENV_SOURCE, "r", encoding="utf-8") as fh:
        text = fh.read()
    installable, problems = uenv_installable(text)
    if problems:
        for p in problems:
            print("REFUSED: %s" % p, file=sys.stderr)
        return 1

    # PINNING THE ETHERNET ADDRESS, AND WHY IT IS AN ARGUMENT RATHER THAN A
    # LINE IN THE SOURCE. Measured 2026-11-28: this board's Ethernet address
    # is a value the loader generated once - its locally-administered bit is
    # set - and stored in the environment. The chip's address fuses read all
    # zero. So the address exists in exactly one place, on the eMMC's boot
    # partition, and losing that partition gives the board a new address, a
    # new lease, and breaks any reservation keyed to the old one.
    #
    # Assigning it here makes it survive an environment that is erased or
    # fails its checksum, because this file is imported at every boot.
    #
    # It is passed in rather than committed because a hardware address in a
    # tracked file is exactly what this repository is swept for, and the
    # selftest fails if one ever appears in the source.
    if args.ethaddr:
        if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}",
                            args.ethaddr):
            print("REFUSED: %r is not a hardware address" % args.ethaddr,
                  file=sys.stderr)
            return 1
        installable += ("ethaddr=%s\n" % args.ethaddr.lower())

    src_names = uenv_assignments(text)
    out_names = uenv_assignments(installable)
    if args.ethaddr:
        if out_names[-1] != "ethaddr":
            print("REFUSED: the pinned address did not become the last "
                  "assignment", file=sys.stderr)
            return 1
        out_names = out_names[:-1]
    if src_names != out_names:
        print("REFUSED: stripping changed which variables are defined.",
              file=sys.stderr)
        print("  source:    %s" % ", ".join(src_names), file=sys.stderr)
        print("  stripped:  %s" % ", ".join(out_names), file=sys.stderr)
        return 1
    if args.out:
        with open(args.out, "w", encoding="utf-8", newline="\n") as fh:
            fh.write(installable)
        print("wrote %s" % args.out)
    else:
        sys.stdout.write(installable)
    print("", file=sys.stderr)
    print("# %d variable(s), %d bytes installable (source is %d bytes)"
          % (len(out_names), len(installable.encode("utf-8")),
             len(text.encode("utf-8"))), file=sys.stderr)
    print("# the environment area is %d bytes and holds every variable the "
          "loader has, not just these" % ENV_FILE_SIZE, file=sys.stderr)
    return 0


def cmd_carve(args):
    """Print the install procedure. Nothing here is executed, by design."""
    rows, problems = layout()
    if problems:
        for p in problems:
            print("REFUSED: %s" % p, file=sys.stderr)
        return 1
    print("INSTALLING THE LAYOUT. This prints the procedure and executes")
    print("none of it. It was performed on this unit on 2026-11-28 and the")
    print("captures are in docs/MEASURED.md; what follows is what worked,")
    print("corrected where the first draft of it was wrong.")
    print("")
    print("WHY IT CANNOT RUN FROM THE SYSTEM BEING CARVED: a mounted ext4")
    print("filesystem cannot be shrunk, and the filesystem that has to")
    print("shrink is the one the commands would be running from. `resize2fs`")
    print("refuses, and a partition table edited under a mounted filesystem")
    print("whose size no longer matches it destroys that filesystem at the")
    print("next write.")
    print("")
    print("HOW THE ROOT WAS MOVED OFF THE eMMC, and this corrects an earlier")
    print("version of this text twice over:")
    print("")
    print("  NOT WITH THE BOOT-MODE SWITCHES. They do not select a card.")
    print("  SW1 BOOT SEL documents all-ON for serial download and all-OFF")
    print("  for normal boot, and nothing else. This text said twice that")
    print("  they select SD boot; see docs/bringup_sop.md for what they do.")
    print("")
    print("  WITH THE LOADER ENVIRONMENT. Set rootdev to the card's device")
    print("  number and reboot - `fw_setenv rootdev 1`, with bank_pending")
    print("  armed so a failure returns by itself. The loader reads its")
    print("  stored environment at every boot, which is measured, so this")
    print("  needs no switch, no cable and no reflash.")
    print("")
    print("  NOT THE FACTORY IMAGE ON THE CARD. It is an ostree deployment:")
    print("  no /usr, /bin or /sbin at its top level and no /boot/Image, so")
    print("  this loader configuration cannot boot it. A CLONE OF THE")
    print("  RUNNING ROOT was used instead, copied with tar and verified by")
    print("  reading every file back.")
    print("")
    print("WHICH TOOLS THE CLONE HAS, measured on it rather than inferred.")
    print("PRESENT: dd, e2fsck, resize2fs, sfdisk, blkid, partx, od, gzip,")
    print("findmnt, blockdev. ABSENT: mkfs.ext4, mke2fs, tune2fs, dumpe2fs -")
    print("because a clone of the installed system is missing whatever the")
    print("installed system is missing. So the data partition gets no")
    print("filesystem here; see step 8.")
    print("")
    print("With the board running from the SD card, %s unmounted:" % DEVICE)
    print("")
    print("  # 1. INVENTORY FIRST. A carve abandoned half way leaves the")
    print("  #    root filesystem already shrunk and the table not yet")
    print("  #    written, which is the one state nothing here recovers.")
    print("  for t in dd resize2fs e2fsck mkfs.ext4 mount od blockdev; do \\")
    print("    printf '%-12s ' $t; command -v $t || echo ABSENT; done")
    print("")
    print("  # 2. IDENTIFY THE TARGET. Booted from a card, the eMMC may not")
    print("  #    be %s. All three must agree before anything is written."
          % DEVICE)
    print("  blockdev --getsize64 <dev>      # must be %d"
          % (DEVICE_SECTORS * SECTOR))
    print("  dd if=<dev> bs=1 skip=440 count=4 2>/dev/null | od -An -tx1")
    print("                                  # must match the live signature")
    print("  dd if=<dev> bs=512 count=1 2>/dev/null | od -An -tx1 -v > s0.hex")
    print("")
    print("  # 3. keep what is on the board. Capture the bundle BEFORE")
    print("  #    step 5, which destroys the current root filesystem.")
    print("  python tools/x8state.py capture --host H --out <somewhere>")
    print("")
    print("  # 4. build the 66 table bytes from the device's OWN first")
    print("  #    sector, so partition 1's entry is copied rather than")
    print("  #    regenerated and the boot code is left alone.")
    print("  python tools/x8bank.py mbr --sector0 s0.bin --out table66.bin")
    print("")
    print("  # 5. check, then shrink, the existing root filesystem. If")
    print("  #    e2fsck turned out to be absent at step 1, resize2fs will")
    print("  #    refuse until the filesystem has been checked - get e2fsck")
    print("  #    onto the card system before starting.")
    print("  #")
    print("  #    THE SIZE IS IN MEBIBYTES, which is what resize2fs reads.")
    print("  #    This step first said %dM, the layout's decimal megabyte"
          % (int(mb(BANK_SECTORS)) - 64))
    print("  #    figure less a margin, which is %d bytes against a"
          % ((int(mb(BANK_SECTORS)) - 64) * 1024 * 1024))
    print("  #    partition of %d - a filesystem LARGER than the"
          % (BANK_SECTORS * SECTOR))
    print("  #    partition it is about to be given, with its last blocks")
    print("  #    inside bank 3. It would have mounted and passed a check.")
    print("  e2fsck -f %sp2" % DEVICE)
    print("  resize2fs %sp2 %dM" % (DEVICE, SHRINK_MIB))
    print("")
    print("  # 5a. VERIFY THE SHRINK BEFORE WRITING ANYTHING. A table")
    print("  #     written while the filesystem is still too large is the")
    print("  #     one state nothing here recovers.")
    print("  e2fsck -n -f %sp2 2>&1 | tail -1   # blocks x 4096 must be" % DEVICE)
    print("                                     # under %d"
          % (BANK_SECTORS * SECTOR))
    print("")
    print("  # 6. write the table with dd, NOT sfdisk, whose presence on the")
    print("  #    card image is not established.")
    print("  dd if=table66.bin of=<dev> bs=1 seek=%d count=%d conv=notrunc"
          % (TABLE_OFF, TABLE_LEN))
    print("  # read it back and confirm before going on")
    print("  dd if=<dev> bs=1 skip=%d count=%d 2>/dev/null | od -An -tx1"
          % (TABLE_OFF, TABLE_LEN))
    print("")
    print("  # 7. grow the filesystem back into its new, smaller partition")
    print("  resize2fs %sp2" % DEVICE)
    print("")
    print("  # 8. THE DATA PARTITION GETS NO FILESYSTEM HERE, and this step")
    print("  #    used to say the opposite. mkfs.ext4 is absent from the")
    print("  #    installed image AND from a clone of it, so there is no")
    print("  #    tool. Close it by one of: adding e2fsprogs' creation")
    print("  #    tools to a rebuilt image, writing a filesystem image onto")
    print("  #    p%d from the host the way a bank is filled, or formatting"
          % DATA_PART)
    print("  #    the card in a reader on another machine.")
    print("")
    print("  # 9. fill bank 3. `extract` pulls a root filesystem out of a")
    print("  #    factory image, but THAT IMAGE IS AN OSTREE DEPLOYMENT and")
    print("  #    this loader configuration cannot boot it, so a bank filled")
    print("  #    from it would be selected, fail and fall back. Clone the")
    print("  #    running bank instead, which is the only filesystem here")
    print("  #    that is known to boot.")
    print("  python tools/x8bank.py clone-bank --host H")
    print("")
    print("  # 10. install the chain. IT GOES IN THE STORED ENVIRONMENT,")
    print("  #     not in /uEnv.txt: a stored bootcmd replaces the loader's")
    print("  #     built-in default, and that default is the only thing that")
    print("  #     sources /boot.scr, which is the only thing that imports")
    print("  #     /uEnv.txt. So on any board past its first boot that file")
    print("  #     is never read. Measured - installing it and rebooting")
    print("  #     four times changed nothing, with no error anywhere.")
    print("  python tools/x8bank.py install-env --host H")
    print("  # and keep /uEnv.txt carrying the same chain, for the one path")
    print("  # that does read it: an erased or checksum-failed environment.")
    print("  python tools/x8bank.py install-uenv --host H --ethaddr <addr>")
    print("")
    print("  # 11. the coprocessor. A recovery image carries no reflash")
    print("  #     hold - confirmed by searching the stored image - so the")
    print("  #     first boot of a fresh system reflashes that core.")
    print("  #     Rewrite it afterwards with tools/m7load.py.")
    print("")
    print("KEEP THE OLD uEnv.txt, which install-uenv saves beside the new")
    print("one, and image the whole boot partition before starting. The")
    print("environment capture install-env writes is the third way back.")
    print("")
    # The order above assumes the chain is already installed, because it was
    # when this was performed. A board written from an image has no `rootdev`
    # at all, so step 6 cannot move the root and there is no trial counter to
    # return on - which sends a reader looking for a fault in the card.
    print("ON A BOARD JUST WRITTEN FROM AN IMAGE, READ docs/carve-from-fresh.md")
    print("FIRST. The order here assumes the two-bank chain is already in the")
    print("loader environment. A freshly written board has no `rootdev`, so")
    print("`install-env` has to run BEFORE the root can be moved to the card,")
    print("and until it does, a card that will not boot has no way back.")
    return 0


def parse_root(cmdline):
    """The (device, partition) a kernel command line names as its root.

    A pure function so the one thing that has already been got wrong here can
    be tested without a board. An earlier version captured only the partition
    number, and both the card's second partition and the eMMC's report 2, so a
    caller asking which bank was running got 2 while the board ran from the
    card - and would then have overwritten the eMMC's bank 3 as though it were
    the idle half of a pair it was not booted from.

    Anything that is not an mmcblk root - a root by identifier, by label, or
    on another kind of device - returns (None, None) rather than a guess,
    because every caller uses this to decide which device to write.
    """
    m = re.search(r"(?:^|\s)root=/dev/mmcblk(\d+)p(\d+)(?:\s|$)", cmdline)
    if not m:
        return None, None
    return int(m.group(1)), int(m.group(2))


# ------------------------------------------------------------- the board
def connect(host, password):
    import paramiko
    import sshtrust
    client = paramiko.SSHClient()
    sshtrust.configure(client, paramiko)
    try:
        client.connect(host, username=USER, password=password, timeout=30,
                       allow_agent=False, look_for_keys=False)
    except paramiko.BadHostKeyException as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        print(sshtrust.changed_key_help(host), file=sys.stderr)
        raise SystemExit(2)
    return client


class Board(object):
    """One connection, and the boot partition mounted only while in use.

    The FAT partition is left unmounted between operations. A boot partition
    mounted read-write is one power cut away from a filesystem the loader
    cannot read, and the loader cannot read it is the one failure this board
    has no local recovery from.
    """

    def __init__(self, host, password):
        self.password = password
        self.client = connect(host, password)
        self.mounted = None

    def sudo(self, cmd, timeout=180):
        # `-p ''` SILENCES THE PASSWORD PROMPT, and that is a correctness fix
        # rather than tidiness. With `2>&1` the prompt lands in the output
        # stream ahead of the command's first line, and `getenv` parses that
        # output by splitting each line on `=`. A line arriving as
        # "Password: rootpart=2" yields the name "Password: rootpart", which
        # is not one of the names asked for, so the variable was dropped and
        # reported UNSET. It reported exactly that for rootpart immediately
        # after a confirm, on a board whose stored rootpart was 2 - a set
        # selection shown as no selection at all.
        #
        # Whether sudo echoes the prompt differs between these images, so the
        # same tool read one bank correctly and the other wrongly.
        quoted = "'" + cmd.replace("'", "'\\''") + "'"
        stdin, stdout, _ = self.client.exec_command(
            "sudo -S -p '' sh -c %s 2>&1" % quoted, timeout=timeout)
        stdin.write(self.password + "\n")
        stdin.flush()
        out = stdout.read().decode("utf-8", "replace")
        return out, stdout.channel.recv_exit_status()

    def mount_boot(self, writable):
        mode = "rw" if writable else "ro"
        if self.mounted == mode:
            return True, ""
        if self.mounted:
            self.umount_boot()
        # A STALE MOUNT IS CLEARED RATHER THAN TREATED AS AN ERROR. `close()`
        # unmounts, but it cannot when the connection it would use has already
        # died - which is exactly what a crashed run leaves behind, and the
        # next run then refused with "already mounted on /run/x8bank-boot"
        # and no way forward that did not involve logging in by hand.
        out, rc = self.sudo("umount %s 2>/dev/null; mkdir -p %s && "
                            "mount -o %s %s %s"
                            % (MOUNT, MOUNT, mode, BOOT_PART, MOUNT))
        if rc != 0:
            return False, out.strip()
        out, rc = self.sudo("printf '%%s 0x0000 0x%x\\n' %s/uboot.env > %s"
                            % (ENV_FILE_SIZE, MOUNT, ENV_CONFIG))
        if rc != 0:
            return False, out.strip()
        self.mounted = mode
        return True, ""

    def umount_boot(self):
        if not self.mounted:
            return
        self.sudo("umount %s 2>/dev/null; rmdir %s 2>/dev/null; rm -f %s"
                  % (MOUNT, MOUNT, ENV_CONFIG))
        self.mounted = None

    def getenv(self, names):
        """Read loader variables. Missing comes back as None.

        AN EMPTY VALUE IS REPORTED AS MISSING, because on this board the two
        cannot be told apart. Measured: this fw_printenv prints `name=` and
        exits 0 for a variable that is not in the environment at all, so a
        caller distinguishing them would be acting on a difference the tool
        cannot see. The loader agrees - `test "${rootpart}" = ""` is true in
        both cases, which is what the boot script's guard relies on.
        """
        ok, err = self.mount_boot(False)
        if not ok:
            return None, err
        out, _ = self.sudo("for v in %s; do fw_printenv -c %s $v 2>/dev/null "
                           "|| echo \"$v=\"; done"
                           % (" ".join(names), ENV_CONFIG))
        # THE NAME IS MATCHED AT THE END OF WHATEVER PRECEDES IT, not by
        # splitting the line and hoping the left side is clean. Silencing the
        # password prompt removes the one known way a line gets a prefix; this
        # removes the class, because a dropped variable is reported as an
        # unset one and nothing distinguishes the two downstream.
        env = {}
        for line in out.splitlines():
            if "=" not in line:
                continue
            k, v = line.split("=", 1)
            k = k.strip()
            if k not in names:
                tail = k.rsplit(None, 1)[-1] if k.split() else ""
                if tail in names:
                    k = tail
            if k in names:
                env[k] = v.strip() or None
        missing = [n for n in names if n not in env]
        if missing:
            return None, ("no reading at all came back for %s; the output "
                          "was %r" % (", ".join(missing), out[:160]))
        return env, None

    def setenv(self, pairs):
        """Write loader variables. A value of None deletes the variable."""
        ok, err = self.mount_boot(True)
        if not ok:
            return False, err
        # THE VALUE IS QUOTED, AND THAT IS A CORRECTNESS FIX. Without the
        # quotes `fw_setenv -c <cfg> <name> <value>` receives one argument per
        # WORD of the value, and this fw_setenv stores the first one and
        # discards the rest - with exit status 0 and nothing on stderr.
        #
        # Every variable this tool had written until 2026-11-29 was a single
        # word, so it never showed. It showed the first time a multi-word
        # value was written: the loader's 16-name `overlays` list came back as
        # `ov_som_lbee5kl1dx` alone, which is a board that boots with no
        # bridge link, no wireless and no carrier peripherals, and nothing
        # reporting a failure. Caught by reading the value back, which is why
        # callers do that.
        #
        # sudo() wraps the whole command in single quotes and escapes any
        # inside it, so these quotes survive both shells.
        args = []
        for k, v in pairs:
            if v is None:
                args.append(k)
            else:
                args.append("%s '%s'" % (k, v))
        # One fw_setenv per variable: the tool rewrites the whole block each
        # time, and a single failure part way through a list would otherwise
        # leave a half-applied selection with nothing saying which half.
        applied = []
        for a in args:
            out, rc = self.sudo("fw_setenv -c %s %s" % (ENV_CONFIG, a))
            if rc != 0:
                return False, ("%s failed: %s; applied first: %s"
                               % (a, out.strip()[:120], ", ".join(applied)))
            applied.append(a.split()[0])
        return True, ""

    def partitions(self):
        out, rc = self.sudo("sfdisk -d %s" % DEVICE)
        if rc != 0:
            return None, out.strip()
        parts = {}
        for line in out.splitlines():
            m = re.match(r"^%sp(\d+)\s*:\s*start=\s*(\d+),\s*size=\s*(\d+)"
                         % re.escape(DEVICE), line)
            if m:
                parts[int(m.group(1))] = {"start": int(m.group(2)),
                                          "sectors": int(m.group(3))}
        return parts, None

    def running_root_full(self):
        """The device AND partition the kernel was given as its root.

        BOTH NUMBERS, because the partition alone cannot tell a bank from a
        card. A root on the card's second partition and a root on the eMMC's
        second partition both report 2, and an earlier version of this
        returned only that - so a tool deciding which bank to overwrite from
        it would have written the eMMC while the board ran from the card,
        believing the eMMC's partition 2 was the one in use.
        """
        out, _ = self.sudo("cat /proc/cmdline")
        return parse_root(out)

    def running_root(self):
        return self.running_root_full()[1]

    def close(self):
        self.umount_boot()
        self.client.close()


STATE_VARS = ("rootpart", "rootdev", "bank_known_good", "rootdev_good",
              "bank_pending", "bootcount", "bootlimit", "k_path", "dtb_path",
              "k_path_good", "dtb_path_good")

# What the new boot configuration reads, does not define, and cannot boot
# without. An undefined name expands to the empty string with no message, and
# `root=/dev/mmcblk${rootdev}p2` with rootdev empty is a kernel that loads and
# then waits on rootwait forever.
#
# Two other inherited names are deliberately NOT listed, because an empty
# value for either is harmless and refusing on one would be a gate firing on
# a working board. `filesize` is set by the loader itself at each fatload, so
# it has no value to check before one happens. `envsave` empty makes
# bootcmd_saveenv skip its save, and the boot counter does its own save.
# `devnum` is NOT listed, although bg_rootdev reads it. It is the first of
# three fallbacks there and the chain copes with it being unset, so refusing
# an install over it would be a check firing on a board that works.
INHERITED_VARS = ("console", "fdt_addr", "fdt_file", "image", "loadaddr")

# The variables `install-env` writes into the stored environment, which is
# where the chain actually runs: measured 2026-11-28, a stored bootcmd
# replaces the loader's built-in default, so /boot.scr is never sourced and
# /uEnv.txt is never imported on a board whose environment has been saved.
#
# EVERY ONE OF THESE MUST BE A SINGLE PHYSICAL LINE in the source, because
# each is written with one `fw_setenv` call as a single shell argument,
# carried through a shell, sudo and another shell. A value containing newlines
# has to survive all three to arrive intact, and one that arrives altered is
# installed without complaint.
#
# WHAT IS DELIBERATELY ABSENT: bootcmd_ovl, bootcmd_ovl_auto_detect,
# set_envsave, bootcmd_saveenv and bootcmd_run. Those are the vendor's working
# multi-line values, already in the environment, and the two-bank scheme needs
# no change to any of them - the overlay loop is pointed at the selected bank
# by setting ovldev and ovlpart, which it already reads.
# HOW FAR THE ROOT FILESYSTEM IS SHRUNK BEFORE THE TABLE IS WRITTEN, in the
# units `resize2fs` takes. Its `M` suffix is MEBIBYTES, and the layout above
# is printed in decimal megabytes - a bank is 4295 MB and 4096 MiB, the same
# 8388608 sectors said two ways.
#
# THE FIRST VERSION OF THIS WAS THE DECIMAL NUMBER MINUS A MARGIN, 4230, which
# resize2fs reads as 4230 MiB = 4435476480 bytes against a partition of
# 4294967296. That leaves the filesystem 140 MiB LARGER than the partition it
# is about to be given, and a filesystem whose last blocks lie outside its
# partition is corrupted by the next write to whatever follows it - here, the
# start of bank 3. It would have mounted and passed a check immediately after
# the carve.
#
# The margin is taken off and the filesystem is grown back into the partition
# afterwards, so the exact figure only has to be smaller.
SHRINK_MIB = BANK_SECTORS * SECTOR // (1024 * 1024) - 96

MANAGED_VARS = ("bootlimit", "bg_rootpart", "bg_rootdev", "bg_known_good",
                "bg_dev_good", "bg_force_bank2", "bg_kpath", "bg_overlays",
                "bootcmd_bankguard", "bc_revert", "bc_count",
                "bootcmd_bankcount", "dtb_fat", "dtb_bank", "bootcmd_dtb",
                "k_fat", "k_bank", "bootcmd_load_k", "bootcmd_args",
                "bootcmd")


def require_two_banks(board):
    """Refuse every board operation until the layout is actually installed.

    A single-bank board is the state this tool exists to change, and running
    a bank operation against one would either write over the running root
    filesystem or point the loader at a partition that does not exist.
    """
    parts, err = board.partitions()
    if err:
        return None, "could not read the partition table: %s" % err
    missing = [p for p in BANKS if p not in parts]
    if missing:
        return None, ("this board has no bank %s. Its table is %s, which is "
                      "the single-bank layout. Run `carve` for the install "
                      "procedure; nothing here operates on a single-bank "
                      "board."
                      % (" or ".join(str(m) for m in missing),
                         ", ".join("p%d" % n for n in sorted(parts))))
    for p in BANKS:
        if parts[p]["sectors"] < BANK_SECTORS:
            return None, ("p%d is %d sectors and the layout calls for "
                          "%d. A bank too small for an image is a write that "
                          "fails part way through."
                          % (p, parts[p]["sectors"], BANK_SECTORS))
    return parts, None


def cmd_status(args):
    board = Board(args.host, need_password())
    try:
        parts, err = board.partitions()
        print("partition table")
        if err:
            print("  unreadable: %s" % err)
        else:
            for n in sorted(parts):
                print("  p%-2d start %12d  %12d sectors  %8.1f MB"
                      % (n, parts[n]["start"], parts[n]["sectors"],
                         mb(parts[n]["sectors"])))
            two = all(p in parts for p in BANKS)
            print("  -> %s" % ("two banks present" if two
                               else "SINGLE BANK: the layout is not installed"))
        # The device is printed as well as the partition, because a person
        # reading this to decide what to do next cannot tell a card boot from
        # a bank boot otherwise: both report partition 2.
        rdev, running = board.running_root_full()
        print("")
        if running is None:
            print("running root filesystem: could not read /proc/cmdline")
        elif rdev == EMMC_DEVNUM:
            print("running root filesystem: p%d, on the eMMC" % running)
        else:
            print("running root filesystem: p%d on multimedia card device "
                  "%d, which is NOT where the banks are" % (running, rdev))

        env, err = board.getenv(STATE_VARS)
        print("")
        print("loader environment")
        if err:
            print("  unreadable: %s" % err)
            return 1
        for k in STATE_VARS:
            v = env.get(k)
            print("  %-16s %s" % (k, "<unset>" if v is None else v))

        print("")
        rp = env.get("rootpart")
        pending = env.get("bank_pending")
        good = env.get("bank_known_good")
        if rp is None:
            print("The loader has no bank selection stored, so it boots the")
            print("way this board boots today: bank 2, kernel from the FAT")
            print("partition. That is the intended behavior with no state.")
        else:
            print("selected bank p%s, fallback p%s" % (rp, good or "2"))
        if pending:
            print("A BANK IS ON TRIAL: p%s, with bootcount %s of bootlimit "
                  "%s." % (pending, env.get("bootcount") or "0",
                           env.get("bootlimit") or "unset"))
            if running is not None and str(running) != str(pending):
                print("The running root is p%d, which is NOT the bank on "
                      "trial. The trial boot has not happened yet, or it "
                      "failed and the loader fell back." % running)
            else:
                print("The running root IS the bank on trial, so `confirm` "
                      "would accept it.")
        elif rp is not None:
            print("No bank is on trial.")
        return 0
    finally:
        board.close()


def cmd_install_uenv(args):
    """Put the generated boot configuration on the boot partition.

    THE STOCK FILE IS KEPT BESIDE IT, and the whole partition was imaged
    before the carve, so there are two ways back. The stock copy on the
    partition is the one that can be restored from the board itself; the image
    is the one that survives the partition.

    WHAT IS VERIFIED BEFORE WRITING. Every variable the new configuration
    reads and does not define has to already have a value in the stored
    environment. The loader expands an undefined name to the empty string and
    says nothing, so `root=/dev/mmcblk${rootdev}p2` with rootdev empty gives a
    kernel that loads and then waits on rootwait forever - on a board with no
    console and no universal serial bus path that has ever enumerated.

    WHAT IS VERIFIED AFTER WRITING: the installed bytes are hashed on the
    board and compared with the hash of what was generated here, which catches
    a short write to the FAT partition. Without that hash a short write
    surfaces at the next boot, as a loader importing a truncated environment
    on a board with no console to report it.
    """
    if not os.path.isfile(UENV_SOURCE):
        print("REFUSED: %s is missing" % UENV_SOURCE, file=sys.stderr)
        return 1
    with open(UENV_SOURCE, "r", encoding="utf-8") as fh:
        text = fh.read()
    installable, problems = uenv_installable(text)
    if problems:
        for p in problems:
            print("REFUSED: %s" % p, file=sys.stderr)
        return 1
    if args.ethaddr:
        if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}",
                            args.ethaddr):
            print("REFUSED: %r is not a hardware address" % args.ethaddr,
                  file=sys.stderr)
            return 1
        installable += ("ethaddr=%s\n" % args.ethaddr.lower())
    blob = installable.encode("utf-8")
    want = hashlib.sha256(blob).hexdigest()
    names = uenv_assignments(installable)
    print("generated %d bytes, %d variables, sha256 %s"
          % (len(blob), len(names), want[:16]))

    board = Board(args.host, need_password())
    try:
        env, err = board.getenv(INHERITED_VARS)
        if err:
            print("REFUSED: could not read the loader environment: %s" % err,
                  file=sys.stderr)
            return 1
        print("")
        print("what the new configuration reads and does not define:")
        missing = []
        for k in INHERITED_VARS:
            v = env.get(k)
            print("  %-10s %s" % (k, "MISSING" if v is None else v))
            if v is None:
                missing.append(k)
        if missing:
            print("")
            print("REFUSED: the stored environment has no value for %s, and "
                  "the new configuration does not define one"
                  % ", ".join(missing), file=sys.stderr)
            return 1

        if args.dry_run:
            print("")
            print("--dry-run: nothing written")
            return 0

        ok, err = board.mount_boot(True)
        if not ok:
            print("REFUSED: could not mount the boot partition: %s" % err,
                  file=sys.stderr)
            return 1
        out, rc = board.sudo("test -f %s/uEnv.txt" % MOUNT)
        if rc != 0:
            print("REFUSED: %s/uEnv.txt does not exist, so this is not the "
                  "boot partition this was written for" % MOUNT,
                  file=sys.stderr)
            return 1
        out, _ = board.sudo("test -f %s/uEnv.txt.stock && echo kept || "
                            "(cp %s/uEnv.txt %s/uEnv.txt.stock && "
                            "echo saved)" % (MOUNT, MOUNT, MOUNT))
        print("")
        print("the stock file on the partition: %s" % out.strip())

        staged = "/tmp/x8bank-uEnv.txt"
        sftp = board.client.open_sftp()
        with sftp.file(staged, "wb") as fh:
            fh.write(blob)
        sftp.close()
        out, rc = board.sudo("sha256sum %s | cut -d' ' -f1" % staged)
        if out.strip() != want:
            print("REFUSED: the staged copy hashes %s, not %s"
                  % (out.strip()[:16], want[:16]), file=sys.stderr)
            return 1
        print("staged on the board and hashed: matches")

        out, rc = board.sudo("cp %s %s/uEnv.txt && sync" % (staged, MOUNT))
        if rc != 0:
            print("REFUSED: the copy failed: %s" % out.strip(),
                  file=sys.stderr)
            return 1
        out, _ = board.sudo("sha256sum %s/uEnv.txt | cut -d' ' -f1" % MOUNT)
        got = out.strip()
        print("installed and hashed:           %s"
              % ("matches" if got == want else "MISMATCH %s" % got[:16]))
        if got != want:
            board.sudo("cp %s/uEnv.txt.stock %s/uEnv.txt && sync"
                       % (MOUNT, MOUNT))
            print("REFUSED: the installed file does not match; the stock "
                  "file has been put back", file=sys.stderr)
            return 1
        out, _ = board.sudo("ls -la %s" % MOUNT)
        print("")
        print(out.rstrip())
        board.sudo("rm -f %s" % staged)
        board.umount_boot()
        print("")
        print("INSTALLED. Nothing boots differently yet: with no bank")
        print("selection stored, the new configuration loads the kernel and")
        print("device tree from this same FAT partition, through commands")
        print("byte-identical to the stock ones.")
        print("")
        print("The way back, from the board: mount the partition and copy")
        print("uEnv.txt.stock over uEnv.txt. The way back if the partition")
        print("itself is lost: the pre-carve image of it.")
        return 0
    finally:
        board.close()


def cmd_install_env(args):
    """Write the two-bank chain into the STORED loader environment.

    WHY HERE AND NOT INTO /uEnv.txt. Measured 2026-11-28: a stored `bootcmd`
    replaces the loader's built-in default, and the built-in default is the
    only thing that sources /boot.scr, which is the only thing that imports
    /uEnv.txt. So on a board whose environment has been saved once - which is
    every board past its first boot - /uEnv.txt is never read. Installing a
    new copy of it and rebooting four times changed nothing at all, with no
    error anywhere. The stored environment is where the chain runs.

    `bootcmd` IS WRITTEN LAST, and that ordering is the safety property. Every
    other variable is inert until `bootcmd` names it, so a failure part way
    through leaves the previous chain running and the board booting exactly as
    it did. A `bootcmd` written first would hand the loader a chain whose
    pieces were not all there yet.

    EACH VALUE IS READ BACK AND COMPARED. It travels as a single shell
    argument through a shell, sudo and another shell, and a value that arrives
    altered would otherwise be installed without complaint.

    The previous value of every variable touched is written to a local file
    first, so there is a way back that does not depend on this tool.
    """
    if not os.path.isfile(UENV_SOURCE):
        print("REFUSED: %s is missing" % UENV_SOURCE, file=sys.stderr)
        return 1
    with open(UENV_SOURCE, "r", encoding="utf-8") as fh:
        text = fh.read()
    values = uenv_values(text)

    plan = []
    for name in MANAGED_VARS:
        if name not in values:
            print("REFUSED: %s defines no %s" % (UENV_SOURCE, name),
                  file=sys.stderr)
            return 1
        lines = values[name]
        if len(lines) != 1:
            print("REFUSED: %s spans %d lines and is written as one shell "
                  "argument" % (name, len(lines)), file=sys.stderr)
            return 1
        value = lines[0].split("=", 1)[1]
        if "'" in value:
            print("REFUSED: %s contains a single quote, which would not "
                  "survive the quoting on the way to the board" % name,
                  file=sys.stderr)
            return 1
        plan.append((name, value))
    # bootcmd last, whatever order the source happens to list it in.
    plan.sort(key=lambda nv: nv[0] == "bootcmd")

    print("%d variable(s) to write, bootcmd last" % len(plan))
    board = Board(args.host, need_password())
    try:
        env, err = board.getenv(INHERITED_VARS)
        if err:
            print("REFUSED: could not read the environment: %s" % err,
                  file=sys.stderr)
            return 1
        missing = [k for k in INHERITED_VARS if env.get(k) is None]
        if missing:
            print("REFUSED: the environment has no value for %s, and the "
                  "chain does not define one" % ", ".join(missing),
                  file=sys.stderr)
            return 1

        before, err = board.getenv([n for n, _ in plan])
        if err:
            print("REFUSED: could not read the current values: %s" % err,
                  file=sys.stderr)
            return 1
        stamp = time.strftime("%Y%m%d-%H%M%S")
        # In the working directory rather than the repository, and ignored by
        # name there as well, because it is a capture of one board's
        # environment and a committed one would carry that board's hardware
        # address into the tree.
        backup = os.path.abspath(args.backup or
                                 os.path.join(os.getcwd(),
                                              "env-before-%s.txt" % stamp))
        with open(backup, "w", encoding="utf-8", newline="\n") as fh:
            for name, _ in plan:
                v = before.get(name)
                fh.write("%s=%s\n" % (name, "" if v is None else v))
        print("previous values written to %s" % backup)
        print("")

        if args.dry_run:
            for name, value in plan:
                was = before.get(name)
                print("  %-20s %s" % (name, "new" if was is None else "replaces a value"))
                print("      %s" % value)
            print("")
            print("--dry-run: nothing written")
            return 0

        ok, err = board.mount_boot(True)
        if not ok:
            print("REFUSED: could not mount the boot partition: %s" % err,
                  file=sys.stderr)
            return 1
        written = 0
        for name, value in plan:
            out, rc = board.sudo("fw_setenv -c %s %s '%s'"
                                 % (ENV_CONFIG, name, value))
            if rc != 0:
                print("  %-20s FAILED: %s" % (name, out.strip()))
                print("")
                print("REFUSED part way through. bootcmd is written last, so "
                      "the chain that was running before is still the chain "
                      "that runs.", file=sys.stderr)
                return 1
            back, _ = board.sudo("fw_printenv -c %s %s 2>/dev/null || true"
                                 % (ENV_CONFIG, name))
            got = back.strip().split("=", 1)[1] if "=" in back else ""
            if got != value:
                print("  %-20s MISMATCH" % name)
                print("      wrote: %s" % value)
                print("      read:  %s" % got)
                print("")
                print("REFUSED: the value did not arrive intact.",
                      file=sys.stderr)
                return 1
            written += 1
            print("  %-20s ok" % name)
        board.umount_boot()
        print("")
        print("WROTE %d variable(s), each read back and compared." % written)
        print("")
        print("The chain is now live and takes effect at the next restart.")
        print("With no bank selection stored, bootcmd_bankguard defaults to")
        print("p2 on this device and the loads come from the FAT")
        print("partition, which is how the board boots today.")
        print("")
        print("The way back: fw_setenv each name in")
        print("  %s" % backup)
        return 0
    finally:
        board.close()


def gz_measure(path, chunk=1 << 20):
    """The uncompressed length and digest of a gzip file, without storing it.

    Needed because a compressed bank is written by streaming it through the
    board rather than staging it: the comparison afterwards is against the
    bytes that were sent, and they never exist anywhere as a file.
    """
    h = hashlib.sha256()
    total = 0
    d = zlib.decompressobj(zlib.MAX_WBITS | 16)
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(chunk), b""):
            out = d.decompress(block)
            if out:
                h.update(out)
                total += len(out)
    out = d.flush()
    if out:
        h.update(out)
        total += len(out)
    return total, h.hexdigest()


def cmd_write(args):
    """Copy a root filesystem image into the bank that is not running.

    A `.gz` IS STREAMED THROUGH THE BOARD, NOT STAGED ON IT. The uncompressed
    root filesystem for this machine is about a gigabyte, /tmp is a memory
    filesystem, and the board has under two gigabytes of memory in total - so
    staging it would either fail or push the running system into reclaim while
    a partition is being written. The compressed bytes go over the connection
    into `gunzip -c | dd`, and nothing is held anywhere.

    The digest compared afterwards is computed here while reading the same
    compressed file, so it describes the bytes that were actually sent.
    """
    if not os.path.isfile(args.image):
        print("REFUSED: %s is not a file" % args.image, file=sys.stderr)
        return 1
    compressed = args.image.endswith(".gz")
    if compressed:
        size, want_hash = gz_measure(args.image)
        print("%s holds %.1f MB uncompressed, sha256 %s"
              % (os.path.basename(args.image), size / 1e6, want_hash[:16]))
    else:
        size = os.path.getsize(args.image)
        want_hash = None
    if size > BANK_SECTORS * SECTOR:
        print("REFUSED: the image is %.1f MB and a bank holds %.1f MB"
              % (size / 1e6, mb(BANK_SECTORS)), file=sys.stderr)
        return 1

    board = Board(args.host, need_password())
    try:
        parts, err = require_two_banks(board)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        running, err = emmc_root(board)
        if err:
            print("REFUSED: %s. Writing the wrong bank destroys a filesystem."
                  % err, file=sys.stderr)
            return 1
        err = no_trial_pending(board)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        target = BANKS[0] if running == BANKS[1] else BANKS[1]
        print("running from p%d, so the target is p%d" % (running, target))
        if args.dry_run:
            print("DRY RUN: would write %.1f MB to %sp%d"
                  % (size / 1e6, DEVICE, target))
            return 0

        stage = "/tmp/x8bank-image"
        if compressed:
            print("%.1f MB compressed -> %.1f MB into p%d; the compressed "
                  "artifact is staged on disk and the uncompressed one is "
                  "never written to a file"
                  % (os.path.getsize(args.image) / 1e6, size / 1e6, target))
            # `sudo -S` takes the password from the first line of standard
            # input and hands the rest to the command, so the compressed
            # stream follows it on the same channel.
            # THE COMPRESSED FILE IS PUT ON THE REAL FILESYSTEM FIRST, and
            # only then decompressed into the bank. Two earlier designs were
            # worse:
            #
            #   staging the UNCOMPRESSED image in /tmp - about a gigabyte on
            #   a memory filesystem, on a board with under two gigabytes of
            #   memory, while a partition is being written
            #
            #   piping the compressed bytes through a remote `sudo`'s
            #   standard input - which failed twice, once part way through a
            #   200 MB write with "Socket is closed" and a partial bank to
            #   show for it
            #
            # The compressed artifact is a fifth of the size and the running
            # bank has room for it on disk, so neither trade is necessary.
            # The login account's own home, read from the board rather than
            # written as one image's account name.
            home = board.client.exec_command(
                'printf %s "$HOME"')[1].read().decode().strip()
            if not home.startswith("/"):
                print("REFUSED: could not read the login account's home on "
                      "the board (got %r)" % home, file=sys.stderr)
                return 1
            stage = home + "/x8bank-image.gz"
            total = os.path.getsize(args.image)
            local_gz = hashlib.sha256()
            with open(args.image, "rb") as fh:
                for block in iter(lambda: fh.read(1 << 20), b""):
                    local_gz.update(block)
            out, _ = board.sudo("df --output=avail -k %s | tail -1" % home)
            try:
                avail = int(out.strip()) * 1024
            except ValueError:
                avail = 0
            if avail and avail < total * 1.1:
                print("REFUSED: %s has %.1f MB free and the artifact "
                      "is %.1f MB" % (home, avail / 1e6, total / 1e6),
                      file=sys.stderr)
                return 1
            print("  staging %.1f MB on disk (%.1f MB free)"
                  % (total / 1e6, avail / 1e6))
            board.client.exec_command("rm -f %s" % stage)[1].read()
            sftp = board.client.open_sftp()
            sftp.put(args.image, stage)
            sftp.close()
            out, _ = board.sudo("sha256sum %s | cut -d' ' -f1" % stage)
            if out.strip() != local_gz.hexdigest():
                board.sudo("rm -f %s" % stage)
                print("REFUSED: the staged artifact hashes %s, not %s"
                      % (out.strip()[:16], local_gz.hexdigest()[:16]),
                      file=sys.stderr)
                return 1
            print("  staged and hashed: matches")
            out, rc = board.sudo("gunzip -c %s | dd of=%sp%d bs=4M "
                                 "conv=fsync status=none && sync"
                                 % (stage, DEVICE, target), timeout=3600)
            board.sudo("rm -f %s" % stage)
            if rc != 0:
                print("FAILED: exit %d: %s" % (rc, out.strip()[:300]),
                      file=sys.stderr)
                print("p%d now holds a partial write and must not be "
                      "activated." % target, file=sys.stderr)
                return 1
        else:
            print("writing %.1f MB ..." % (size / 1e6))
            sftp = board.client.open_sftp()
            with open(args.image, "rb") as fh:
                sftp.putfo(fh, stage, confirm=True)
            sftp.close()
            out, rc = board.sudo("dd if=%s of=%sp%d bs=4M conv=fsync "
                                 "status=none && sync"
                                 % (stage, DEVICE, target), timeout=1800)
            if rc != 0:
                board.sudo("rm -f %s" % stage)
                print("FAILED: %s" % out.strip()[:300], file=sys.stderr)
                return 1

        # Read the bank back and hash exactly as many bytes as were written.
        # dd reporting success is a statement about dd; the digest is a
        # statement about what is on the device.
        if compressed:
            # Already measured, from the same file that was streamed, so this
            # digest describes the bytes that went over the connection.
            local = hashlib.sha256()
            local_hex = want_hash
        else:
            local = hashlib.sha256()
            with open(args.image, "rb") as fh:
                for chunk in iter(lambda: fh.read(1 << 20), b""):
                    local.update(chunk)
            local_hex = None
        out, rc = board.sudo("dd if=%sp%d bs=512 count=%d status=none | "
                             "sha256sum" % (DEVICE, target,
                                            (size + SECTOR - 1) // SECTOR),
                             timeout=1800)
        board.sudo("rm -f %s" % stage)
        remote = out.split()[0] if out.split() else ""
        # The image is padded up to a sector boundary on the device, so the
        # comparison is made over the padded length on both sides. A
        # compressed source whose length is already a whole number of sectors
        # needs no padding, and this image is exactly 1997850 of them.
        pad = (-size) % SECTOR
        if local_hex is None:
            if pad:
                local.update(b"\x00" * pad)
            local_hex = local.hexdigest()
        elif pad:
            print("REFUSED: a compressed image whose length is not a whole "
                  "number of sectors cannot be compared without staging it",
                  file=sys.stderr)
            return 1
        if remote != local_hex:
            print("FAILED: the bank does not match the image.",
                  file=sys.stderr)
            print("  image  %s" % local_hex, file=sys.stderr)
            print("  bank   %s" % remote, file=sys.stderr)
            print("The bank now holds something that is neither the old "
                  "contents nor the new image, so it must not be activated.",
                  file=sys.stderr)
            return 1
        print("p%d written and verified, sha256 %s" % (target, local_hex))
        print("")
        print("Nothing boots differently yet. `activate` is a separate verb,")
        print("so a written bank can be inspected before it is selected.")
        return 0
    finally:
        board.close()


def no_trial_pending(board):
    """Refuse to fill a bank while the other one is on trial.

    Returns None when it is safe, or a message.

    WHILE A TRIAL IS PENDING THE INACTIVE BANK IS THE FALLBACK. That is the
    whole arrangement: the bank that was running is kept until the new one
    proves itself. So filling the inactive bank during a trial overwrites the
    only thing the automatic revert has to return to - and the revert would
    then point the loader at a bank being written underneath it.

    Found by sweeping the verbs after `clone-bank` was added: with bank 3 on
    trial, `clone-bank --dry-run` correctly named bank 2 as its target, and
    bank 2 was at that moment the recorded fallback.
    """
    env, err = board.getenv(["bank_pending", "bank_known_good"])
    if err:
        return ("the loader environment could not be read, so whether a bank "
                "is on trial is unknown: %s" % err)
    pending = env.get("bank_pending")
    if not pending:
        return None
    return ("p%s is on trial, so the bank this would fill is the fallback the "
            "automatic revert returns to. Confirm the trial or revert it "
            "first." % pending)


def emmc_root(board):
    """The running root's bank number, refusing anything not on the eMMC.

    Returns (partition, None) or (None, message).

    EVERY VERB THAT DECIDES WHICH BANK TO TOUCH NEEDS THE DEVICE AND NOT ONLY
    THE PARTITION. Both banks are on the eMMC, and the card's second partition
    is also numbered 2, so a board booted from a card reports a bank number it
    is not running from - and a verb picking "the other bank" from that would
    act on the eMMC while believing it was looking at the running pair.

    The check was added to `activate` first and the other verbs kept the hole
    for a while afterwards, found by sweeping for the accessor rather than by
    reading the code again. It lives in one function now so the next verb
    inherits it.
    """
    dev, part = board.running_root_full()
    if part is None:
        return None, ("the running root could not be read from /proc/cmdline, "
                      "so the bank in use cannot be identified")
    if dev != EMMC_DEVNUM:
        return None, ("the running root is on multimedia card device %s and "
                      "the banks are on device %d, so the running bank cannot "
                      "be told from here" % (dev, EMMC_DEVNUM))
    if part not in BANKS:
        return None, ("the running root is p%d, which is not one of the banks "
                      "%s" % (part, BANKS))
    return part, None


def cmd_clone_bank(args):
    """Copy the running bank onto the other one, entirely on the board.

    WHY THIS EXISTS ALONGSIDE `write`. A bank has to hold a filesystem this
    loader configuration can actually boot, and the only such filesystem
    available here is the running one: the vendor factory image is an ostree
    deployment with no /boot/Image and no /usr at its top level, so a bank
    filled from it would be selected, fail, and fall back. Cloning the running
    bank gives a second bootable bank now, which is what makes `activate`,
    `confirm` and `revert` testable at all.

    THE SOURCE IS MOUNTED AND LIVE, SO THIS IS NOT A BYTE-FOR-BYTE COPY and
    must not be verified as one. `write` hashes the whole bank against the
    image it was given, which is sound for a file that cannot change. Here the
    source is the running root: blocks written early can be superseded while
    later ones are still being read, so a digest of the two devices would
    differ for a copy that is perfectly good. Hashing them and reporting a
    mismatch would be a measurement of the method, not of the result.

    WHAT IS CHECKED INSTEAD, and each answers a different way for it to fail:

      e2fsck on the target        the copy is a consistent filesystem, the
                                  journal replayed and the metadata sound
      the kernel path resolves    the loader can find a kernel in it, which
                                  is the gate `activate` applies anyway
      a file census and digests   the contents arrived, compared against the
                                  same files on the running source

    THE COPY CARRIES THE SOURCE'S FILESYSTEM IDENTIFIER, and nothing on this
    board can change it: tune2fs is absent from the installed image. Two
    filesystems then share a universally unique identifier, which is tolerable
    only because this loader configuration selects a root by device path and
    never by identifier. Anything added later that resolves a root by
    identifier would find two and pick one.
    """
    board = Board(args.host, need_password())
    try:
        parts, err = require_two_banks(board)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        running, err = emmc_root(board)
        if err:
            print("REFUSED: %s. Writing the wrong bank destroys a filesystem."
                  % err, file=sys.stderr)
            return 1
        err = no_trial_pending(board)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        target = BANKS[0] if running == BANKS[1] else BANKS[1]
        src = "%sp%d" % (DEVICE, running)
        dst = "%sp%d" % (DEVICE, target)
        if parts[running]["sectors"] != parts[target]["sectors"]:
            print("REFUSED: p%d is %d sectors and p%d is %d, so a whole "
                  "partition copy would overrun or come up short"
                  % (running, parts[running]["sectors"], target,
                     parts[target]["sectors"]), file=sys.stderr)
            return 1
        out, _ = board.sudo("findmnt -rno TARGET %s || true" % dst)
        if out.strip():
            print("REFUSED: %s is mounted at %s" % (dst, out.strip()),
                  file=sys.stderr)
            return 1

        nbytes = parts[target]["sectors"] * SECTOR
        print("running from p%d, so the target is p%d" % (running, target))
        print("copying %s -> %s, %.1f MB" % (src, dst, nbytes / 1e6))
        print("")
        print("The source is the running root filesystem, so this is a")
        print("crash-consistent copy rather than a clean one. That is what")
        print("the check afterwards is for.")
        if args.dry_run:
            print("")
            print("DRY RUN: nothing written")
            return 0

        print("")
        out, rc = board.sudo("dd if=%s of=%s bs=4M conv=fsync status=none && "
                             "sync" % (src, dst), timeout=3600)
        if rc != 0:
            print("FAILED: dd exit %d: %s" % (rc, out.strip()[:300]),
                  file=sys.stderr)
            print("p%d now holds a partial copy and must not be activated."
                  % target, file=sys.stderr)
            return 1
        print("copied")

        print("")
        print("checking the copy")
        out, rc = board.sudo("e2fsck -f -p %s" % dst, timeout=1800)
        print("  %s" % (out.strip().replace("\n", "\n  ") or "(no output)"))
        print("  e2fsck exit %d" % rc)
        if rc >= 4:
            print("REFUSED: e2fsck exit %d means errors it did not fix, so "
                  "p%d must not be activated." % (rc, target),
                  file=sys.stderr)
            return 1
        out, rc = board.sudo("e2fsck -f -n %s 2>&1 | tail -2" % dst,
                             timeout=1800)
        print("  a second pass, read-only:")
        print("  %s" % out.strip().replace("\n", "\n  "))

        k, dtb, err = kernel_paths(board, target, running)
        print("")
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            print("The copy is consistent but the loader could not find a "
                  "kernel in it, which is the same check `activate` applies.",
                  file=sys.stderr)
            return 1
        print("the loader's kernel path inside p%d: %s" % (target, k))
        print("its base device tree:                %s" % dtb)

        # A census and three digests, against the same files on the source.
        # The source is live, so a difference in a file that is written at
        # runtime would be expected; these three are not.
        mnt = "/run/x8bank-clone"
        out, rc = board.sudo(
            "mkdir -p %s && mount -o ro %s %s && { "
            "echo \"files=$(find %s -xdev -type f 2>/dev/null | wc -l)\"; "
            "echo \"srcfiles=$(find / -xdev -type f 2>/dev/null | wc -l)\"; "
            "for f in /etc/os-release %s /usr/lib/systemd/systemd; do "
            "a=$(sha256sum \"$f\" 2>/dev/null | cut -c1-16); "
            "b=$(sha256sum \"%s$f\" 2>/dev/null | cut -c1-16); "
            "printf 'cmp %%s %%s %%s\\n' \"$f\" \"$a\" \"$b\"; done; "
            "df --block-size=1M %s | tail -1; "
            "umount %s; }; rmdir %s"
            % (mnt, dst, mnt, mnt, k, mnt, mnt, mnt, mnt), timeout=1800)
        if rc != 0:
            print("REFUSED: could not read the copy back: %s"
                  % out.strip()[:200], file=sys.stderr)
            return 1
        print("")
        bad = []
        for line in out.splitlines():
            if line.startswith("files="):
                print("  files in the copy:    %s" % line.split("=", 1)[1])
            elif line.startswith("srcfiles="):
                print("  files in the source:  %s" % line.split("=", 1)[1])
            elif line.startswith("cmp "):
                _, name, a, b = (line.split() + ["", ""])[:4]
                same = a and a == b
                print("  %-44s %s" % (name, "matches" if same
                                      else "DIFFERS src=%s copy=%s" % (a, b)))
                if not same:
                    bad.append(name)
            else:
                print("  %s" % line)
        if bad:
            print("")
            print("REFUSED: %s did not arrive intact." % ", ".join(bad),
                  file=sys.stderr)
            return 1

        print("")
        print("p%d holds a bootable copy of p%d." % (target, running))
        print("")
        print("Nothing boots differently yet. `activate` is a separate verb,")
        print("so the bank can be inspected before it is selected.")
        print("")
        print("It carries the source's filesystem identifier, which nothing")
        print("on this board can change: tune2fs is absent. Two filesystems")
        print("now share one, which this loader configuration tolerates")
        print("because it selects a root by device path.")
        return 0
    finally:
        board.close()


def kernel_paths(board, part, running):
    """Find the kernel and base device tree inside a bank, by real name.

    The root filesystem ships /boot/Image as a SYMLINK to a versioned file.
    Whether this u-boot's ext4 reader follows a symbolic link was not
    measured, so the real name is resolved here and written into the loader
    environment. An unresolved symlink would be a boot that stops with the
    kernel not loaded.
    """
    # `running` IS REQUIRED RATHER THAN DEFAULTED. It used to default to
    # board.running_root(), which reports a partition without its device -
    # so booted from a card, `part == running` would be true for the card's
    # partition 2 and this would read the CARD's filesystem while reporting
    # a path inside the eMMC's bank 2. Every caller knows which bank is
    # running and has to say so.
    if part == running:
        # THE RUNNING BANK CANNOT BE MOUNTED A SECOND TIME. Measured
        # 2026-11-28: this mount refuses it outright - `mount: /run/diag2:
        # /dev/mmcblk2p2 already mounted on /.`, exit 32 - so the previous
        # version of this function could never resolve the running bank, and
        # `activate` could never succeed, because it looks up the running
        # bank to record a fallback. It is already readable at /, which is
        # the same filesystem.
        out, rc = board.sudo(
            "k=$(readlink -f /boot/Image 2>/dev/null); "
            "if [ -n \"$k\" ]; then printf 'kernel=%s\\n' \"$k\"; fi; "
            "d=/boot/devicetree/arduino_portenta-x8.dtb; "
            "if [ -f \"$d\" ]; then printf 'dtb=%s\\n' \"$d\"; fi; exit 0")
    else:
        mnt = "/run/x8bank-bank%d" % part
        # EVERY FAILURE REPORTS ITSELF. The previous version chained the
        # whole lookup with `&&` and ended with `rmdir`, so the status handed
        # back was rmdir's - always 0 - and a mount that failed arrived at
        # the caller as "no kernel found in this bank". That is a wrong
        # diagnosis for a different cause, and it is what hid the defect
        # above.
        out, rc = board.sudo(
            "mkdir -p %(m)s || exit 1; "
            "if ! mount -o ro %(d)sp%(p)d %(m)s 2>/tmp/x8mnt.err; then "
            "echo \"ERR mount: $(tr -d '\\n' < /tmp/x8mnt.err)\"; "
            "rmdir %(m)s 2>/dev/null; rm -f /tmp/x8mnt.err; exit 2; fi; "
            "rm -f /tmp/x8mnt.err; "
            "k=$(readlink -f %(m)s/boot/Image 2>/dev/null); "
            "if [ -n \"$k\" ]; then printf 'kernel=%%s\\n' \"${k#%(m)s}\"; fi; "
            "d=%(m)s/boot/devicetree/arduino_portenta-x8.dtb; "
            "if [ -f \"$d\" ]; then printf 'dtb=%%s\\n' \"${d#%(m)s}\"; fi; "
            "umount %(m)s; rmdir %(m)s; exit 0"
            % {"m": mnt, "d": DEVICE, "p": part})
    if rc == 1:
        return None, None, ("could not make a mount point for p%d" % part)
    if rc == 2:
        return None, None, ("p%d could not be mounted: %s"
                            % (part, out.strip()[:160]))
    if rc != 0:
        return None, None, out.strip()[:200]
    k = dtb = None
    for line in out.splitlines():
        if line.startswith("kernel="):
            k = line.split("=", 1)[1].strip()
        elif line.startswith("dtb="):
            dtb = line.split("=", 1)[1].strip()
    if not k:
        return None, None, "no kernel found at /boot/Image in p%d" % part
    if not dtb:
        return None, None, ("no base device tree at "
                            "/boot/devicetree/arduino_portenta-x8.dtb in p%d"
                            % part)
    return k, dtb, None


def cmd_activate(args):
    board = Board(args.host, need_password())
    try:
        parts, err = require_two_banks(board)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        running, err = emmc_root(board)
        if err:
            print("REFUSED: %s. Activating from here would record a fallback "
                  "that is not a bank." % err, file=sys.stderr)
            return 1
        target = BANKS[0] if running == BANKS[1] else BANKS[1]

        env, err = board.getenv(STATE_VARS)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        if env.get("bank_pending"):
            print("REFUSED: p%s is already on trial. Confirm it or revert "
                  "it first; two pending banks at once means nothing knows "
                  "which one to fall back to." % env["bank_pending"],
                  file=sys.stderr)
            return 1

        k_new, dtb_new, err = kernel_paths(board, target, running)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            print("A bank with no kernel of its own would boot the running "
                  "bank's kernel against its filesystem, which comes up with "
                  "mismatched modules and no error.", file=sys.stderr)
            return 1
        k_good, dtb_good, err = kernel_paths(board, running, running)
        if err:
            print("REFUSED: the RUNNING bank p%d has no resolvable kernel "
                  "(%s), so there would be nothing to fall back to."
                  % (running, err), file=sys.stderr)
            return 1

        print("trial bank    p%d   kernel %s" % (target, k_new))
        print("fallback bank p%d   kernel %s" % (running, k_good))
        if args.dry_run:
            print("DRY RUN: nothing written")
            return 0

        # The device is written alongside the partition, for both the trial
        # and the fallback. Leaving it to the guard's default would make the
        # selection depend on whatever the loader last had, and the carve
        # leaves rootdev meaning something.
        ok, err = board.setenv([
            ("bank_known_good", str(running)),
            ("rootdev_good", str(EMMC_DEVNUM)),
            ("k_path_good", k_good),
            ("dtb_path_good", dtb_good),
            ("rootpart", str(target)),
            ("rootdev", str(EMMC_DEVNUM)),
            ("k_path", k_new),
            ("dtb_path", dtb_new),
            ("bank_pending", str(target)),
            ("bootcount", "0"),
        ])
        if not ok:
            print("FAILED: %s" % err, file=sys.stderr)
            return 1
        print("")
        print("p%d is selected for the next boot, on trial." % target)
        print("The loader allows %s unconfirmed boots and then returns to "
              "p%d by itself." % (env.get("bootlimit") or "3", running))
        print("After rebooting, run `confirm` from the board that comes up.")
        return 0
    finally:
        board.close()


def cmd_confirm(args):
    """The health gate. The running root must BE the bank on trial."""
    board = Board(args.host, need_password())
    try:
        env, err = board.getenv(STATE_VARS)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        pending = env.get("bank_pending")
        if not pending:
            print("Nothing is on trial; there is nothing to confirm.")
            return 0
        # The device matters here as much as the partition: the card's second
        # partition is numbered 2, so a board booted from the card with bank 2
        # on trial would otherwise confirm a bank it has never booted.
        running, err = emmc_root(board)
        if err:
            print("REFUSED: %s, so there is no evidence the trial bank is "
                  "what booted." % err, file=sys.stderr)
            return 1
        if str(running) != str(pending):
            print("REFUSED, and nothing was changed. p%s is on trial and the "
                  "running root is p%d." % (pending, running), file=sys.stderr)
            print("Confirming here would mark a bank good that has never "
                  "been booted.", file=sys.stderr)
            return 1
        if args.dry_run:
            print("DRY RUN: would mark p%s good" % pending)
            return 0
        # THE FALLBACK RECORD IS FOUR VARIABLES AND ALL FOUR ARE WRITTEN.
        # rootdev_good was previously left alone here, on the reasoning that
        # both banks are on the eMMC so it could not be wrong. It can: a card
        # excursion sets rootdev to the card, and a stale rootdev_good would
        # leave a fallback naming the card with a bank's partition number -
        # a device that has no such partition. The check above has already
        # established the running root is on the eMMC, so this is the value.
        ok, err = board.setenv([
            ("bank_known_good", str(pending)),
            ("rootdev_good", str(EMMC_DEVNUM)),
            ("k_path_good", env.get("k_path") or ""),
            ("dtb_path_good", env.get("dtb_path") or ""),
            ("bank_pending", None),
            ("bootcount", "0"),
        ])
        if not ok:
            print("FAILED: %s" % err, file=sys.stderr)
            return 1
        print("p%s confirmed and is now the fallback. The other bank still "
              "holds the previous system." % pending)
        return 0
    finally:
        board.close()


def cmd_revert(args):
    board = Board(args.host, need_password())
    try:
        env, err = board.getenv(STATE_VARS)
        if err:
            print("REFUSED: %s" % err, file=sys.stderr)
            return 1
        good = env.get("bank_known_good") or "2"
        if args.dry_run:
            print("DRY RUN: would select p%s and clear the trial" % good)
            return 0
        ok, err = board.setenv([
            ("rootpart", good),
            ("k_path", env.get("k_path_good") or ""),
            ("dtb_path", env.get("dtb_path_good") or ""),
            ("bank_pending", None),
            ("bootcount", "0"),
        ])
        if not ok:
            print("FAILED: %s" % err, file=sys.stderr)
            return 1
        print("p%s selected for the next boot. This changed the loader "
              "only; the running system is untouched until it restarts."
              % good)
        return 0
    finally:
        board.close()


# --------------------------------------------------------------- selftest
def cmd_selftest(args):
    fails = []
    checks = 0

    rows, problems = layout()
    checks += 1
    if problems:
        fails.append("the layout does not validate: %s" % "; ".join(problems))

    # The arithmetic has to close exactly against the measured device size,
    # or the last partition is short and the shortfall is only found when
    # something fills it.
    checks += 1
    end = rows[-1]["start"] + rows[-1]["sectors"]
    if end != DEVICE_SECTORS:
        fails.append("the table ends at %d and the device is %d sectors"
                     % (end, DEVICE_SECTORS))

    checks += 1
    if rows[0]["start"] != P1_START or rows[0]["sectors"] != P1_SECTORS:
        fails.append("the boot partition moved, which changes the path the "
                     "bootloader is found on")

    checks += 1
    if rows[1]["start"] != BANK_START:
        fails.append("bank 2 does not start where the current root starts, "
                     "so p2 would stop meaning what it means today")

    # A bank must hold the vendor image, or a recovery cannot be installed
    # into one. 2,284.7 MB measured from the factory image's own table.
    checks += 1
    vendor_root_mb = 2284.7
    if mb(BANK_SECTORS) < vendor_root_mb:
        fails.append("a bank is %.0f MB and the vendor root filesystem is "
                     "%.0f MB" % (mb(BANK_SECTORS), vendor_root_mb))

    checks += 1
    if len(set(r["n"] for r in rows)) != len(rows):
        fails.append("two partitions share a number")

    # The deliberate-failure half. A checker that only ever passes is
    # evidence about nothing, so the guards are driven with bad input.
    checks += 1
    saved = globals()["BANK_SECTORS"]
    try:
        globals()["BANK_SECTORS"] = DEVICE_SECTORS      # absurdly large
        _, probs = layout()
        if not probs:
            fails.append("the layout accepted banks larger than the device")
    finally:
        globals()["BANK_SECTORS"] = saved

    checks += 1
    saved_start = globals()["BANK_START"]
    try:
        globals()["BANK_START"] = BANK_START + 1        # unaligned
        _, probs = layout()
        if not any("multiple of" in p for p in probs):
            fails.append("the layout accepted an unaligned bank start")
    finally:
        globals()["BANK_START"] = saved_start

    # The boot configuration must not assign any state variable. On the seed
    # path - an erased or checksum-failed environment, where /boot.scr runs
    # and imports this file - `env import` overwrites, so a selection written
    # here would replace the stored one. That path is the only one that reads
    # the file at all, and it is the path a board takes when its environment
    # has just been lost, which is exactly when a wrong selection is hardest
    # to notice: every tool would report the bank it had been told to set.
    checks += 1
    uenv = os.path.join(HERE, "uEnv.x8bank.txt")
    state_assigned = []
    if not os.path.isfile(uenv):
        fails.append("tools/uEnv.x8bank.txt is missing")
    else:
        forbidden = ("rootpart", "bank_known_good", "bank_pending",
                     "bootcount", "k_path", "dtb_path", "k_path_good",
                     "dtb_path_good")
        with open(uenv, "r", encoding="utf-8") as fh:
            for num, line in enumerate(fh, 1):
                if line.lstrip().startswith("#"):
                    continue
                m = re.match(r"^([A-Za-z_][A-Za-z0-9_]*)=", line)
                if m and m.group(1) in forbidden:
                    state_assigned.append("%s at line %d" % (m.group(1), num))
        if state_assigned:
            fails.append("the boot configuration assigns state: %s"
                         % "; ".join(state_assigned))

        checks += 1
        with open(uenv, "r", encoding="utf-8") as fh:
            text = fh.read()
        # The two added steps have to run before anything that reads the
        # selection, or a fallback is decided after the kernel was chosen.
        m = re.search(r"^bootcmd=(.*)$", text, re.M)
        if not m:
            fails.append("the boot configuration defines no bootcmd")
        else:
            seq = m.group(1)
            for first in ("bootcmd_bankguard", "bootcmd_bankcount"):
                if first not in seq:
                    fails.append("bootcmd does not run %s" % first)
            if ("bootcmd_bankguard" in seq and "bootcmd_args" in seq
                    and seq.index("bootcmd_bankguard") > seq.index("bootcmd_args")):
                fails.append("the guard runs after the kernel arguments are "
                             "built, so a fallback would not reach them")

    # The installable boot configuration must keep every assignment and lose
    # every comment. A stripper that dropped a variable would produce a file
    # that imports cleanly and boots the wrong bank.
    checks += 1
    if not os.path.isfile(UENV_SOURCE):
        fails.append("tools/uEnv.x8bank.txt is missing")
    else:
        with open(UENV_SOURCE, "r", encoding="utf-8") as fh:
            src = fh.read()
        gen, gen_problems = uenv_installable(src)
        if gen_problems:
            fails.append("the boot configuration would not install: %s"
                         % "; ".join(gen_problems))
        if uenv_assignments(src) != uenv_assignments(gen):
            fails.append("stripping comments changed the set of variables")
        for num, line in enumerate(gen.splitlines(), 1):
            if line.strip().startswith("#"):
                fails.append("the installable file still has a comment at "
                             "line %d" % num)
                break
            if not line.strip():
                fails.append("the installable file still has a blank line at "
                             "line %d" % num)
                break
        # EVERY MANAGED VALUE IS ONE PHYSICAL LINE, because each is written
        # into the stored environment as a single shell argument. The
        # unmanaged ones are the vendor's own values and are multi-line on
        # purpose.
        checks += 1
        values = uenv_values(src)
        for name in MANAGED_VARS:
            if name not in values:
                fails.append("the boot configuration does not define %s, "
                             "which install-env would write" % name)
            elif len(values[name]) != 1:
                fails.append("%s spans %d lines; install-env writes it as "
                             "one shell argument"
                             % (name, len(values[name])))
        # And the unmanaged vendor values have to still be here, or the seed
        # path would re-seed a board into a chain missing its overlay step.
        checks += 1
        for name in ("bootcmd_ovl", "bootcmd_ovl_auto_detect", "set_envsave",
                     "bootcmd_saveenv", "bootcmd_run"):
            if name not in values:
                fails.append("the boot configuration no longer carries the "
                             "stock %s, so a re-seeded board would lose it"
                             % name)
        # The overlay loop reads these two names, and the guard has to set
        # them, or overlays come from whichever bank booted last.
        checks += 1
        guard = " ".join(values.get("bootcmd_bankguard", []))
        if "bg_overlays" not in guard:
            fails.append("the guard does not run bg_overlays, so the overlay "
                         "loop would read whichever bank it last pointed at")
        ovl = " ".join(values.get("bg_overlays", []))
        for name in ("ovldev", "ovlpart"):
            if name not in ovl:
                fails.append("bg_overlays does not set %s, which the stock "
                             "overlay loop reads" % name)
        # And the stripper must be shown to actually remove something, or a
        # no-op would pass every check above.
        checks += 1
        if len(gen) >= len(src):
            fails.append("stripping removed nothing, so it was not exercised")
        probe, probe_bad = uenv_installable("x=1\n# a comment\n\ny=2\n")
        if probe != "x=1\ny=2\n" or probe_bad:
            fails.append("the stripper did not remove a planted comment and "
                         "blank line: %r %r" % (probe, probe_bad))

        # A continuation is kept, and a line that is neither a continuation
        # nor an assignment is refused. Both shown to fire.
        checks += 1
        cont_out, cont_bad = uenv_installable(
            "a=one \\\n   and the rest\nb=two\n")
        if cont_bad or "and the rest" not in cont_out:
            fails.append("a continued value did not survive: %r %r"
                         % (cont_out, cont_bad))
        checks += 1
        _, prose_bad = uenv_installable("a=one\nthis line is prose\n")
        if not any("neither an assignment" in p for p in prose_bad):
            fails.append("a line that is not an assignment was accepted: %r"
                         % prose_bad)

        # NESTING IS EXPRESSED WITH `run` IN THE MANAGED VALUES, which keeps
        # each of them to the single-level form that reads clearly on one
        # line. The vendor's own values nest freely and are not checked.
        checks += 1
        for name in MANAGED_VARS:
            body = " ".join(values.get(name, []))
            body = body.split("=", 1)[1] if "=" in body else ""
            # Depth, not a text pattern: two conditionals one after another
            # are the proven form, two inside one another are not, and both
            # spell "if" twice on the same line.
            depth = 0
            deepest = 0
            for word in re.findall(r"[A-Za-z_][A-Za-z0-9_]*", body):
                if word == "if":
                    depth += 1
                    deepest = max(deepest, depth)
                elif word == "fi":
                    depth -= 1
            if deepest > 1:
                fails.append("%s nests a conditional %d deep; the managed "
                             "values express nesting with run" % (name,
                                                                 deepest))
                break
            if depth != 0:
                fails.append("%s has %d unbalanced if/fi" % (name, depth))
                break

        # NO HARDWARE ADDRESS MAY BE IN THE TRACKED SOURCE. It is pinned by
        # an argument at install time; a committed one is the class of value
        # this repository is swept for before anything is published.
        checks += 1
        mac = re.search(r"\b(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}\b", src)
        if mac:
            fails.append("the boot configuration carries a hardware address, "
                         "%s" % mac.group(0))

        # The root device has to be parameterized, or the carve cannot point
        # the loader at anything but the eMMC.
        checks += 1
        for needed in ("${rootdev}", "rootdev_good"):
            if needed not in src:
                fails.append("the boot configuration never mentions %s, so "
                             "the root cannot be moved off the eMMC" % needed)
        if "mmcblk${devnum}p${rootpart}" in src:
            fails.append("the kernel's root argument is still built from "
                         "devnum, so it would name the eMMC while the kernel "
                         "was loaded from somewhere else")

    # THE ROOT MUST BE READ AS A DEVICE AND A PARTITION, not a partition
    # alone. The card's partition 2 and the eMMC's partition 2 are both "2",
    # and a tool that overwrites "the other bank" on that basis writes the
    # eMMC while running from the card.
    checks += 1
    cases = [
        ("console=ttymxc2,115200 root=/dev/mmcblk2p2 rootwait rw", (2, 2)),
        ("root=/dev/mmcblk1p2 rootwait rw", (1, 2)),
        ("root=/dev/mmcblk2p3 rw", (2, 3)),
        ("a=1 root=/dev/mmcblk2p2", (2, 2)),
        # Each of these must refuse rather than guess, because the caller
        # decides which device to write from the answer.
        # A placeholder rather than this board's real filesystem identifier.
        # The first version of this case pasted the real one in, and the
        # commit gate refused it: its last twelve hex digits are the shape of
        # a bare hardware address. The gate was right for a better reason
        # than the one it gave - a filesystem identifier names this unit as
        # surely as an address does, and the case needs only a root that is
        # not an mmcblk device.
        ("root=UUID=placeholder-not-a-block-device rw", (None, None)),
        ("root=/dev/sda2 rw", (None, None)),
        ("root=LABEL=root rw", (None, None)),
        ("console=ttymxc2,115200 rootwait rw", (None, None)),
        ("root=/dev/mmcblk2 rw", (None, None)),
    ]
    for cmdline, want in cases:
        got = parse_root(cmdline)
        if got != want:
            fails.append("parse_root(%r) gave %r, not %r"
                         % (cmdline, got, want))
    checks += 1
    if parse_root("root=/dev/mmcblk1p2 rw") == parse_root(
            "root=/dev/mmcblk2p2 rw"):
        fails.append("a root on the card and a root on the eMMC parse the "
                     "same, which is the defect this checks for")

    # THE SHRINK TARGET MUST BE SMALLER THAN A BANK, in the units resize2fs
    # reads. The first version of it was the decimal megabyte figure minus a
    # margin, which resize2fs takes as mebibytes - 140 MiB larger than the
    # partition, and a filesystem extending past its partition is corrupted
    # by the next write to what follows it.
    checks += 1
    if SHRINK_MIB * 1024 * 1024 >= BANK_SECTORS * SECTOR:
        fails.append("the shrink target is %d MiB = %d bytes and a bank is "
                     "%d bytes, so the filesystem would not fit the partition"
                     % (SHRINK_MIB, SHRINK_MIB * 1024 * 1024,
                        BANK_SECTORS * SECTOR))
    checks += 1
    if SHRINK_MIB * 1024 * 1024 < 1024 * 1024 * 1024:
        fails.append("the shrink target is %d MiB, which is too small to "
                     "hold a root filesystem" % SHRINK_MIB)

    # The partition table bytes. This is the one output that cannot be taken
    # back: a wrong entry written over a live table loses the filesystem it
    # describes, so the bytes are built, parsed back, and compared against
    # the layout they came from.
    #
    # The input is this unit's REAL first sector, reconstructed from the
    # measured table rather than invented, so the test exercises the same
    # shape the carve will meet.
    live = bytearray(512)
    live[0x1b8:0x1bc] = struct.pack("<I", 0xc631249d)
    live[0x1be:0x1be + 16] = (bytes([0x80]) + chs(P1_START) + bytes([0x0c])
                              + chs(P1_START + P1_SECTORS - 1)
                              + struct.pack("<II", P1_START, P1_SECTORS))
    live[0x1ce:0x1ce + 16] = (bytes([0x00]) + chs(BANK_START) + bytes([0x83])
                              + chs(30576639)
                              + struct.pack("<II", BANK_START, 30380032))
    live[510:512] = b"\x55\xaa"
    live = bytes(live)

    checks += 1
    table = build_table(live, rows)
    if len(table) != TABLE_LEN:
        fails.append("the table is %d bytes, not %d" % (len(table), TABLE_LEN))
    if table[-2:] != b"\x55\xaa":
        fails.append("the table lost its boot signature")
    if table[0:16] != live[0x1be:0x1be + 16]:
        fails.append("partition 1's entry was not copied byte for byte")

    checks += 1
    back = parse_table(table)
    if len(back) != len(rows):
        fails.append("the table parses back to %d partitions and the layout "
                     "has %d" % (len(back), len(rows)))
    else:
        for want, got in zip(rows, back):
            if (want["n"] != got["n"] or want["start"] != got["start"]
                    or want["sectors"] != got["sectors"]):
                fails.append("p%d parsed back as start %d size %d, built "
                             "from start %d size %d"
                             % (want["n"], got["start"], got["sectors"],
                                want["start"], want["sectors"]))

    # The boot code before the table must survive untouched, or the device
    # stops being bootable for a reason nothing in the table explains.
    checks += 1
    rebuilt = bytearray(live)
    rebuilt[TABLE_OFF:TABLE_OFF + TABLE_LEN] = table
    if bytes(rebuilt[:TABLE_OFF]) != live[:TABLE_OFF]:
        fails.append("writing the table would change the boot code before it")
    if struct.unpack_from("<I", bytes(rebuilt), 0x1b8)[0] != 0xc631249d:
        fails.append("the disk signature was changed")

    # And the refusals.
    checks += 1
    try:
        build_table(b"\x00" * 512, rows)
        fails.append("a sector with no boot signature was accepted")
    except ValueError:
        pass
    checks += 1
    try:
        build_table(live, rows + [{"n": 5, "start": 0, "sectors": 1,
                                   "type": "83"}])
        fails.append("a fifth primary partition was accepted")
    except ValueError:
        pass
    checks += 1
    try:
        parse_table(table[:-1])
        fails.append("a truncated table parsed")
    except ValueError:
        pass

    print("")
    print("# %d check(s), %d failure(s); 2 exist only to show the layout "
          "guards fire" % (checks, len(fails)))
    for f in fails:
        print("  FAIL " + f)
    print("# RESULT %s" % ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def need_password():
    password = os.environ.get("X8_PASSWORD")
    if not password:
        print("REFUSED: set X8_PASSWORD", file=sys.stderr)
        raise SystemExit(1)
    return password


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd")
    p = sub.add_parser("layout")
    p.add_argument("--sfdisk", action="store_true",
                   help="also print the table as sfdisk input")
    sub.add_parser("carve")
    u = sub.add_parser("uenv")
    u.add_argument("--out", help="write the installable file here")
    u.add_argument("--ethaddr",
                   help="pin this hardware address, so an erased environment "
                        "does not give the board a new one")
    m = sub.add_parser("mbr")
    m.add_argument("--sector0", required=True,
                   help="the device's current first 512 bytes")
    m.add_argument("--out", help="write the 66 table bytes here")
    e = sub.add_parser("extract")
    e.add_argument("--archive", required=True,
                   help="a factory image archive from the local image store")
    e.add_argument("--out", required=True, help="the .img.gz to write")
    e.add_argument("--part", type=int, default=2,
                   help="which partition of the image (default 2, the root)")
    e.add_argument("--force", action="store_true")
    for name in ("status", "activate", "confirm", "revert"):
        s = sub.add_parser(name)
        s.add_argument("--host", required=True)
        if name != "status":
            s.add_argument("--dry-run", action="store_true")
    w = sub.add_parser("write")
    w.add_argument("--host", required=True)
    w.add_argument("--image", required=True)
    w.add_argument("--dry-run", action="store_true")
    iu = sub.add_parser("install-uenv")
    iu.add_argument("--host", required=True)
    iu.add_argument("--dry-run", action="store_true")
    iu.add_argument("--ethaddr",
                    help="pin this hardware address in the installed file")
    cb = sub.add_parser("clone-bank")
    cb.add_argument("--host", required=True)
    cb.add_argument("--dry-run", action="store_true")
    ie = sub.add_parser("install-env")
    ie.add_argument("--host", required=True)
    ie.add_argument("--dry-run", action="store_true")
    ie.add_argument("--backup",
                    help="where to write the previous values (default: a "
                         "dated file in the working directory)")
    sub.add_parser("selftest")
    args = ap.parse_args()
    if args.cmd in (None, "layout"):
        if args.cmd is None:
            args.sfdisk = False
        return cmd_layout(args)
    return {"carve": cmd_carve, "uenv": cmd_uenv, "extract": cmd_extract,
            "mbr": cmd_mbr, "status": cmd_status, "write": cmd_write,
            "install-uenv": cmd_install_uenv,
            "install-env": cmd_install_env,
            "clone-bank": cmd_clone_bank,
            "activate": cmd_activate, "confirm": cmd_confirm,
            "revert": cmd_revert, "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
