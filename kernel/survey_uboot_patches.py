#!/usr/bin/env python3
"""Apply Arduino's u-boot patch series to a throwaway tree and report.

SPDX-License-Identifier: MIT

    survey_uboot_patches.py [--keep]

WHY A SURVEY RATHER THAN ONE FIX AT A TIME. Each build that reaches `do_patch`
reports only the FIRST patch that fails, because the task stops there. Fixing
that one and rebuilding costs a full dependency resolution to discover the
next, and the series has 26 patches. Applying them all once, in order, on a
copy gives the whole list in minutes.

WHY A COPY, AND WHY NOT --dry-run. The patches are cumulative: patch 0025
edits lines that patch 0001 introduced. `--dry-run` changes nothing, so every
later patch would be tested against an unpatched tree and fail for a reason
that does not exist. The series has to be really applied, which means it must
not be applied to the tree BitBake owns.

The order comes from `SRC_URI` in the layer's own include file, not from the
file names. They agree here, but the names are not the contract.

WHAT THE RESULT MEANS. Three outcomes per patch:

  ok          applied with no complaint
  fuzz        applied, but `patch` had to slide or ignore context. It worked
              and it is a warning: the patch and the tree have drifted, and
              the next upstream bump may turn it into a failure.
  FAILED      one or more hunks did not apply. Listed with the file and hunk.
"""

import argparse
import io
import os
import re
import shutil
import subprocess
import sys
import tempfile

INC = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/"
    "u-boot-fio-arduino.inc")
PATCHDIR = os.path.expanduser(
    "~/lmp/layers/meta-partner-arduino/recipes-bsp/u-boot/u-boot-fio/"
    "portenta-mx8mm")
SRC = os.path.expanduser(
    "~/lmp/build/tmp-lmp_base/work/portenta_x8-lmp-linux/u-boot-fio/"
    "imx-2023.04-r0/git")


def run(cmd, cwd=None, stdin=None):
    return subprocess.run(cmd, cwd=cwd, stdin=stdin, text=True,
                          capture_output=True)


def ordered_patches():
    """The patch names in SRC_URI order."""
    text = io.open(INC, encoding="utf-8", errors="replace").read()
    return re.findall(r"file://(\S+?\.patch)", text)


def pristine_copy(dest):
    """A clean checkout of the source tree's committed state."""
    if not os.path.isdir(os.path.join(SRC, ".git")):
        return "no .git in %s - cannot get a pristine base" % SRC
    sha = run(["git", "rev-parse", "HEAD"], cwd=SRC).stdout.strip()
    if not sha:
        return "could not read HEAD of %s" % SRC
    r = run(["git", "clone", "--quiet", "--no-hardlinks", SRC, dest])
    if r.returncode:
        return "clone failed: %s" % r.stderr.strip()[:200]
    r = run(["git", "reset", "--quiet", "--hard", sha], cwd=dest)
    if r.returncode:
        return "reset failed: %s" % r.stderr.strip()[:200]
    return None


def classify(out):
    """Return (verdict, notes) from patch's output."""
    failed = re.findall(r"Hunk #(\d+) FAILED at (\d+)", out)
    rejects = re.findall(r"rejects in file (\S+)", out)
    fuzzed = re.findall(r"Hunk #(\d+) succeeded at \d+ with fuzz (\d+)", out)
    offsets = re.findall(r"Hunk #(\d+) succeeded at \d+ \(offset", out)

    if failed:
        notes = []
        for f in rejects:
            notes.append(f)
        notes.append("hunks " + ",".join(h for h, _ in failed))
        return "FAILED", "; ".join(notes)
    if fuzzed:
        return "fuzz", "hunks " + ",".join(
            "%s(fuzz %s)" % (h, z) for h, z in fuzzed)
    if offsets:
        return "ok", "%d hunk(s) offset" % len(offsets)
    return "ok", ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", action="store_true",
                    help="leave the throwaway tree in place for inspection")
    args = ap.parse_args()

    for p, what in ((INC, "SRC_URI include"), (PATCHDIR, "patch directory"),
                    (SRC, "source tree")):
        if not os.path.exists(p):
            print("missing %s: %s" % (what, p), file=sys.stderr)
            return 2

    names = ordered_patches()
    if not names:
        print("no patches found in %s" % INC, file=sys.stderr)
        return 2
    print("series: %d patches, in SRC_URI order" % len(names))
    print()

    work = tempfile.mkdtemp(prefix="ubootsurvey-")
    tree = os.path.join(work, "git")
    try:
        err = pristine_copy(tree)
        if err:
            print(err, file=sys.stderr)
            return 2

        results = []
        stop = None
        for i, name in enumerate(names, 1):
            path = os.path.join(PATCHDIR, name)
            if not os.path.isfile(path):
                results.append((name, "MISSING", "not in %s" % PATCHDIR))
                continue
            with io.open(path, "rb") as fh:
                r = subprocess.run(
                    ["patch", "-p1", "--forward", "--fuzz=2",
                     "--no-backup-if-mismatch"],
                    cwd=tree, stdin=fh, text=True, capture_output=True)
            verdict, notes = classify(r.stdout + r.stderr)
            results.append((name, verdict, notes))
            if verdict == "FAILED" and stop is None:
                stop = i
                # Keep going: later patches may touch different files, and
                # the point of a survey is the whole list. Their results
                # become unreliable from here, which is reported below.

        width = max(len(n) for n, _, _ in results)
        print("%-*s  %-7s  %s" % (width, "patch", "result", "notes"))
        print("-" * (width + 40))
        for name, verdict, notes in results:
            print("%-*s  %-7s  %s" % (width, name, verdict, notes))

        nfail = sum(1 for _, v, _ in results if v == "FAILED")
        nfuzz = sum(1 for _, v, _ in results if v == "fuzz")
        print()
        print("%d FAILED, %d applied with fuzz, %d clean"
              % (nfail, nfuzz, len(results) - nfail - nfuzz))
        if stop:
            print()
            print("NOTE: the first failure is #%d. Results for patches after"
                  % stop)
            print("it are indicative only - they were applied to a tree")
            print("missing the earlier patch's changes.")
        if args.keep:
            print()
            print("tree kept at: %s" % tree)
        return 1 if nfail else 0
    finally:
        if not args.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
