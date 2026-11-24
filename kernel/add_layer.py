#!/usr/bin/env python3
"""Add a layer to BBLAYERS correctly. No root needed.

SPDX-License-Identifier: MIT

WHY THIS REPLACES A sed. `lmp_conf.sh` used to insert layer paths with

    sed -i "s|^\\(BBLAYERS[^=]*= *\\\"\\)|\\1 \\\\\\\\\\n  $path \\\\\\\\|"

which produced `path \\ \\` - an escaped space and then a continuation -
instead of `path \\`. BitBake then reported a layer directory named `\\`:

    ERROR: The following layer directories do not exist:
    ERROR:    \\

That was first seen on one host and repaired IN THE FILE with a separate
script. The generator was left alone, so a fresh host reproduced it exactly.
Fixing the artifact and not the thing that writes it is how a bug gets found
twice.

Parsing and rewriting the assignment is also simply correct: it will not
double-add, and it keeps the existing entries and variable references.
"""

import os
import re
import shutil
import sys


def main(argv):
    if len(argv) < 2:
        print(f"usage: {os.path.basename(argv[0])} <layer path> [bblayers.conf]",
              file=sys.stderr)
        return 2

    layer = os.path.abspath(os.path.expanduser(argv[1]))
    conf = argv[2] if len(argv) > 2 else os.path.expanduser(
        "~/lmp/build/conf/bblayers.conf")

    if not os.path.isdir(layer):
        print(f"not a directory: {layer}", file=sys.stderr)
        return 2
    if not os.path.isfile(conf):
        print(f"not found: {conf}", file=sys.stderr)
        return 2

    with open(conf, encoding="utf-8") as fh:
        text = fh.read()

    match = re.search(r'(BBLAYERS\s*[?:+]?=\s*")(.*?)(")', text, re.S)
    if match is None:
        print("no BBLAYERS assignment found", file=sys.stderr)
        return 1

    head, body, tail = match.groups()
    entries = [e.strip() for e in body.replace("\\", " ").split() if e.strip()]

    if layer in entries:
        print(f"already listed: {layer}")
        return 0

    shutil.copyfile(conf, conf + ".addlayer.bak")

    entries.insert(0, layer)
    rebuilt = head + " \\\n" + "".join(f"  {e} \\\n" for e in entries) + tail
    text = text[:match.start()] + rebuilt + text[match.end():]

    with open(conf, "w", encoding="utf-8", newline="") as fh:
        fh.write(text)

    print(f"added: {layer}")
    print("=== BBLAYERS now")
    for e in entries:
        print("  " + e)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
