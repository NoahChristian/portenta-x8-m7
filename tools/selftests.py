#!/usr/bin/env python3
"""Run every host test this tree has, and say which ran.

SPDX-License-Identifier: MIT

    python tools/selftests.py

No board, no toolchain, standard library only. Continuous integration runs
exactly this, so a local pass and a pass there are the same list.

THE LIST IS DISCOVERED, NOT WRITTEN DOWN. Every tools/*.py that mentions
`--selftest` is run with it, and every tools/test_*.py is run bare. A new
tool with a selftest joins without anyone editing this file. The commands in
EXTRA are the ones QUICKSTART.md lists that take a subcommand rather than the
flag, and those have to be named.

ONE LINE PER TEST, PASSES INCLUDED. The passes are what show a test ran.

A FLOOR ON THE COUNT. Discovery that quietly found fewer files - a renamed
flag, a moved directory - would report clean about less than it did before.
MIN_RUNS is the count on the day this was written, and a run below it fails.
Raise it when tests are added; lower it only by deleting a test on purpose.

Each test gets stdin closed. A command that reads stdin with nothing on it
blocks forever with no output, and in continuous integration that is a job
that hangs until the platform kills it.
"""

import glob
import os
import subprocess
import sys
import time

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
SELF = os.path.basename(__file__)

EXTRA = [
    ["linkpair.py"],
    ["imgsign.py", "selftest"],
    ["m7load.py", "selftest"],
    ["m7load.py", "rehearse"],
]

MIN_RUNS = 29
TIMEOUT_S = 300


def discover():
    runs = []
    for path in sorted(glob.glob(os.path.join(TOOLS, "*.py"))):
        name = os.path.basename(path)
        if name == SELF:
            continue
        if name.startswith("test_"):
            runs.append([name])
            continue
        with open(path, encoding="utf-8", errors="replace") as f:
            if "--selftest" in f.read():
                runs.append([name, "--selftest"])
    return runs + EXTRA


def main():
    runs = discover()
    failed = []
    for argv in runs:
        label = " ".join(argv)
        start = time.monotonic()
        try:
            p = subprocess.run([sys.executable, os.path.join(TOOLS, argv[0])]
                               + argv[1:], cwd=REPO, stdin=subprocess.DEVNULL,
                               capture_output=True, text=True,
                               timeout=TIMEOUT_S)
            rc, out = p.returncode, p.stdout + p.stderr
        except subprocess.TimeoutExpired as e:
            rc = "timeout after %d s" % TIMEOUT_S
            out = (e.stdout or "") if isinstance(e.stdout, str) else ""
        took = time.monotonic() - start
        if rc == 0:
            print("pass  %-32s %5.1f s" % (label, took))
        else:
            print("FAIL  %-32s %5.1f s  exit %s" % (label, took, rc))
            for line in out.strip().splitlines()[-20:]:
                print("      | " + line)
            failed.append(label)
        sys.stdout.flush()

    print()
    print("%d run, %d failed" % (len(runs), len(failed)))
    if len(runs) < MIN_RUNS:
        print("FAIL  %d run, below the floor of %d: a test went missing"
              % (len(runs), MIN_RUNS))
        return 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
