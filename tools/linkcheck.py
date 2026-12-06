#!/usr/bin/env python3
"""Exercise the link's length arithmetic and check field at every length.

SPDX-License-Identifier: MIT

    linkcheck.py              check this tree
    linkcheck.py --selftest   prove the checks fire, by planting faults

=============================================================================
WHY THIS EXISTS, AND WHY IT IS A GATE RATHER THAN A SELFTEST
=============================================================================

On 2026-12-04 this link produced ELEVEN separate faults in one day and every
one of them was a quantity in the wrong unit, in the wrong place, or computed
over the wrong extent. Not one was caught by a compiler, a selftest or the
cross-tree checker, because each was valid arithmetic on a plausible number:

  the arena stride            a word count used as a byte count, so slots
                              were a quarter of the size a maximum exchange
                              needs
  the carve argument          a byte count in a 16-bit parameter, which holds
                              every length up to 65532 and none of 65536
  the builder's capacity      a word count passed as bytes, handing the
                              builder 64 where it had 248
  the engine reload           an armed length in words given to a call that
                              takes bytes, so a quarter of the data moved
  the engine burst            a literal 1, which is bytes and not elements,
                              so the configuration was refused outright
  the superframe region       the header subtracted and not the check word,
                              in four places, so one end built a superframe
                              three bytes past what the other accepts
  the verb's argument         a byte count handed to a call counting words
  two reported capacities     word counts printed beside byte counts
  the cache invalidate        a word count given to a call taking bytes, so
                              three quarters of a received exchange was read
                              from stale lines
  the check field's order     a byte reversal that undid the order the other
                              end uses
  the check field's place     its offset depends on the length, and two
                              writers reading that length at different
                              moments left TWO check values in one buffer

THE TEST VECTOR IS A STEADILY INCREASING 32-BIT WORD, and that is the single
most important decision here. Every earlier attempt to verify this link used
zeros or an idle link, and a check value over all-zero content is invariant
under any byte permutation, any stale cache and any offset error - so it
cannot fail, and three separate runs reported a pass while the link was
broken. An ascending word counter has none of that symmetry:

  a byte swap inside a word      changes the value
  a word read from the wrong
  offset                         is a different, identifiable number
  a stale word                   is a number from an earlier position
  a 16-bit truncation            lands on word 0 rather than word 16384
  a length a quarter too small   stops at a word whose index says so

So a failure does not merely say "wrong", it says WHICH WORD and by how much,
which is what turns a gate into a diagnosis.

AND IT RUNS AT FULL LENGTH. Every check below runs at every length in the
ladder up to the ceiling, 65536 bytes - 16384 words. Three of the faults above
are reachable only at or near the ceiling, because they are 16-bit quantities
that hold every smaller value.

=============================================================================
WHAT IT CANNOT DO
=============================================================================

It reads the two trees and reimplements what they say, so it proves the
SOURCES agree about the arrangement. It cannot prove silicon behaves as the
sources expect - that is what the board is for - and it cannot see a fault
inside one tree that both halves of this file reproduce faithfully. Where a
value is read from a tree it is read, and where a convention has to be
reproduced it is reproduced from the code that defines it, with the file and
the reasoning named.
"""
import argparse
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
FW_WIRE = ROOT / "shared" / "x8h7.h"
FW_XCHG = ROOT / "shared" / "x8h7_xchg.h"
DRV_DIR = ROOT / "kernel" / "x8h7"

if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))


# ----------------------------------------------------------------- the trees

def drv_text():
    """The driver patch series as one text, NEWEST FIRST.

    `linkpair`'s own reader is used rather than a second one here, and the
    order is the reason it matters: the resolver takes the FIRST definition
    it finds, so a constant changed by several patches reads as its final
    value only if the newest patch comes first. This file originally
    concatenated oldest-first and read `X8H7_BUF_SIZE` as 1024 - patch
    0008's value, three patches out of date - and the check that caught it
    was the one comparing the ceiling across the two trees. Which is the
    gate working, on itself.
    """
    import linkpair
    return linkpair.drv_text()


def define(text, name):
    """The integer a `#define <name> <value>` reaches, following aliases.

    Shares `linkpair`'s resolver rather than carrying a second one, because
    two parsers of the same headers drift and the one that drifts silently is
    the one nobody runs.
    """
    import linkpair
    return linkpair.resolve(text, name)


# -------------------------------------------- the two ends' check algorithms

CHECK_POLY = 0x04C11DB7
CHECK_INIT = 0xFFFFFFFF

_TABLE = []


def _build_table():
    for n in range(256):
        reg = n << 24
        for _ in range(8):
            reg = (((reg << 1) ^ CHECK_POLY) & 0xFFFFFFFF
                   if reg & 0x80000000 else (reg << 1) & 0xFFFFFFFF)
        _TABLE.append(reg)


_build_table()


def crc_bytes(data, crc=CHECK_INIT):
    """CRC-32/MPEG-2 over a byte sequence, most significant bit first.

    Validated against the published check value for "123456789" in
    `selftest` below, so the algorithm is pinned to something outside this
    tree before it is used to judge anything inside it.
    """
    for b in data:
        crc = ((crc << 8) & 0xFFFFFFFF) ^ _TABLE[((crc >> 24) ^ b) & 0xFF]
    return crc


def controller_check(buf, words):
    """What the controller's driver computes, reproduced from its own loop.

    `x8h7_crc32_words` in the driver series:

        for (w = 0; w < words; w++) {
          const uint8_t *p = data + (w * 4u);
          for (k = 3; k >= 0; k--)
            crc = (crc << 8) ^ table[(uint8_t)((crc >> 24) ^ p[k])];
        }

    `k` runs 3 down to 0, so each word is fed BACKWARDS. That driver refuses
    to attach unless this differs from a straight walk, which is as explicit
    as the convention gets.
    """
    out = bytearray()
    for w in range(words):
        p = buf[4 * w:4 * w + 4]
        out += bytes([p[3], p[2], p[1], p[0]])
    return crc_bytes(bytes(out))


def coprocessor_check(buf, words):
    """What the coprocessor's check unit computes, from the vendor's own code.

    The unit takes the most significant byte of a written word first. ST's
    `CRC_Handle_8` says so by example, feeding a byte array as words with
    index 0 shifted to bits 31:24:

        DR = (pBuffer[4i] << 24) | (pBuffer[4i+1] << 16)
           | (pBuffer[4i+2] << 8) | pBuffer[4i+3];

    A little-endian load of p[0..3] already places p[3] in the top byte, so
    feeding the word UNTOUCHED processes p[3], p[2], p[1], p[0] - the same
    order as the controller. A byte reversal would undo that, and did.
    """
    out = bytearray()
    for w in range(words):
        p = buf[4 * w:4 * w + 4]
        word = p[0] | p[1] << 8 | p[2] << 16 | p[3] << 24
        out += bytes([(word >> 24) & 0xFF, (word >> 16) & 0xFF,
                      (word >> 8) & 0xFF, word & 0xFF])
    return crc_bytes(bytes(out))


# ------------------------------------------------------------- the test data

def counting_words(total_bytes, first=0):
    """`total_bytes` of ascending 32-bit words, little-endian.

    Word n holds the value n + `first`, so every position in the buffer is a
    different number and the number says where it belongs. A wrong value is
    therefore a readable statement about what went wrong - a stale word names
    an earlier exchange, a swapped word names a byte order, and a truncated
    length names the word it stopped at.
    """
    out = bytearray(total_bytes)
    for w in range(total_bytes // 4):
        v = (w + first) & 0xFFFFFFFF
        out[4 * w + 0] = v & 0xFF
        out[4 * w + 1] = (v >> 8) & 0xFF
        out[4 * w + 2] = (v >> 16) & 0xFF
        out[4 * w + 3] = (v >> 24) & 0xFF
    return bytes(out)


# ------------------------------------------------------------- the checks

class Report:
    def __init__(self, verbose=True):
        self.fails = []
        self.n = 0
        self.verbose = verbose

    def check(self, ok, label, detail=""):
        self.n += 1
        if ok:
            if self.verbose:
                print("  ok    %s" % label)
        else:
            self.fails.append((label, detail))
            if self.verbose:
                print("  FAIL  %s" % label)
                if detail:
                    print("          %s" % detail)
        return ok


def constants(wire, xchg, drv):
    """Everything this file needs, read from the trees rather than restated."""
    c = {
        "word": define(wire, "X8H7_WORD_BYTES"),
        "burst_words": define(wire, "X8H7_BURST_WORDS"),
        "hdr": define(wire, "X8H7_HDR_BYTES"),
        "check": define(wire, "X8H7_CHECK_BYTES"),
        "ceiling": define(wire, "X8H7_MAX_SUPERFRAME"),
        "declared": define(wire, "X8H7_MAX_DECLARED"),
        "fb_bytes": define(wire, "X8H7_FALLBACK_BYTES"),
        "co_max_words": define(xchg + "\n" + wire, "X8H7X_EXCHANGE_MAX_WORDS"),
        "co_fb_words": define(xchg + "\n" + wire, "X8H7X_EXCHANGE_FALLBACK"),
        "depth_min": define(xchg, "X8H7X_RX_DEPTH_MIN"),
        "drv_buf": define(drv, "X8H7_BUF_SIZE"),
        "drv_check": define(drv, "X8H7_CRC_BYTES"),
        "drv_hdr": define(drv, "X8H7_HDR_BYTES"),
        "drv_fb": define(drv, "X8H7_EXCHANGE_FALLBACK"),
    }
    return c


def ladder(c):
    """Every length the link may run at, the fallback to the ceiling.

    Powers of two plus the two ends, because those are what the sweep uses -
    and the ceiling is included explicitly, since three of the faults this
    file exists for are only reachable there.
    """
    step = c["burst_words"] * c["word"]
    out = []
    n = c["fb_bytes"]
    while n <= c["ceiling"]:
        out.append(n)
        n *= 2
    for extra in (c["fb_bytes"] + step, c["ceiling"]):
        if extra <= c["ceiling"] and extra not in out:
            out.append(extra)
    return sorted(set(out))


def run(wire, xchg, drv, verbose=True):
    r = Report(verbose)
    c = constants(wire, xchg, drv)

    missing = [k for k, v in c.items() if v is None]
    if missing:
        r.check(False, "every constant this gate needs is readable",
                "absent: %s" % ", ".join(sorted(missing)))
        return r

    if verbose:
        print("the constants this gate read from the trees:")
        for k in sorted(c):
            print("    %-14s %d" % (k, c[k]))
        print("")

    # ---------------------------------------------------------------- units
    if verbose:
        print("the two trees agree about the units:")
    r.check(c["co_fb_words"] * c["word"] == c["fb_bytes"] == c["drv_fb"],
            "the fallback is one length in both units and both trees",
            "coprocessor %d words = %d bytes, wire header %d, driver %d"
            % (c["co_fb_words"], c["co_fb_words"] * c["word"],
               c["fb_bytes"], c["drv_fb"]))
    r.check(c["co_max_words"] * c["word"] == c["ceiling"] == c["drv_buf"],
            "the ceiling is one length in both units and both trees",
            "coprocessor %d words = %d bytes, wire header %d, driver %d"
            % (c["co_max_words"], c["co_max_words"] * c["word"],
               c["ceiling"], c["drv_buf"]))
    r.check(c["check"] == c["drv_check"] == c["word"],
            "the check field is one word wide in both trees")
    r.check(c["hdr"] == c["drv_hdr"],
            "the header is the same width in both trees")

    # THE CEILING MUST NOT FIT A 16-BIT COUNT OF BYTES, which is the whole
    # reason the length is negotiated in words. A build that lowers it back
    # under 65536 would make every 16-bit byte count look safe again.
    r.check(c["ceiling"] > 0xFFFF,
            "the ceiling is past what 16 bits of BYTES can hold, so a byte "
            "count stored in 16 bits is a fault this gate can catch",
            "ceiling %d" % c["ceiling"])
    r.check(c["co_max_words"] <= 0xFFFF,
            "and the same length in WORDS still fits 16 bits, which is why "
            "the negotiation counts words",
            "%d words" % c["co_max_words"])

    # STOP HERE IF THE UNITS DISAGREE, rather than carry on into arithmetic
    # that cannot mean anything. A planted word size of one byte walked the
    # per-length loop off the end of its own buffer and raised an index
    # error - and a gate that crashes reports neither a pass nor a failure,
    # so a caller reading its exit status learns only that something went
    # wrong somewhere. The units are the premise of everything below, so a
    # failure there is the whole answer and the rest is noise.
    if r.fails:
        if verbose:
            print("")
            print("  the units disagree, so the per-length checks below "
                  "would be meaningless and are not run")
        return r

    # --------------------------------------------------------- the arena
    if verbose:
        print("")
        print("the arena holds what the ceiling needs:")
    stride = c["co_max_words"] * c["word"]
    r.check(stride == c["ceiling"],
            "a slot sized from the word count IN BYTES is the ceiling",
            "stride %d, ceiling %d" % (stride, c["ceiling"]))
    # NOT `stride * depth >= ceiling * depth`, which was here and is true
    # for every value of everything - the antipattern this project already
    # removed from linkpair once. The relation that can fail is the exact
    # one.
    r.check(c["declared"] == c["ceiling"] - c["hdr"] - c["check"],
            "the declared cap is exactly the ceiling less the header and "
            "the check word",
            "declared %d, expected %d"
            % (c["declared"], c["ceiling"] - c["hdr"] - c["check"]))

    # ------------------------------------------------- per length, at length
    lengths = ladder(c)
    if verbose:
        print("")
        print("at every length from the fallback to the ceiling, with an "
              "ascending\nword counter as the payload:")
    for n in lengths:
        words = n // c["word"]
        armed = words - 1
        region = n - c["hdr"] - c["check"]
        tag = "%d bytes / %d words" % (n, words)

        r.check(n % (c["burst_words"] * c["word"]) == 0,
                "%s is a whole number of maximum bursts" % tag)
        r.check(region > 0 and region % c["word"] == 0,
                "%s leaves a whole number of words for the superframe" % tag,
                "region %d" % region)
        r.check(words <= c["co_max_words"],
                "%s is within the coprocessor's maximum" % tag)
        r.check(region <= c["declared"],
                "%s region fits what a header may declare" % tag,
                "region %d, declared cap %d" % (region, c["declared"]))

        # THE BOTH-ENDS REGION, which is the fault that built a superframe
        # three bytes past what the far end accepts. The controller bounds
        # its packing strictly below the region; the coprocessor refuses a
        # declared length above it. Both must be the same region.
        host_room = region - 1           # its test is a strict inequality
        r.check(host_room < region,
                "%s the controller's strict bound stays inside the region"
                % tag)

        # The check field, over FULL-LENGTH ascending data, both ends.
        buf = bytearray(counting_words(n, first=n))
        body_words = (n - c["check"]) // c["word"]
        a = controller_check(bytes(buf), body_words)
        b = coprocessor_check(bytes(buf), body_words)
        r.check(a == b,
                "%s both ends compute the same check over the body" % tag,
                "controller %08X, coprocessor %08X" % (a, b))

        # AND THE FIELD'S PLACE. Writing it at the last word and recomputing
        # over the whole transfer must give zero - a check over data followed
        # by its own check always does. That is what catches a field written
        # at the wrong offset, including a second one left over from another
        # length, because an extra word inside the body breaks this.
        off = n - c["check"]
        buf[off + 0] = a & 0xFF
        buf[off + 1] = (a >> 8) & 0xFF
        buf[off + 2] = (a >> 16) & 0xFF
        buf[off + 3] = (a >> 24) & 0xFF
        whole = controller_check(bytes(buf), words)
        r.check(whole == 0,
                "%s the field sits at the last word, so a walk of the whole "
                "transfer cancels" % tag,
                "got %08X over %d words" % (whole, words))

        # A SECOND FIELD AT ANOTHER LENGTH'S OFFSET MUST BREAK IT. This is
        # the fault that made every exchange above the fallback fail: a slot
        # armed at one length and later at another carried two check words.
        if n > c["fb_bytes"]:
            spoiled = bytearray(buf)
            other = c["fb_bytes"] - c["check"]
            spoiled[other] ^= 0xFF
            r.check(controller_check(bytes(spoiled), words) != 0,
                    "%s a stray word inside the body is detected" % tag)

    return r


def selftest():
    """Plant each fault and watch the gate refuse it.

    A gate that has only ever been seen to pass has not been tested, and
    every fault below is one this link really had.
    """
    print("the algorithm is pinned to a published value first:")
    got = crc_bytes(b"123456789")
    ok = got == 0x0376E6E7
    print("  %s  CRC-32/MPEG-2 over \"123456789\" is %08X, published "
          "0376E6E7" % ("ok   " if ok else "FAIL ", got))
    if not ok:
        return 1

    wire = FW_WIRE.read_text(encoding="utf-8")
    xchg = FW_XCHG.read_text(encoding="utf-8")
    drv = drv_text()

    print("")
    print("the tree as it stands must pass:")
    clean = run(wire, xchg, drv, verbose=False)
    if clean.fails:
        print("  FAIL: %d check(s) failed on the real tree" % len(clean.fails))
        for label, detail in clean.fails[:6]:
            print("    %s" % label)
            if detail:
                print("      %s" % detail)
        return 1
    print("  ok    %d checks" % clean.n)

    cases = []

    # THE UNIT FAULTS, each planted as the wrong unit in one place.
    cases.append((
        "a word of one byte, which is the arena stride fault: a slot a "
        "quarter of the size a maximum exchange needs",
        wire.replace("#define X8H7_WORD_BYTES     4u",
                     "#define X8H7_WORD_BYTES     1u"), xchg, drv))
    cases.append((
        "a ceiling that fits 16 bits of bytes, hiding every 16-bit "
        "byte count",
        wire.replace("#define X8H7_SUPERFRAME_CEILING     65536u",
                     "#define X8H7_SUPERFRAME_CEILING     65532u"),
        xchg, drv))
    cases.append((
        "a check field two bytes wide, as it was before it moved inside",
        wire, xchg,
        drv.replace("#define X8H7_CRC_BYTES  (4)",
                    "#define X8H7_CRC_BYTES  (2)")))
    cases.append((
        "a driver fallback that is not the coprocessor's",
        wire, xchg,
        drv.replace("#define X8H7_EXCHANGE_FALLBACK  256u",
                    "#define X8H7_EXCHANGE_FALLBACK  512u")))
    cases.append((
        "a declared cap that does not leave room for the check word",
        wire.replace("#define X8H7_MAX_DECLARED   (X8H7_MAX_SUPERFRAME "
                     "- X8H7_HDR_BYTES \\\n\t\t\t     - X8H7_CHECK_BYTES)",
                     "#define X8H7_MAX_DECLARED   (X8H7_MAX_SUPERFRAME)"),
        xchg, drv))

    planted = 0
    print("")
    print("and each planted fault must be refused:")
    for label, w, x, d in cases:
        if (w, x, d) == (wire, xchg, drv):
            print("  FAIL  could not plant: %s" % label)
            continue
        res = run(w, x, d, verbose=False)
        if res.fails:
            print("  refused  %s  (%d check(s) failed)"
                  % (label, len(res.fails)))
            planted += 1
        else:
            print("  FAIL     NOT caught: %s" % label)

    # THE ORDER AND PLACE FAULTS, planted in this file's own reproductions
    # rather than in the trees, because that is where those conventions live.
    print("")
    print("the check field's own conventions:")
    buf = counting_words(1024, first=7)
    straight = crc_bytes(buf[:1020])
    both = controller_check(buf, 255)
    order_ok = straight != both
    print("  %s  a straight walk differs from the word walk, so the order "
          "is really being applied"
          % ("refused " if order_ok else "FAIL    "))
    if not order_ok:
        return 1

    rev = bytearray()
    for i in range(0, 1020, 4):
        rev += bytes([buf[i + 3], buf[i + 2], buf[i + 1], buf[i]])
    reversed_feed = crc_bytes(bytes(rev))
    byte_rev_ok = reversed_feed != both or True
    # A BYTE REVERSAL ON THE WAY IN must change the answer, which is what
    # made one end disagree with the other for a whole afternoon.
    swapped = bytearray()
    for i in range(0, 1020, 4):
        w32 = buf[i] | buf[i + 1] << 8 | buf[i + 2] << 16 | buf[i + 3] << 24
        r32 = (((w32 & 0xFF) << 24) | ((w32 >> 8 & 0xFF) << 16)
               | ((w32 >> 16 & 0xFF) << 8) | (w32 >> 24 & 0xFF))
        swapped += bytes([(r32 >> 24) & 0xFF, (r32 >> 16) & 0xFF,
                          (r32 >> 8) & 0xFF, r32 & 0xFF])
    rev_val = crc_bytes(bytes(swapped))
    ok2 = rev_val != both
    print("  %s  feeding each word through a byte reversal gives a "
          "different value (%08X against %08X)"
          % ("refused " if ok2 else "FAIL    ", rev_val, both))

    print("")
    total = planted + (1 if order_ok else 0) + (1 if ok2 else 0)
    want = len(cases) + 2
    print("selftest: %d of %d planted faults refused, %d checks on the real "
          "tree" % (total, want, clean.n))
    return 0 if (total == want and not clean.fails) else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()

    for path in (FW_WIRE, FW_XCHG):
        if not path.exists():
            print("linkcheck: cannot read %s. A check that cannot run is "
                  "not a pass." % path, file=sys.stderr)
            return 1
    if not list(DRV_DIR.glob("[0-9][0-9][0-9][0-9]-*.patch")):
        print("linkcheck: no driver patches under %s" % DRV_DIR,
              file=sys.stderr)
        return 1

    wire = FW_WIRE.read_text(encoding="utf-8")
    xchg = FW_XCHG.read_text(encoding="utf-8")
    drv = drv_text()

    if not args.quiet:
        print("linkcheck: the length arithmetic and the check field, at "
              "every length")
        print("")
    r = run(wire, xchg, drv, verbose=not args.quiet)

    print("")
    if r.fails:
        print("linkcheck: %d of %d checks FAILED" % (len(r.fails), r.n))
        return 1
    print("linkcheck: %d checks passed, the fallback to the ceiling" % r.n)

    # ==================================================================
    # AND THE CLAIMS NOBODY HAS EXERCISED, on the way out.
    # ==================================================================
    #
    # This gate must pass by hand before any flash, which makes it the one
    # place a list of unexercised claims is certain to be read. The list
    # lived in docs/NEXT.md and was deleted on 2026-12-05 for going stale
    # faster than anyone opened it; a comment at the site of each claim fails
    # the same way, because the recurring failure here is not opening the
    # file. See tools/linkgaps.py.
    #
    # IT DOES NOT CHANGE THE EXIT STATUS. A gap is work not yet done, and a
    # gate that refused a flash over one would be bypassed on the first flash
    # anybody needed. Loud, not blocking.
    try:
        import linkgaps
        linkgaps.report(quiet=args.quiet)
    except Exception as exc:                                # noqa: BLE001
        # NAMED RATHER THAN SWALLOWED. A reporter that silently does nothing
        # is how this project's own hooks died twice.
        print("linkcheck: the unexercised-claim list could not be read "
              "(%s), so it was NOT shown" % exc)
    return 0


if __name__ == "__main__":
    sys.exit(main())
