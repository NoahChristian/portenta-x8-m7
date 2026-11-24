#!/usr/bin/env python3
"""Report which build tools are actually on PATH. Runs in WSL2, no root.

SPDX-License-Identifier: MIT

A Python file rather than a shell loop, because the equivalent loop written
inline through two nested shells has now failed twice in this project in two
different ways: once reporting eleven missing tools as present because the
tool name never expanded, and once printing an empty count because the
counter did not either. A check whose own plumbing can silently break is
not a check.

NOTE ON `makeinfo`: the list says makeinfo, not texinfo. The texinfo PACKAGE
installs binaries called makeinfo, install-info and texi2any - there is no
executable named texinfo, so checking for one reports a correctly installed
package as missing. This check did exactly that and sent somebody looking for
a problem that did not exist.
"""

import shutil
import sys

TOOLS = [
    "git", "python3", "gcc", "g++", "make", "chrpath", "diffstat", "gawk",
    "wget", "cpio", "unzip", "rsync", "bzip2", "xz", "zstd", "lz4", "file",
    "socat", "makeinfo", "bc", "flex", "bison", "curl",
]


def main():
    missing = [t for t in TOOLS if shutil.which(t) is None]
    for tool in TOOLS:
        print(f"  {tool:<10} {'present' if shutil.which(tool) else 'MISSING'}")
    print()
    print(f"{len(TOOLS) - len(missing)} present, {len(missing)} missing")
    if missing:
        print("missing: " + " ".join(missing))
        return 1
    print("ready to build")
    return 0


if __name__ == "__main__":
    sys.exit(main())
