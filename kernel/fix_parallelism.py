#!/usr/bin/env python3
"""Size build parallelism to memory rather than to cores. No root needed.

SPDX-License-Identifier: MIT

    fix_parallelism.py [--threads N] [--jobs N] [--clang-jobs N] [CONF]

WHY THIS EXISTS. Both knobs were first set to the core count. They MULTIPLY:
`BB_NUMBER_THREADS` recipes may each spawn `PARALLEL_MAKE` compilers, so the
ceiling is their product, not the larger of the two. Compiling LLVM - whose
heaviest translation units take a gigabyte or two each in `cc1plus` - the
memory killer terminated the compiler outright:

    g++: fatal error: Killed signal terminated program cc1plus

The lesson is the method, not any particular number: for a C++ build of this
size MEMORY is the binding constraint, and a core count says nothing about it.
The question to answer is how many compilers can be RESIDENT at once.

HOW TO CHOOSE THE NUMBERS. Budget one to two gigabytes per concurrent
compiler, leave the operating system a share, and divide. Pass the result in
rather than editing this file, so the values stay a property of the machine
running the build instead of something committed here.

WHY `--threads` MAY EXCEED `--jobs`. Recipe-level concurrency is mostly
fetching, patching and packaging, which is cheap in memory. `PARALLEL_MAKE` is
what actually spawns compilers, so it is the one that must be conservative.

WHY CLANG IS CAPPED SEPARATELY. It is the recipe that failed and the one whose
translation units are largest. Capping it by name leaves the rest of the build
at the general setting instead of slowing everything to suit one recipe.
"""

import argparse
import io
import os
import sys

MARK = "# ---- parallelism sized for memory, not for cores ----"
END = "# ---- end parallelism ----"

# Values this block supersedes, matched by prefix so the old number does not
# have to be known here.
SUPERSEDE = ("BB_NUMBER_THREADS = ", "PARALLEL_MAKE = ")


def block(threads, jobs, clang_jobs):
    return "\n".join([
        "",
        MARK,
        "# See kernel/fix_parallelism.py. These two multiply, and setting both",
        "# to the core count had the memory killer terminate cc1plus while",
        "# compiling LLVM. Sized to this machine's memory, not committed as a",
        "# constant - re-run that script to change them.",
        'BB_NUMBER_THREADS = "%d"' % threads,
        'PARALLEL_MAKE = "-j %d"' % jobs,
        "",
        "# The recipe that failed, and the one with the heaviest translation",
        "# units.",
        'PARALLEL_MAKE:pn-clang-native = "-j %d"' % clang_jobs,
        'PARALLEL_MAKE:pn-clang = "-j %d"' % clang_jobs,
        END,
        "",
    ])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("conf", nargs="?",
                    default=os.path.expanduser("~/lmp/build/conf/local.conf"))
    ap.add_argument("--threads", type=int, default=10)
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--clang-jobs", type=int, default=5)
    args = ap.parse_args()

    if not os.path.isfile(args.conf):
        print("not found: %s" % args.conf, file=sys.stderr)
        return 2

    text = io.open(args.conf, encoding="utf-8").read()
    new = block(args.threads, args.jobs, args.clang_jobs)

    if MARK in text:
        # Replace the block in place, so re-running changes the values
        # instead of appending a second block that silently wins.
        start = text.index(MARK)
        if END in text[start:]:
            stop = text.index(END, start) + len(END)
            text = text[:start] + new.strip("\n") + text[stop:]
            print("parallelism updated")
        else:
            # An older block without an end marker: cut from the marker on.
            text = text[:start].rstrip("\n") + new
            print("parallelism block replaced")
    else:
        out = []
        for line in text.splitlines(keepends=True):
            if line.lstrip().startswith(SUPERSEDE):
                out.append("# superseded, too large for memory: " + line)
            else:
                out.append(line)
        text = "".join(out).rstrip("\n") + "\n" + new
        print("parallelism set")

    io.open(args.conf, "w", encoding="utf-8", newline="").write(text)

    print()
    print("=== the relevant settings now")
    for line in io.open(args.conf, encoding="utf-8"):
        s = line.strip()
        if s.startswith(("BB_NUMBER_THREADS", "PARALLEL_MAKE", "# superseded")):
            print("  " + s)
    return 0


if __name__ == "__main__":
    sys.exit(main())
