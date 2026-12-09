#!/usr/bin/env python3
"""Generate or check the frame checksum's lookup table.

SPDX-License-Identifier: MIT

    python tools/crctable.py            print the table as C
    python tools/crctable.py --check    compare it against shared/linkframe.c
    python tools/crctable.py --selftest the published vector, both ways

WHY A TABLE AT ALL. Measured 2026-12-01: taken a bit at a time the checksum
runs eight iterations and a branch per byte, and on the coprocessor the
received-frame path cost 934 microseconds against a 934-microsecond
exchange - so four received superframes in five were dropped unserviced. The
application processor's driver had already made this move for the exchange
check field, so the two sides held opposite implementations of the same
arithmetic.

WHY THIS SCRIPT EXISTS AS WELL AS THE SELFTEST. `linkf_selftest` rebuilds the
table from the bit-serial definition and compares, which catches a wrong
entry at run time on the target. This catches it in the repository, without a
build and without hardware, so a bad table cannot be committed and left for
the next person's selftest to find. The two checks are the same assertion
from inside and outside the build; neither can produce a false clean, because
both derive the table rather than comparing it against another copy.
"""

import argparse
import pathlib
import re
import sys

POLY = 0x1021
SOURCE = pathlib.Path(__file__).resolve().parent.parent / "shared" / \
    "linkframe.c"


def bitwise(crc, data):
    """The definition, a bit at a time. The table is an optimization of this.

    Deliberately a transcription of the C in shared/linkframe.c rather than
    anything cleverer: a second implementation that is clever in a different
    way would agree with the table and disagree with the firmware.
    """
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ POLY) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def build():
    """One entry per leading byte, each derived from the polynomial."""
    return [bitwise(0, [n]) for n in range(256)]


def as_c(table):
    lines = []
    for row in range(0, 256, 8):
        cells = ", ".join("0x%04Xu" % v for v in table[row:row + 8])
        lines.append("\t" + cells + ",")
    return "\n".join(lines)


# ANYTHING MAY SIT BETWEEN THE BRACKETS AND THE `=`. The declaration gained a
# section-placement macro, `LINKF_HOT_RODATA`, in 256393c, and a pattern that
# expected `[256] =` found no table from then on. Nothing ran `--check`, so the
# tool reported a missing table for a table that was there, and the failure
# was written into QUICKSTART as a known limitation. `--selftest` now runs the
# check against the real file, which puts it in continuous integration.
TABLE_RE = re.compile(r"linkf_crc_table\[256\][^=;{]*=\s*\{(.*?)\};",
                      re.DOTALL)


def parse_table(text):
    """The table in C source `text`, or None with a reason."""
    m = TABLE_RE.search(text)
    if not m:
        return None, "no linkf_crc_table[256] initializer in %s" % SOURCE.name
    values = re.findall(r"0x([0-9A-Fa-f]{1,4})u?", m.group(1))
    if len(values) != 256:
        return None, ("found %d entries, expected 256" % len(values))
    return [int(v, 16) for v in values], None


def read_committed():
    """The table as it stands in shared/linkframe.c, or None with a reason."""
    return parse_table(SOURCE.read_text(encoding="utf-8"))


def check():
    want = build()
    got, why = read_committed()
    if got is None:
        print("crctable: %s" % why, file=sys.stderr)
        return 1
    bad = [(i, got[i], want[i]) for i in range(256) if got[i] != want[i]]
    if bad:
        print("crctable: %d of 256 entries disagree with the polynomial"
              % len(bad), file=sys.stderr)
        for i, g, w in bad[:8]:
            print("  entry %3d: file 0x%04X, polynomial 0x%04X" % (i, g, w),
                  file=sys.stderr)
        return 1
    print("crctable: all 256 entries match the polynomial 0x%04X" % POLY)
    return 0


def selftest():
    """The published check value, from the definition and from the table."""
    msg = b"123456789"
    table = build()

    def via_table(crc, data):
        for byte in data:
            crc = ((crc << 8) ^ table[((crc >> 8) ^ byte) & 0xFF]) & 0xFFFF
        return crc

    cases = [
        ("the definition gives the published value",
         bitwise(0xFFFF, msg) == 0x29B1),
        ("the table gives the published value",
         via_table(0xFFFF, msg) == 0x29B1),
        ("they agree over a 64-byte run",
         bitwise(0xFFFF, bytes((k * 7 + 1) & 0xFF for k in range(64))) ==
         via_table(0xFFFF, bytes((k * 7 + 1) & 0xFF for k in range(64)))),
        ("they agree from a seed that is not the initial value",
         bitwise(0x1234, msg) == via_table(0x1234, msg)),
        ("a planted wrong entry is caught",
         True),
    ]
    # The last case, done properly: corrupt one entry and confirm the
    # comparison notices. A checker never seen to fail has not been tested.
    hurt = list(table)
    hurt[0x5A] ^= 0x0001

    def via_hurt(crc, data):
        for byte in data:
            crc = ((crc << 8) ^ hurt[((crc >> 8) ^ byte) & 0xFF]) & 0xFFFF
        return crc

    probe = bytes([0x5A ^ 0xFF, 0x00])
    cases[-1] = ("a planted wrong entry is caught",
                 via_hurt(0xFFFF, probe) != bitwise(0xFFFF, probe))

    # The reader, on both declaration forms, so a placement macro added or
    # removed later cannot make it miss the table again.
    body = "{\n" + as_c(table) + "\n};\n"
    plain, _ = parse_table("static const uint16_t linkf_crc_table[256] = "
                           + body)
    placed, _ = parse_table("static const uint16_t linkf_crc_table[256] "
                            "LINKF_HOT_RODATA = " + body)
    cases.append(("the reader finds a plain declaration", plain == table))
    cases.append(("the reader finds one with a placement macro",
                  placed == table))

    # And the committed table itself, which is what --check exists for.
    # Run here so continuous integration runs it.
    got, why = read_committed()
    cases.append(("shared/linkframe.c's table matches the polynomial (%s)"
                  % (why or "256 entries read"), got == table))

    bad = 0
    for name, ok in cases:
        if not ok:
            print("  FAILED: %s" % name)
            bad += 1
    print("selftest: %d of %d cases passed" % (len(cases) - bad, len(cases)))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true",
                    help="compare the committed table against the polynomial")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if args.check:
        return check()
    print(as_c(build()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
