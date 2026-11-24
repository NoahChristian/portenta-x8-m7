#!/usr/bin/env python3
"""Remove the duplicated Freescale layers from bblayers.conf. No root.

SPDX-License-Identifier: MIT

`lmp_conf.sh` added three layers by hand. Two of them were already there:
LmP's manifest brings meta-freescale and meta-freescale-3rdparty down itself
and lists them through `${BSPLAYERS}`, which is why the clone step reported
them "already present" and why bitbake then refused to parse anything at all:

    ERROR: Found duplicated BBFILE_COLLECTIONS 'freescale-3rdparty',
    check bblayers.conf or layer.conf to fix it.

Only meta-partner-arduino is genuinely absent from the manifest - it is the
layer that provides conf/machine/portenta-x8.conf.

The "already present" message should have been read as a warning rather than
reassurance: a layer that is already there does not need adding, and adding
it anyway is what broke the parse.
"""

import os
import re
import shutil
import sys

DUPES = ("meta-freescale", "meta-freescale-3rdparty")


def main(argv):
    path = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/build/conf/bblayers.conf")

    if not os.path.isfile(path):
        print(f"not found: {path}", file=sys.stderr)
        return 2

    with open(path, encoding="utf-8") as fh:
        lines = fh.readlines()

    shutil.copyfile(path, path + ".dupfix.bak")

    kept, dropped = [], []
    for line in lines:
        stripped = line.strip().rstrip("\\").strip()
        base = os.path.basename(stripped)
        # Only drop a bare layer path we inserted, never anything with a
        # variable in it - ${BSPLAYERS} is what provides them legitimately.
        if base in DUPES and "$" not in stripped and stripped.startswith("/"):
            dropped.append(stripped)
            continue
        kept.append(line)

    if not dropped:
        print("no duplicates to remove")
    else:
        with open(path, "w", encoding="utf-8", newline="") as fh:
            fh.writelines(kept)
        for d in dropped:
            print(f"removed duplicate: {d}")

    print()
    print("=== BBLAYERS now")
    text = "".join(kept)
    m = re.search(r'BBLAYERS\s*[?:+]?=\s*"(.*?)"', text, re.S)
    if m:
        for entry in m.group(1).split("\\"):
            entry = entry.strip()
            if entry:
                print("  " + entry)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
