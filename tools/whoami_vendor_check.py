#!/usr/bin/env python3
"""Byte-compare the vendored whoami core against the upstream reference.

    python tools/whoami_vendor_check.py [--upstream <dir>]

WHY VENDORED AT ALL.  The reference is copied in rather than depended on: a
build that needs a neighboring clone breaks for anyone who has only this
repository, and it silently changes what this firmware compiles whenever the
neighbor is edited.  Copying removes both problems and creates exactly one:
the copy can drift.

So the copy is checked.  Two copies that must agree and are never compared
are one copy and one liability.

EXIT CODES, AND THE MIDDLE ONE IS THE POINT:

    0  the vendored files are byte-identical to upstream
    1  they DIFFER - this is a real failure, and the diff says which
    2  upstream is not present, so NOTHING WAS CHECKED

2 is not success.  A missing reference means this run said nothing about the
vendored copy, and a runner that reports that as green is the false-clean
failure this bench has paid for more than once.  The caller decides whether
"not checked" is acceptable here - on a machine without the reference it
usually is, in CI it is not - but it never gets to find out by accident.
"""

import argparse
import difflib
import hashlib
import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VENDORED = os.path.join(REPO, "shared")

# Relative to the upstream root.
#
# BOTH HALVES ARE VENDORED HERE, which differs from other consumers of this
# reference on purpose. A board that only emits reports has no use for a
# parser, and vendoring one nothing calls would be a copy with no user to
# notice it drifting. This project is both ends: the firmware emits, and the
# host tooling reads what came back in order to decide whether to talk to it
# at all. So the parser has a caller, and therefore gets checked.
#
# The parser is deliberately the upstream one rather than something written
# here. A report arrives from a device that has not been identified yet, so
# every number in it is input - including the counts saying how far to read.
# The upstream module bounds all of them. A hand-rolled reader would have to
# re-derive that, and would get it wrong in a way that only shows up when
# something malformed arrives.
FILES = [("whoami_core.c", os.path.join("ref", "c", "whoami_core.c")),
         ("whoami_core.h", os.path.join("ref", "c", "whoami_core.h")),
         ("whoami.py", os.path.join("ref", "python", "whoami.py"))]

# WHERE THE REFERENCE LIVES IS NOT WRITTEN HERE.
#
# It is a separate repository, and naming it in this file would put that name
# into every commit that carries this file - which is a scrub waiting to
# happen the day this repository's visibility changes, performed later and
# under time pressure by someone guessing which mentions were load-bearing.
# A relative path is no better than an absolute one for that purpose: the
# directory name IS the project name.
#
# So the location is supplied, by --upstream or by this environment variable,
# and the check reports SKIPPED rather than inventing a guess. A skip is exit
# 2 and not a pass, so an unset path cannot be mistaken for a clean result.
UPSTREAM_ENV = "WHOAMI_UPSTREAM"
DEFAULT_UPSTREAM = [p for p in (os.environ.get(UPSTREAM_ENV),) if p]


def sha(path):
    with open(path, "rb") as fh:
        return hashlib.sha256(fh.read()).hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--upstream", help="the reference checkout")
    args = ap.parse_args()

    roots = [args.upstream] if args.upstream else DEFAULT_UPSTREAM
    root = next((r for r in roots
                 if r and os.path.isdir(os.path.join(r, "ref", "c"))), None)

    if root is None:
        print("whoami-vendor: SKIPPED - no reference checkout found.")
        if roots:
            print("               Looked in:")
            for r in roots:
                print("                 %s" % os.path.normpath(r))
        else:
            print("               No location was given. Pass --upstream, or")
            print("               set %s to the reference checkout."
                  % UPSTREAM_ENV)
        print("               NOTHING WAS CHECKED.  This is exit 2, not a pass.")
        return 2

    bad = 0
    for name, rel in FILES:
        mine = os.path.join(VENDORED, name)
        theirs = os.path.join(root, rel)
        if not os.path.exists(mine):
            print("whoami-vendor: FAIL %s is missing from the sketch" % name)
            bad += 1
            continue
        if not os.path.exists(theirs):
            print("whoami-vendor: FAIL %s is missing upstream at %s"
                  % (name, theirs))
            bad += 1
            continue
        a, b = sha(mine), sha(theirs)
        if a == b:
            print("whoami-vendor: ok   %-14s %s" % (name, a[:12]))
            continue
        bad += 1
        print("whoami-vendor: FAIL %s has drifted from upstream" % name)
        print("               vendored %s" % a[:12])
        print("               upstream %s" % b[:12])
        with open(mine, "r", encoding="utf-8", errors="replace") as fh:
            ml = fh.readlines()
        with open(theirs, "r", encoding="utf-8", errors="replace") as fh:
            tl = fh.readlines()
        for line in list(difflib.unified_diff(
                tl, ml, "upstream/" + name, "vendored/" + name))[:40]:
            print("               " + line.rstrip("\n"))

    print()
    print("whoami-vendor: %d file(s) checked against %s, %d drifted"
          % (len(FILES), os.path.normpath(root), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
