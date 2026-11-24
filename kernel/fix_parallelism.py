#!/usr/bin/env python3
"""Size build parallelism to memory rather than to cores. No root needed.

SPDX-License-Identifier: MIT

WHAT WENT WRONG. Both knobs were set to the core count. They MULTIPLY:
`BB_NUMBER_THREADS` recipes may each spawn `PARALLEL_MAKE` compilers, so the
ceiling is their product, not their maximum. Compiling LLVM - whose heaviest
translation units take a gigabyte or two each in `cc1plus` - the memory killer
terminated the compiler outright:

    g++: fatal error: Killed signal terminated program cc1plus

The lesson is the general one, not the specific numbers: for a C++ build of
this size MEMORY is the binding constraint, and a core count says nothing
about it. The right question is how many compilers can be resident at once,
not how many can run at once.

WHY `BB_NUMBER_THREADS` STAYS HIGHER THAN `PARALLEL_MAKE`. Recipe-level
concurrency is mostly fetching, patching and packaging, which is cheap in
memory. `PARALLEL_MAKE` is what actually spawns compilers, so that is the one
that has to be conservative.

WHY CLANG IS CAPPED LOWER STILL. It is the recipe that failed, and the one
whose translation units are largest. Capping it by name leaves the rest of the
build at the general setting instead of slowing everything to suit one recipe.

These values suit a modest build host. Raise them if the machine has memory to
spare - this is a knob, not a constant.
"""

import io
import os
import sys

MARK = "# ---- parallelism sized for memory, not for cores ----"

BLOCK = '''
# ---- parallelism sized for memory, not for cores ----
# See kernel/fix_parallelism.py. These two multiply, and setting both to the
# core count had the memory killer terminate cc1plus while compiling LLVM.
BB_NUMBER_THREADS = "10"
PARALLEL_MAKE = "-j 8"

# The recipe that failed, and the one with the heaviest translation units.
PARALLEL_MAKE:pn-clang-native = "-j 5"
PARALLEL_MAKE:pn-clang = "-j 5"
'''

# The oversized settings this replaces, written as a prefix match so the
# exact number does not have to be known here.
SUPERSEDE = ("BB_NUMBER_THREADS = ", "PARALLEL_MAKE = ")


def main(argv):
    conf = argv[1] if len(argv) > 1 else os.path.expanduser(
        "~/lmp/build/conf/local.conf")

    if not os.path.isfile(conf):
        print(f"not found: {conf}", file=sys.stderr)
        return 2

    text = io.open(conf, encoding="utf-8").read()

    if MARK in text:
        print("already set")
    else:
        # Comment the old values out rather than deleting them, so what
        # changed stays visible in the file itself.
        out = []
        for line in text.splitlines(keepends=True):
            if line.lstrip().startswith(SUPERSEDE):
                out.append("# superseded, too large for memory: " + line)
            else:
                out.append(line)
        io.open(conf, "w", encoding="utf-8", newline="").write(
            "".join(out) + BLOCK)
        print("parallelism reduced")

    print()
    print("=== the relevant settings now")
    for line in io.open(conf, encoding="utf-8"):
        s = line.strip()
        if s.startswith(("BB_NUMBER_THREADS", "PARALLEL_MAKE", "# superseded")):
            print("  " + s)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
