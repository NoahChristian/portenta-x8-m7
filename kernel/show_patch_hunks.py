#!/usr/bin/env python3
"""Show the hunks a patch wants for given files, beside the current source.

SPDX-License-Identifier: MIT

    show_patch_hunks.py <patch> <source-root> <file> [<file> ...]

WHY. When a vendor patch fails on two hunks out of many, the question is
exactly what those two hunks add and what the upstream file looks like now.
quilt removes its own .rej files when it reverts a failed push, so the
rejects are not available afterwards - the patch and the tree are.

Shell one-liners with awk ranges kept mangling this through two layers of
shell, so it is a file.
"""

import io
import os
import sys


def hunks_for(patch_text, path):
    """Return the hunk text the patch applies to `path`."""
    out = []
    lines = patch_text.splitlines()
    i, n = 0, len(lines)
    target = None
    while i < n:
        line = lines[i]
        if line.startswith("--- "):
            # "--- a/arch/arm/dts/Makefile" possibly with a tab and date
            name = line[4:].split("\t")[0].strip()
            if name.startswith(("a/", "b/")):
                name = name[2:]
            target = name
        elif line.startswith("@@") and target == path:
            block = [line]
            i += 1
            while i < n and not lines[i].startswith(("@@", "--- ", "diff ")):
                block.append(lines[i])
                i += 1
            out.append("\n".join(block))
            continue
        i += 1
    return out


def main(argv):
    if len(argv) < 4:
        print(__doc__)
        return 2
    patch, root, files = argv[1], argv[2], argv[3:]

    if not os.path.isfile(patch):
        print("patch not found: %s" % patch, file=sys.stderr)
        return 2

    text = io.open(patch, encoding="utf-8", errors="replace").read()

    for f in files:
        print("=" * 70)
        print("FILE: %s" % f)
        print("=" * 70)
        hs = hunks_for(text, f)
        if not hs:
            print("  the patch has no hunk for this path")
            continue
        for h in hs:
            print("--- what the patch wants:")
            for ln in h.splitlines():
                print("    " + ln)
            # The @@ header gives the old start line; show the tree there.
            try:
                head = h.splitlines()[0]
                old = head.split("-")[1].split(",")[0].split()[0]
                start = int(old)
            except (IndexError, ValueError):
                start = None
            src = os.path.join(root, f)
            if start and os.path.isfile(src):
                print("--- the tree now, around line %d:" % start)
                srclines = io.open(src, encoding="utf-8",
                                   errors="replace").read().splitlines()
                lo = max(0, start - 6)
                hi = min(len(srclines), start + 12)
                for k in range(lo, hi):
                    print("    %5d  %s" % (k + 1, srclines[k]))
            print()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
