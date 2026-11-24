#!/usr/bin/env python3
"""Verify a compressed block-device backup: integrity, exact size, checksum.

SPDX-License-Identifier: MIT

WHY NOT `gzip -l`. For a member larger than four gigabytes, gzip's stored
length field wraps - it records the size modulo 2**32 - so `gzip -l` reports a
confidently wrong number for exactly the images worth checking. The only
honest way to learn the uncompressed length is to decompress the whole thing
and count.

WHY THE EXACT SIZE IS THE TEST THAT MATTERS. A truncated transfer is the
realistic failure for a multi-gigabyte stream over a debug bridge, and a
truncated gzip member usually still decompresses - it just stops early. So
"it decompressed without error" is not evidence the backup is complete.
Comparing the byte count against the device's own reported size is.

The checksum is printed so it can be compared against the device later:

    adb shell 'sudo dd if=/dev/mmcblk2 bs=4M | md5sum'

which costs a full read of the device and is the only way to prove the
contents match rather than merely that the right number of bytes arrived.
"""

import gzip
import hashlib
import os
import sys


def main(argv):
    if len(argv) < 2:
        print(f"usage: {os.path.basename(argv[0])} <image.gz> [expected bytes]",
              file=sys.stderr)
        return 2

    path = argv[1]
    expected = int(argv[2]) if len(argv) > 2 else None

    if not os.path.isfile(path):
        print(f"not found: {path}", file=sys.stderr)
        return 2

    compressed = os.path.getsize(path)
    digest = hashlib.md5()
    total = 0

    try:
        with gzip.open(path, "rb") as fh:
            while True:
                chunk = fh.read(8 * 1024 * 1024)
                if not chunk:
                    break
                total += len(chunk)
                digest.update(chunk)
    except (OSError, EOFError, gzip.BadGzipFile) as exc:
        print(f"FAILED while decompressing after {total} bytes: {exc}",
              file=sys.stderr)
        return 1

    print(f"compressed   {compressed:,} bytes")
    print(f"uncompressed {total:,} bytes")
    if compressed:
        print(f"ratio        {total / compressed:.1f}x")
    print(f"md5          {digest.hexdigest()}")

    if expected is None:
        print()
        print("No expected size given, so completeness is unverified.")
        return 0

    print(f"expected     {expected:,} bytes")
    if total == expected:
        print()
        print("COMPLETE - the uncompressed length matches the device exactly.")
        return 0

    short = expected - total
    print()
    print(f"INCOMPLETE - {short:,} bytes short ({short / expected:.1%}).")
    print("The transfer was truncated; this backup must not be relied on.")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
