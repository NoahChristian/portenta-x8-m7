#!/usr/bin/env python3
"""Find which CRC a piece of hardware is computing, by sweeping rather than guessing.

SPDX-License-Identifier: MIT

    python tools/crcsweep.py --selftest
    python tools/crcsweep.py --bytes dump.hex --target 0x0E73
    python tools/crcsweep.py --bytes dump.hex --target 0x0E73 --spans

WHY THIS EXISTS. On 2026-12-01 the coprocessor's serial peripheral appended a
check value of 0x0E73 to an exchange over which this side computed 0x3223 with
CRC-16/CCITT-FALSE. Both ends were configured for the same polynomial and the
same initial pattern, so the disagreement is in what the hardware actually
does - and the way to settle that is to take the bytes and ask which function
maps them to the value observed, not to change one parameter at a time and
reflash to see.

Each reflash costs an erase cycle and a trial on a board whose only recovery
is another flash. The arithmetic costs nothing and answers a larger question:
not "is it this one" but "which of all of them".

WHAT IT SWEEPS, and why each axis is there:

  polynomial    the named 16-bit polynomials in common use
  initial value including all-zeros and all-ones, which is the axis most
                easily got wrong because the peripheral selects it with a
                named bit rather than a number
  input bit reflection   whether bytes enter least significant bit first
  output reflection      whether the register is reversed before use
  final XOR     0x0000 and 0xFFFF
  byte order    the observed value and its byte swap, because a 16-bit value
                read out of two 8-bit frames can arrive either way round

  --spans  also varies WHICH BYTES are covered: the whole exchange, the
           payload after the four-byte header, the exchange plus the two
           check bytes, and prefixes. A register armed at a different point
           covers a different span and so returns a value that matches
           nothing, which is what a wrong polynomial does too - so a sweep
           over polynomials alone comes back empty and sends the reader on to
           doubt the polynomial it already had right.

THE ENGINE IS PROVED BEFORE IT IS TRUSTED. `--selftest` runs the published
check values of eight named variants over the standard nine-byte message.
A sweep built on an engine that has never been checked would find a match and
mean nothing by it.
"""

import argparse
import sys


def crc16(data, poly, init, refin, refout, xorout):
    """One generic bit-serial CRC-16, with every parameter explicit.

    Written out rather than table-driven: this runs over a few kilobytes a few
    thousand times, which is nothing, and a table would hide the parameters
    that are the whole point of the exercise.
    """
    reg = init
    for byte in data:
        b = byte
        if refin:
            b = int('{:08b}'.format(b)[::-1], 2)
        reg ^= (b << 8) & 0xFFFF
        for _ in range(8):
            if reg & 0x8000:
                reg = ((reg << 1) ^ poly) & 0xFFFF
            else:
                reg = (reg << 1) & 0xFFFF
    if refout:
        reg = int('{:016b}'.format(reg)[::-1], 2)
    return reg ^ xorout


# The named variants, with their published check value over b"123456789".
# These exist to prove the engine, so the check column is the point of the
# table rather than decoration.
NAMED = [
    # name,            poly,   init,   refin, refout, xorout, check
    ("CCITT-FALSE",  0x1021, 0xFFFF, False, False, 0x0000, 0x29B1),
    ("XMODEM",       0x1021, 0x0000, False, False, 0x0000, 0x31C3),
    ("KERMIT",       0x1021, 0x0000, True,  True,  0x0000, 0x2189),
    ("MCRF4XX",      0x1021, 0xFFFF, True,  True,  0x0000, 0x6F91),
    ("X-25",         0x1021, 0xFFFF, True,  True,  0xFFFF, 0x906E),
    ("ARC",          0x8005, 0x0000, True,  True,  0x0000, 0xBB3D),
    ("MODBUS",       0x8005, 0xFFFF, True,  True,  0x0000, 0x4B37),
    ("CMS",          0x8005, 0xFFFF, False, False, 0x0000, 0xAEE7),
    ("DNP",          0x3D65, 0x0000, True,  True,  0xFFFF, 0xEA82),
    ("GENIBUS",      0x1021, 0xFFFF, False, False, 0xFFFF, 0xD64E),
    ("MAXIM",        0x8005, 0x0000, True,  True,  0xFFFF, 0x44C2),
    ("USB",          0x8005, 0xFFFF, True,  True,  0xFFFF, 0xB4C8),
]

POLYS = [0x1021, 0x8005, 0x3D65, 0xA001, 0x8408, 0x0589, 0x8BB7, 0xC867,
         0x1DCF, 0x755B, 0x5935, 0x741B, 0x9EB2, 0x080B]
INITS = [0x0000, 0xFFFF, 0x1D0F, 0x800D, 0xB2AA, 0xC6C6, 0x89EC, 0xFFFF]
XOROUTS = [0x0000, 0xFFFF]


def cmd_selftest():
    """Every named variant against its published value, in both directions."""
    fails = 0
    msg = b"123456789"
    print("the engine, against published check values over \"123456789\":")
    for name, poly, init, refin, refout, xorout, check in NAMED:
        got = crc16(msg, poly, init, refin, refout, xorout)
        if got == check:
            print("  ok    %-13s %04X" % (name, got))
        else:
            print("  FAIL  %-13s got %04X, published %04X"
                  % (name, got, check))
            fails += 1

    # And a case that must NOT pass, because an engine that returned the
    # initial value whatever it was handed would satisfy every row above for
    # a variant whose check value happened to equal its init.
    if crc16(b"", 0x1021, 0xFFFF, False, False, 0x0000) != 0xFFFF:
        print("  FAIL  the empty message should return the initial value")
        fails += 1
    else:
        print("  ok    empty message returns the initial value")
    if crc16(b"\x00", 0x1021, 0xFFFF, False, False, 0x0000) == 0xFFFF:
        print("  FAIL  one zero byte left the register unchanged")
        fails += 1
    else:
        print("  ok    one zero byte changes the register")

    print("")
    print("%d failure(s)" % fails)
    return 1 if fails else 0


def spans_of(data, extra):
    """The byte ranges a differently-armed register might have covered."""
    out = [("whole exchange, %d bytes" % len(data), data)]
    if len(data) > 4:
        out.append(("after the 4-byte header, %d bytes" % (len(data) - 4),
                    data[4:]))
    if extra is not None:
        out.append(("exchange plus the 2 check bytes, %d bytes"
                    % (len(data) + 2), data + extra))
    # A register reset part way through covers a suffix; one armed early and
    # stopped covers a prefix. Both are tried at a few plausible boundaries.
    # 1022 is here because it was missing and the omission was noticed at the
    # bench: if the check value sits INSIDE a 1024-byte exchange rather than
    # after it, the covered span is 1022 and every other boundary tried here
    # would have come back empty while the real answer went unsearched.
    for n in (248, 252, 256, 1016, 1020, 1022, 1024):
        if 0 < n < len(data):
            out.append(("first %d bytes" % n, data[:n]))
            out.append(("last %d bytes" % n, data[len(data) - n:]))
    return out


def cmd_sweep(args):
    raw = open(args.bytes, "r", encoding="utf-8").read().split()
    try:
        data = bytes(int(t, 16) for t in raw)
    except ValueError as exc:
        print("REFUSED: %s is not whitespace-separated hex bytes: %s"
              % (args.bytes, exc), file=sys.stderr)
        return 1
    if not data:
        print("REFUSED: no bytes in %s" % args.bytes, file=sys.stderr)
        return 1

    target = int(args.target, 16)
    swapped = ((target & 0xFF) << 8) | (target >> 8)
    print("%d bytes from %s" % (len(data), args.bytes))
    print("target %04X, byte-swapped %04X" % (target, swapped))
    print("")

    # The observed value's own bytes are handed in, both ways round, so the
    # span that includes the check field is actually tried. The first version
    # of this passed None here and silently skipped that span - which is the
    # arrangement a hardware RECEIVER uses, computing over data and check
    # together and expecting a fixed residue, so leaving it out would have
    # missed the one shape most likely to be in a peripheral.
    extra = bytes([target >> 8, target & 0xFF])
    ranges = spans_of(data, extra) if args.spans else \
        [("whole exchange, %d bytes" % len(data), data)]
    if args.spans:
        ranges.append(("exchange plus the check bytes reversed, %d bytes"
                       % (len(data) + 2),
                       data + bytes([target & 0xFF, target >> 8])))

    hits = 0
    tried = 0
    for label, span in ranges:
        for poly in POLYS:
            for init in sorted(set(INITS)):
                for refin in (False, True):
                    for refout in (False, True):
                        for xorout in XOROUTS:
                            tried += 1
                            got = crc16(span, poly, init, refin, refout,
                                        xorout)
                            if got in (target, swapped):
                                hits += 1
                                which = "as read" if got == target \
                                    else "BYTE SWAPPED"
                                print("  MATCH  %s" % which)
                                print("    span      %s" % label)
                                print("    poly      %04X   init %04X"
                                      % (poly, init))
                                print("    refin     %-5s  refout %-5s"
                                      % (refin, refout))
                                print("    xorout    %04X" % xorout)
                                for nm, p, i, ri, ro, xo, _c in NAMED:
                                    if (p, i, ri, ro, xo) == \
                                            (poly, init, refin, refout,
                                             xorout):
                                        print("    this is the named variant "
                                              "%s" % nm)
                                print("")

    print("%d combination(s) tried over %d span(s), %d match(es)"
          % (tried, len(ranges), hits))
    if hits == 0:
        print("")
        print("NO MATCH, which is a result rather than a failure. It means the")
        print("value did not come from a standard 16-bit CRC over any span")
        print("tried - so the bytes are not the bytes that produced it, or the")
        print("register covers something this does not model. Capture the")
        print("exchange again under the firmware that produced the value")
        print("before widening the sweep.")
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--bytes", help="file of whitespace-separated hex bytes")
    ap.add_argument("--target", help="the observed value, e.g. 0x0E73")
    ap.add_argument("--spans", action="store_true",
                    help="also vary which bytes are covered")
    args = ap.parse_args()
    if args.selftest:
        return cmd_selftest()
    if not args.bytes or not args.target:
        ap.print_help()
        return 2
    return cmd_sweep(args)


if __name__ == "__main__":
    sys.exit(main())
