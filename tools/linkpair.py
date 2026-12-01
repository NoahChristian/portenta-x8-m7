#!/usr/bin/env python3
"""Assert that the two ends of the link agree on the constants that pair them.

WHY THIS EXISTS. The negotiated exchange length is recoverable only because
both ends, having lost each other, independently choose the SAME fallback and
so meet again. That is the invariant the whole scheme rests on - and the two
values live in different trees, under different licenses, with no shared
header: one in the coprocessor firmware, one inside a kernel patch. Nothing
compiled either of them together, so nothing would have noticed them drifting
apart, and the symptom of drift is a link that cannot recover from the one
failure the design exists to recover from.

The boot default has no recovery at all. At boot neither end has anything to
fall back FROM, so if the defaults disagree the link is mismatched from its
first exchange and reverting cannot converge it: both ends are already where
reverting would send them.

WHAT IT DOES NOT DO. It compares the text of two declarations, so it proves
the sources agree; it cannot prove the running image and the loaded module
agree, which is what `wire` and the module parameters report at runtime. A
clean result here is a statement about the tree.

    python tools/linkpair.py            check, exit 1 on any disagreement
    python tools/linkpair.py --selftest prove the parser rejects a planted
                                        disagreement, so a clean result is
                                        evidence rather than a tautology
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# The coprocessor firmware's half.
FW_XCHG = ROOT / "shared" / "x8h7_xchg.h"
FW_WIRE = ROOT / "shared" / "x8h7.h"

# The application processor's half, which lives inside the patch rather than
# in a source file: the driver is the vendor's and we only carry the diff.
DRV_PATCH = ROOT / "kernel" / "x8h7" / \
    "0014-negotiate-the-exchange-length-at-runtime.patch"


def define(text, name):
    """The integer a `#define <name> <value>` gives, or None.

    Tolerates a `u` suffix, surrounding parentheses and added-line markers in
    a patch, because the driver's constants are read out of a diff.
    """
    pat = re.compile(
        r"^\+?\s*#\s*define\s+" + re.escape(name) + r"\s+\(?\s*(\d+)\s*u?\s*\)?",
        re.MULTILINE,
    )
    m = pat.search(text)
    return int(m.group(1)) if m else None


def initializer(text, name):
    """The integer a `static ... <name> = <value>;` gives, or None."""
    pat = re.compile(
        r"^\+?\s*static\s+[\w\s]*\b" + re.escape(name) + r"\s*=\s*(\d+)\s*;",
        re.MULTILINE,
    )
    m = pat.search(text)
    return int(m.group(1)) if m else None


def resolve_default(wire_text):
    """X8H7_DEFAULT_SUPERFRAME, following its one level of indirection."""
    pat = re.compile(
        r"^\s*#\s*define\s+X8H7_DEFAULT_SUPERFRAME\s+(\w+)", re.MULTILINE)
    m = pat.search(wire_text)
    if not m:
        return None
    alias = m.group(1)
    if alias.isdigit():
        return int(alias)
    return define(wire_text, alias)


def resolve_ceiling(wire_text):
    """X8H7_MAX_SUPERFRAME, following its one level of indirection."""
    pat = re.compile(
        r"^\s*#\s*define\s+X8H7_MAX_SUPERFRAME\s+(\w+)", re.MULTILINE)
    m = pat.search(wire_text)
    if not m:
        return None
    alias = m.group(1)
    if alias.isdigit():
        return int(alias)
    return define(wire_text, alias)


def gather(xchg_text, wire_text, drv_text):
    """Every pair, as (label, coprocessor value, host value, why it matters)."""
    return [
        (
            "fallback",
            define(xchg_text, "X8H7X_EXCHANGE_FALLBACK"),
            define(drv_text, "X8H7_EXCHANGE_FALLBACK"),
            "the length both ends retreat to; if they differ they retreat "
            "past each other and never meet",
        ),
        (
            "idle limit",
            define(xchg_text, "X8H7X_IDLE_LIMIT"),
            define(drv_text, "X8H7_IDLE_LIMIT"),
            "how many invalid exchanges each end tolerates; a large "
            "difference makes one end revert while the other is still "
            "waiting, so they trade places instead of converging",
        ),
        (
            "boot default",
            resolve_default(wire_text),
            initializer(drv_text, "exchange_bytes"),
            "the length in force before anything is commanded; a "
            "disagreement here is mismatched from the first exchange, with "
            "nothing to fall back FROM",
        ),
        (
            "ceiling",
            resolve_ceiling(wire_text),
            define(drv_text, "X8H7_BUF_SIZE"),
            "the largest length either end can be commanded to; if the host "
            "ceiling is higher it can command a length the coprocessor "
            "refuses, and the refusal is only visible in a counter",
        ),
    ]


def report(pairs):
    """Print one line per pair, zeros included, and return the failure count.

    EVERY PAIR IS PRINTED, matching the one it agreed with. A checker that
    prints only its complaints cannot be told apart from a checker that did
    not run.
    """
    bad = 0
    width = max(len(p[0]) for p in pairs)
    for label, fw, drv, why in pairs:
        if fw is None or drv is None:
            missing = "coprocessor" if fw is None else "host"
            print(f"  {label:<{width}}  NOT FOUND on the {missing} side")
            print(f"    {why}")
            bad += 1
        elif fw != drv:
            print(f"  {label:<{width}}  coprocessor {fw}  host {drv}  DIFFER")
            print(f"    {why}")
            bad += 1
        else:
            print(f"  {label:<{width}}  {fw}  agreed")
    return bad


def selftest():
    """Prove the comparison fires, by planting a disagreement in memory.

    A list-based or text-based check is evidence only about what it was given,
    so a clean run is worth no more than a demonstration that a dirty run is
    refused.
    """
    xchg = FW_XCHG.read_text(encoding="utf-8")
    wire = FW_WIRE.read_text(encoding="utf-8")
    drv = DRV_PATCH.read_text(encoding="utf-8")

    cases = 0
    fails = 0

    # It passes as it stands.
    if report(gather(xchg, wire, drv)) != 0:
        print("  SELFTEST: the tree itself does not agree")
        fails += 1
    cases += 1

    # A changed fallback must be caught.
    hurt = drv.replace("#define X8H7_EXCHANGE_FALLBACK  256u",
                       "#define X8H7_EXCHANGE_FALLBACK  512u")
    if hurt == drv:
        print("  SELFTEST: could not plant a fallback disagreement")
        fails += 1
    elif report(gather(xchg, wire, hurt)) == 0:
        print("  SELFTEST: a planted fallback disagreement was NOT caught")
        fails += 1
    cases += 1

    # A changed boot default must be caught.
    hurt = re.sub(r"static unsigned int exchange_bytes = 1024;",
                  "static unsigned int exchange_bytes = 2048;", drv)
    if hurt == drv:
        print("  SELFTEST: could not plant a default disagreement")
        fails += 1
    elif report(gather(xchg, wire, hurt)) == 0:
        print("  SELFTEST: a planted default disagreement was NOT caught")
        fails += 1
    cases += 1

    # A value the parser cannot find must be a failure, never a pass.
    hurt = drv.replace("#define X8H7_IDLE_LIMIT", "#define X8H7_IDLE_LIMIT_X")
    if report(gather(xchg, wire, hurt)) == 0:
        print("  SELFTEST: a missing constant was read as agreement")
        fails += 1
    cases += 1

    print(f"\nselftest: {cases - fails} of {cases} cases as expected")
    return 1 if fails else 0


def main():
    if "--selftest" in sys.argv:
        return selftest()

    for path in (FW_XCHG, FW_WIRE, DRV_PATCH):
        if not path.exists():
            # A check that cannot read its inputs must say so, not print
            # "agreed". A false clean is the worst outcome here.
            print(f"linkpair: cannot read {path}")
            return 1

    pairs = gather(
        FW_XCHG.read_text(encoding="utf-8"),
        FW_WIRE.read_text(encoding="utf-8"),
        DRV_PATCH.read_text(encoding="utf-8"),
    )

    print("the constants that pair the two ends of the link:")
    bad = report(pairs)
    if bad:
        print(f"\nlinkpair: {bad} disagreement(s)")
        return 1
    print("\nlinkpair: both ends agree")
    return 0


if __name__ == "__main__":
    sys.exit(main())
