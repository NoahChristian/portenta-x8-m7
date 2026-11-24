#!/usr/bin/env python3
"""Repair the line continuations in bblayers.conf.

SPDX-License-Identifier: MIT

`lmp_conf.sh` inserted layer paths with a sed whose replacement produced
`path \\ \\` - an escaped space followed by a continuation - rather than a
plain `path \\`.

Written as a Python file run by path, and not as a shell one-liner, because
the same repair attempted through two nested shells lost its backslashes
twice. That is the failure being cleaned up here, so repeating it would be
poor form.
"""

import os
import re
import shutil
import sys


def main(argv):
    path = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/build/conf/bblayers.conf")

    if not os.path.isfile(path):
        print(f"not found: {path}", file=sys.stderr)
        return 2

    with open(path, encoding="utf-8") as fh:
        text = fh.read()

    shutil.copyfile(path, path + ".bak")

    # A trailing run of `\` separated by whitespace collapses to one `\`.
    fixed = re.sub(r"(?m)[ \t]*\\(?:[ \t]+\\)+[ \t]*$", r" \\", text)

    if fixed == text:
        print("nothing to repair")
    else:
        with open(path, "w", encoding="utf-8", newline="") as fh:
            fh.write(fixed)
        print("repaired")

    print("=== BBLAYERS now")
    inside = False
    for line in fixed.splitlines():
        if line.startswith("BBLAYERS"):
            inside = True
        if inside:
            print("  " + line)
            if line.strip() == '"':
                break
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
