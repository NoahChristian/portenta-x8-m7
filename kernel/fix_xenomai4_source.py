#!/usr/bin/env python3
"""Point the Xenomai 4 userspace at the project's current host.

SPDX-License-Identifier: MIT

    fix_xenomai4_source.py [--check] [--revert]

THE FAILURE, AND THE TWO WRONG DIAGNOSES BEFORE THE RIGHT ONE.

    ERROR: xenomai4-git-r0 do_fetch: ... git clone --bare --mirror
        https://source.denx.de/Xenomai/xenomai4/libevl.git
        failed with exit code 128, no output

First read: an upstream outage. Wrong - the host answers.
Second read: broken IPv6, since the build environment resolved only an
address of that family. Wrong - forcing either family gave the same result,
and both environments connect to the same address.

What it actually is:

    default client identification (curl/7.81.0, or git's):  http 502
    browser-like identification:                            http 200

Five attempts each way, both reproducible. The host runs Anubis, a
proof-of-work gate that answers browsers and refuses automated clients. The
502 is that gate, not a failing backend, which is why "GitLab is not
responding" was misleading and why retrying never helped.

**Nothing here defeats that gate.** Making the build present itself as a
browser would be the exact thing it exists to stop, and would not be a fix
anyway, because of what came next:

THE HOST IS GOING AWAY. DENX announced in July 2025 that it was winding down
and entering voluntary liquidation. So `source.denx.de` is infrastructure
belonging to a company in liquidation, and the recipe's URL is stale
regardless of any gate in front of it.

THE PROJECT MOVED, AND THIS FOLLOWS IT. The current canonical location is
GitLab, which the EVL build documentation now gives and where the project
page is dated to the same month as that announcement:

    git://gitlab.com/Xenomai/xenomai4/libevl.git

VERIFIED AS THE SAME HISTORY, NOT ASSUMED TO BE. A URL that fetches
successfully proves nothing on its own - a fork or a re-import would also
fetch, and would silently build different sources under the same revision
name. The recipe pins an exact revision, so that is the test:

    git cat-file -e 49beb39a88fbb7bca43ab27ac9e53abbb1695262   -> present
    merge-base --is-ancestor <that> refs/heads/master          -> yes

The pinned commit exists there and is reachable from the branch the recipe
names, so the fetch yields byte-identical source. Checking that the revision
merely EXISTS would not have been enough either: bitbake's git fetcher
requires it to be reachable from the named branch, and `git ls-remote` lists
only ref tips - it reported the revision absent, which is why that result was
not taken as evidence.

WHAT THIS REPLACES. `kernel/defer_xenomai4_userspace.py` dropped the package
so the image could be built without it. That was a workaround for a fetch
that could not succeed; this fixes the fetch, so run that script with
--revert afterwards and the full Xenomai 4 userspace goes back in.

THIS IS A LOCAL EDIT TO A FETCHED LAYER. `repo sync` reverts it. Idempotent,
with a timestamped backup beside the original, and --revert to undo.
"""

import argparse
import io
import os
import shutil
import sys
import time

RECIPE = os.path.expanduser(
    "~/lmp/layers/meta-lmp/meta-lmp-base/recipes-kernel/xenomai4/"
    "xenomai4_git.bb")

OLD_HOST = "source.denx.de"
NEW_HOST = "gitlab.com"

# The revision the recipe pins, checked against the new host before this
# script is run. Recorded so a future reader can repeat the check.
PINNED = "49beb39a88fbb7bca43ab27ac9e53abbb1695262"

NOTE = [
    "# Host changed by kernel/fix_xenomai4_source.py.",
    "# source.denx.de belongs to a company that entered liquidation in July",
    "# 2025, and it now answers only browsers, so an automated fetch cannot",
    "# succeed there. GitLab is the project's current location. Same branch,",
    "# same SRCREV, and the pinned revision was confirmed present there and",
    "# reachable from that branch before this change was made.",
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true",
                    help="report what would change, change nothing")
    ap.add_argument("--revert", action="store_true",
                    help="point it back at the original host")
    args = ap.parse_args()

    if not os.path.isfile(RECIPE):
        print("missing recipe: %s" % RECIPE, file=sys.stderr)
        return 2

    lines = io.open(RECIPE, encoding="utf-8",
                    errors="replace").read().splitlines()

    frm, to = (NEW_HOST, OLD_HOST) if args.revert else (OLD_HOST, NEW_HOST)

    hits = [i for i, l in enumerate(lines)
            if l.startswith("SRC_URI") and frm in l]
    if not hits:
        already = [i for i, l in enumerate(lines)
                   if l.startswith("SRC_URI") and to in l]
        if already:
            print("already pointing at %s" % to)
            return 0
        print("no SRC_URI line mentions %s - refusing to guess" % frm,
              file=sys.stderr)
        for i, l in enumerate(lines):
            if l.startswith("SRC_URI"):
                print("  line %d: %s" % (i + 1, l), file=sys.stderr)
        return 1
    if len(hits) != 1:
        print("%d SRC_URI lines mention %s - need exactly 1"
              % (len(hits), frm), file=sys.stderr)
        return 1
    at = hits[0]

    # Sanity: the revision this was verified against must still be the one
    # the recipe pins. If someone bumped it, the check no longer applies and
    # the move has to be re-verified rather than trusted.
    if not args.revert:
        pins = [l for l in lines if l.startswith("SRCREV")]
        if not any(PINNED in l for l in pins):
            print("the recipe no longer pins the revision this move was",
                  file=sys.stderr)
            print("verified against (%s)." % PINNED[:12], file=sys.stderr)
            print("re-check the new host before changing it:", file=sys.stderr)
            for l in pins:
                print("  %s" % l, file=sys.stderr)
            return 1

    new_line = lines[at].replace(frm, to)

    if args.check:
        print("recipe: %s" % RECIPE)
        print("line %d" % (at + 1))
        print("  -  %s" % lines[at])
        print("  +  %s" % new_line)
        return 0

    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = "%s.bak-%s" % (RECIPE, stamp)
    shutil.copyfile(RECIPE, backup)

    out = lines[:at]
    if not args.revert:
        out += NOTE
    out += [new_line] + lines[at + 1:]
    # On revert, drop the note again.
    if args.revert:
        out = [l for l in out if l not in NOTE]

    io.open(RECIPE, "w", encoding="utf-8", newline="").write(
        "\n".join(out) + "\n")

    print("pointed the Xenomai 4 userspace at %s" % to)
    print("backup: %s" % backup)
    if not args.revert:
        print()
        print("Then put the package back and fetch:")
        print("    python3 defer_xenomai4_userspace.py --revert")
        print("    ./lmp_build.sh fetch")
    return 0


if __name__ == "__main__":
    sys.exit(main())
