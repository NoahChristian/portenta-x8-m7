#!/usr/bin/env python3
"""Verify the return-path counting pattern, and say how much was lost.

SPDX-License-Identifier: MIT

    python tools/linkfill.py --host H
    python tools/linkfill.py --host H --fill 240 --seconds 5
    python tools/linkfill.py --selftest

==========================================================================
THE GENERATOR HAS EXISTED SINCE THE VERB TABLE WAS WRITTEN AND HAS NEVER
HAD A READER.
==========================================================================

`V_TXFILL` in m7/src/main.c adds a counting byte pattern to the outgoing
payload, and the comment beside `g_fill_next` states its whole purpose: the
counter "is NOT reset between exchanges - that continuity is the whole point,
because it is what makes a duplicate or a gap visible at the far end." The
verb is reachable from tools/x8link.py, so the pattern has been producing a
detectable signal for as long as the firmware has run.

Nothing was detecting it. Before this file, `txfill` appeared in the host
tools only as a verb name to send and as the suggested exercise for one entry
in tools/linkgaps.py. An instrument with no reader measures nothing, and
docs/retransmission.md went as far as recommending that a gap counter be
ADDED - one layer below the one that already had it - because the frame header
has no sequence field and that was the only layer anybody had opened.

==========================================================================
WHAT THE PATTERN CAN AND CANNOT TELL YOU, BECAUSE IT IS EIGHT BITS WIDE.
==========================================================================

The counter is a single byte. A gap of N bytes shows as the next byte being
N further on than expected, which is N MODULO 256 - so a gap of 256 and a gap
of 0 are the same reading, and the region of one lost ceiling exchange,
65528 bytes, reads as a jump of 248.

THEREFORE TWO MEASUREMENTS, NOT ONE, and they answer different questions:

  - THE PATTERN locates loss and counts the EVENTS. Every discontinuity is
    one event, at a known offset in the stream, and the direction tells a
    gap from a duplicate.
  - `fill_total` SIZES it. The verb reports the generator's own cumulative
    byte count, read at both ends of the window, so the exact number of bytes
    produced is known and the exact number lost is produced less received.

Reporting only the jump sizes would understate every loss larger than 255
bytes, which is every loss worth having this tool for.

==========================================================================
`fill_total` IS SIXTY-FOUR BITS WIDE AND IS PRINTED AS THIRTY-TWO.
==========================================================================

`g_fill_total` is a `uint64_t`, and `verb_txfill` prints it with `%u` through
an `unsigned` cast, so the reported figure wraps at 4294967296. At the ceiling
length and 480 MHz that is reached in well under a minute of filled
exchanges.

The difference is therefore taken MODULO 2^32, which is correct for any window
that moves less than four gigabytes and is the only arithmetic available from
outside. A window that moves more than that cannot be measured this way at
all, and this tool refuses to guess: `--seconds` is bounded and the byte cap
is reported beside the result so a run that approached the wrap is visible.

Widening the format specifier is a firmware change and is not made here.
"""
import argparse
import os
import pathlib
import sys

HERE = pathlib.Path(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, str(HERE))

import linkframe as lf                                  # noqa: E402

# The verb, and the two frame types it travels in. Mirrored from
# tools/x8link.py rather than imported, because importing that module pulls
# in a transport this tool does not use; tools/linkpair.py is where
# cross-tree constants are reconciled.
V_TXFILL = 0x17
T_REQUEST = 0x83
T_REPLY = 0x04

# A capture longer than this cannot be reconciled against a 32-bit byte
# total at the fastest rung, for the reason in the module docstring.
MAX_SECONDS = 30.0


def frame_span(buf, i):
    """How many bytes the frame starting at `buf[i]` CLAIMS, without checking
    whether it is valid.

    Returns the span, or 0 for a header that cannot belong to a frame, or
    None when the header itself is not yet complete in the buffer.

    THE THREE ANSWERS HAVE TO BE DISTINGUISHABLE, which the first version of
    this did not manage: it folded "cut by the window" into "not a frame" and
    returned None for both. The scanner then treated the last, half-captured
    frame of every run as a discontinuity, so a clean link reported exactly
    one loss every time. A reader who saw that constant would learn to
    discount what this tool reports, and would discount a real loss with it.
    """
    n = len(buf)
    if i + 4 > n:
        return None
    if buf[i + 3] == lf.LEN_ESCAPE:
        if i + 6 > n:
            return None
        paylen = buf[i + 4] | (buf[i + 5] << 8)
        head_len = 4
    else:
        paylen = buf[i + 3]
        head_len = 2
    if paylen > lf.MAX_PAYLOAD:
        return 0
    return 2 + head_len + paylen + 2


def try_frame(buf, i):
    """If a COMPLETE, VALID frame starts at `buf[i]`, return
    (size, frame_type, payload). Otherwise None.
    """
    n = len(buf)
    if i + 2 > n or buf[i] != lf.SYNC0 or buf[i + 1] != lf.SYNC1:
        return None
    size = frame_span(buf, i)
    if not size or i + size > n:
        return None
    head_len = 4 if buf[i + 3] == lf.LEN_ESCAPE else 2
    paylen = size - 4 - head_len
    head = buf[i + 2:i + 2 + head_len]
    payload = buf[i + 2 + head_len:i + 2 + head_len + paylen]
    want = lf.crc16(bytes(head) + bytes(payload))
    lo = buf[i + size - 2]
    hi = buf[i + size - 1]
    if (lo | (hi << 8)) != want:
        return None
    return (size, buf[i + 2], bytes(payload))


def scan(buf):
    """Walk a captured stream, separating the counting pattern from frames.

    Returns a dict:
        counted  - pattern bytes accepted
        gaps     - [(offset, jump)] where jump is (seen - expected) & 0xFF
        frames   - [(offset, frame_type, payload)]
        tail     - bytes at the end that could not be classified
        synced   - offset of the first pattern byte, or None

    ==================================================================
    A PREAMBLE IS TESTED BEFORE CONTINUITY, AND THE ORDER IS THE WHOLE
    CORRECTNESS OF THIS FUNCTION.
    ==================================================================

    The pattern runs over every byte value, so one byte in 256 of it IS 0xA5.
    If continuity were tested first, a real frame whose first byte happened to
    equal the expected counter value would be consumed as a pattern byte and
    the scanner would walk into the frame body - desynchronizing, and then
    reporting a gap for every byte of a frame that was never lost.

    Testing the preamble first cannot make the opposite mistake, because a
    candidate must be a full frame with a valid check field to be skipped. Two
    consecutive pattern bytes reading 0xA5, 0x5A is impossible inside a
    continuous run - 0xA5 is followed by 0xA6 - so the only place a false
    frame could be found is at a discontinuity, where the bytes would also
    have to pass a sixteen-bit check over a plausible length.
    """
    counted = 0
    gaps = []
    frames = []
    expect = None
    synced = None
    i = 0
    n = len(buf)
    while i < n:
        if buf[i] == lf.SYNC0 and i + 1 < n and buf[i + 1] == lf.SYNC1:
            # A FRAME THE WINDOW CUT ENDS THE SCAN, and is reported as an
            # unclassified tail. Deciding this from the frame's own claimed
            # span - rather than from a fixed overhead - is what keeps the
            # last frame of a clean run from reading as a loss.
            span = frame_span(buf, i)
            if span is None or (span and i + span > n):
                break
            got = try_frame(buf, i)
            if got is not None:
                size, ftype, payload = got
                frames.append((i, ftype, payload))
                i += size
                continue
        b = buf[i]
        if expect is None:
            synced = i
            counted += 1
            expect = (b + 1) & 0xFF
            i += 1
            continue
        if b == expect:
            counted += 1
            expect = (b + 1) & 0xFF
            i += 1
            continue
        gaps.append((i, (b - expect) & 0xFF))
        counted += 1
        expect = (b + 1) & 0xFF
        i += 1
    return {"counted": counted, "gaps": gaps, "frames": frames,
            "tail": n - i, "synced": synced}


def fill_totals(frames):
    """Pull every `fill_total` out of the txfill replies in a capture.

    Returns the list in the order the replies appeared. A reply is matched on
    its VERB rather than on its position, because an unsolicited status
    package can sit between the two and keying on order would then read a
    total out of a frame that has none.
    """
    out = []
    for _off, ftype, payload in frames:
        if ftype != T_REPLY or len(payload) < 3:
            continue
        if payload[0] != V_TXFILL:
            continue
        text = payload[3:].decode("utf-8", "replace")
        for line in text.splitlines():
            parts = line.split()
            if len(parts) == 2 and parts[0] == "fill_total":
                try:
                    out.append(int(parts[1]))
                except ValueError:
                    pass
    return out


def produced(before, after):
    """Bytes the generator emitted between two readings of `fill_total`.

    MODULO 2^32 BECAUSE THE VERB PRINTS A 64-BIT COUNTER AS 32 BITS. See the
    module docstring; this is correct for any window moving less than four
    gigabytes and there is no way to detect a second wrap from outside.
    """
    return (after - before) & 0xFFFFFFFF


def verdict(prod, counted):
    """(lost, note). `lost` is None when the two cannot be reconciled."""
    if prod is None:
        return (None, "the two fill_total readings were not both present, "
                      "so nothing sizes the loss")
    lost = prod - counted
    if lost < 0:
        # MORE RECEIVED THAN PRODUCED IS NOT A NEGATIVE LOSS. It means the
        # capture held pattern bytes from before the first reading - a drain
        # that did not finish - and the honest report is that the window is
        # not bounded, rather than a loss figure with a minus sign.
        return (None, "received %d pattern bytes against %d produced, so the "
                      "capture is not bounded by the two readings and no loss "
                      "figure follows from it" % (counted, prod))
    return (lost, "")


def selftest():
    checks = []

    def check(cond, what):
        checks.append((what, cond))

    def pattern(start, n):
        return bytes([(start + k) & 0xFF for k in range(n)])

    # ---------------------------------------------------------------- clean
    r = scan(pattern(0, 1000))
    check(r["counted"] == 1000, "a clean run counts every byte")
    check(r["gaps"] == [], "and finds no gap in it")
    check(r["frames"] == [], "and no frame")
    check(r["synced"] == 0, "and synchronizes on the first byte")

    r = scan(pattern(200, 600))
    check(r["gaps"] == [],
          "a clean run that wraps through 255 is still clean")

    # ------------------------------------------------------------------ gap
    s = pattern(0, 100) + pattern(130, 100)
    r = scan(s)
    check(len(r["gaps"]) == 1, "one dropped stretch is one gap")
    check(r["gaps"][0] == (100, 30), "reported at its offset, ahead by 30")
    check(r["counted"] == 200, "and every byte present is still counted")

    # A LOSS LARGER THAN THE COUNTER IS WHY fill_total EXISTS.
    s = pattern(0, 100) + pattern(100 + 256, 100)
    r = scan(s)
    check(r["gaps"] == [],
          "a gap of exactly 256 bytes is INVISIBLE to the pattern")
    s = pattern(0, 100) + pattern(100 + 65528, 100)
    r = scan(s)
    check(len(r["gaps"]) == 1 and r["gaps"][0][1] == 248,
          "and a lost ceiling exchange reads as 248, not 65528")

    # ------------------------------------------------------------ duplicate
    s = pattern(0, 100) + pattern(90, 100)
    r = scan(s)
    check(len(r["gaps"]) == 1, "a repeated stretch is one discontinuity")
    check(r["gaps"][0][1] == ((90 - 100) & 0xFF),
          "and reads as a step backwards")
    check(r["gaps"][0][1] > 128,
          "which is how a duplicate is told from a gap")

    # --------------------------------------------------------------- frames
    frame = lf.encode(T_REPLY, bytes([V_TXFILL, 0x01, 0x00])
                      + b"fill_total 4096\n")
    s = pattern(0, 50) + frame + pattern(50, 50)
    r = scan(s)
    check(r["gaps"] == [],
          "a frame between two pattern bytes is not a gap")
    check(len(r["frames"]) == 1, "the frame is extracted")
    check(r["counted"] == 100, "and contributes nothing to the byte count")
    check(fill_totals(r["frames"]) == [4096],
          "and its fill_total is read out of it")

    # ==============================================================
    # THE CASE THE PREAMBLE-FIRST ORDER EXISTS FOR.
    # ==============================================================
    #
    # A frame starting exactly where the counter expected 0xA5. Continuity
    # first would eat the 0xA5 as a pattern byte and desynchronize into the
    # frame body. This check fails on any scanner that tests continuity
    # before the preamble.
    s = pattern(0xA5 - 10 & 0xFF, 10) + frame + pattern(0xA5, 40)
    r = scan(s)
    check(r["gaps"] == [],
          "a frame beginning on the byte the counter expected is still a "
          "frame")
    check(len(r["frames"]) == 1, "and is extracted whole")

    # A pattern byte of 0xA5 inside a clean run must NOT be mistaken for a
    # preamble, which is what the second byte test protects.
    r = scan(pattern(0xA0, 32))
    check(r["gaps"] == [] and r["frames"] == [],
          "0xA5 inside a continuous run is a pattern byte")

    # ----------------------------------------------------------- truncation
    cut = pattern(0, 50) + frame[:len(frame) - 3]
    r = scan(cut)
    check(r["gaps"] == [],
          "a frame the window cut in half is not reported as a loss")
    check(r["tail"] > 0, "it is reported as an unclassified tail")
    check(r["counted"] == 50, "and none of its bytes are counted as pattern")

    # ------------------------------------------------------------ the sizes
    check(produced(10, 110) == 100, "a plain total difference is the bytes")
    check(produced(0xFFFFFF00, 0x00000064) == 0x164,
          "and a difference across the 32-bit wrap is still the bytes")

    lost, note = verdict(1000, 1000)
    check(lost == 0 and note == "", "produced equal to received is no loss")
    lost, _ = verdict(66528, 1000)
    check(lost == 65528, "and the shortfall is the loss, at full width")
    lost, note = verdict(None, 10)
    check(lost is None and "nothing sizes" in note,
          "one missing reading refuses to report a loss")
    # THE CHECK THAT REFUSES A FIGURE RATHER THAN PRINTING A NEGATIVE ONE.
    lost, note = verdict(10, 1000)
    check(lost is None and "not bounded" in note,
          "receiving more than was produced refuses to report a loss")

    # ------------------------------------------------- replies among others
    other = lf.encode(0x11, b"some package")
    r = scan(pattern(0, 10) + other + frame + pattern(10, 10))
    check(len(r["frames"]) == 2, "two frames are both extracted")
    check(fill_totals(r["frames"]) == [4096],
          "and only the txfill reply yields a total")

    bad = 0
    for what, ok in checks:
        if not ok:
            print("  FAILED    %s" % what)
            bad += 1
        else:
            print("  ok        %s" % what)
    print("")
    print("selftest: %d of %d checks passed" % (len(checks) - bad,
                                                len(checks)))
    return 1 if bad else 0


def report(res, prod, seconds):
    print("=== the return-path counting pattern")
    print("    captured bytes, total: %d" % (res["counted"]
                                             + sum(len(p) + 6 for _o, _t, p
                                                   in res["frames"])))
    print("    pattern bytes received: %d" % res["counted"])
    print("    frames skipped:         %d" % len(res["frames"]))
    if res["tail"]:
        print("    unclassified tail:      %d bytes, a frame the window cut"
              % res["tail"])
    print("")

    lost, note = verdict(prod, res["counted"])
    if prod is not None:
        print("    generator produced:     %d bytes" % prod)
    if lost is None:
        print("    LOSS NOT MEASURED: %s" % note)
    else:
        pct = (100.0 * lost / prod) if prod else 0.0
        print("    bytes lost:             %d  (%.4f%%)" % (lost, pct))

    print("")
    if not res["gaps"]:
        print("    no discontinuity in the pattern")
    else:
        print("    discontinuities: %d" % len(res["gaps"]))
        for off, jump in res["gaps"][:20]:
            if jump > 128:
                print("      offset %-10d BACKWARD by %d - a duplicate"
                      % (off, 256 - jump))
            else:
                print("      offset %-10d ahead by %d (modulo 256)"
                      % (off, jump))
        if len(res["gaps"]) > 20:
            print("      ... and %d more" % (len(res["gaps"]) - 20))

    print("")
    if lost is None:
        return 1
    if lost == 0 and not res["gaps"]:
        print("linkfill: PASS. %d bytes crossed in %.1f s with the pattern "
              "unbroken." % (res["counted"], seconds))
        return 0
    # ONE SIDE WITHOUT THE OTHER IS A RESULT WORTH NAMING, not a pass and not
    # a plain failure: a loss under 256 bytes CAN show as both, and a loss of
    # exactly 256 shows only in the byte count.
    if lost and not res["gaps"]:
        print("linkfill: LOSS WITH NO DISCONTINUITY. %d bytes are missing "
              "and the pattern never broke, which is what a loss that is a "
              "multiple of 256 bytes looks like." % lost)
        return 1
    if res["gaps"] and not lost:
        print("linkfill: DISCONTINUITY WITH NO LOSS. %d breaks and the byte "
              "counts agree, so bytes were reordered or repeated rather than "
              "dropped." % len(res["gaps"]))
        return 1
    print("linkfill: LOSS. %d bytes missing across %d discontinuities."
          % (lost, len(res["gaps"])))
    return 1


def main():
    ap = argparse.ArgumentParser(
        description="Verify the coprocessor's return-path counting pattern "
                    "and report what the link lost, located by the pattern "
                    "and sized by the generator's own byte total.")
    ap.add_argument("--host")
    ap.add_argument("--fill", type=int, default=240,
                    help="payload bytes of pattern per exchange. Must fit "
                         "the region of the length in force, or the verb "
                         "refuses it")
    ap.add_argument("--seconds", type=float, default=5.0,
                    help="capture window, bounded at %.0f" % MAX_SECONDS)
    ap.add_argument("--cap", type=int, default=4 * 1024 * 1024,
                    help="stop capturing after this many bytes")
    ap.add_argument("--settle", type=float, default=1.0,
                    help="seconds spent draining what was already queued")
    ap.add_argument("--ladder",
                    help="comma-separated exchange lengths to walk, moving "
                         "both ends to each in turn and measuring the "
                         "pattern at it. The link is returned to the "
                         "fallback afterwards")
    ap.add_argument("--park-hz", type=int, default=12500000,
                    help="link clock held while the length is moved")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.host:
        print("linkfill: --host is required (or --selftest).",
              file=sys.stderr)
        return 2
    if args.seconds <= 0.0 or args.seconds > MAX_SECONDS:
        print("linkfill: --seconds must be above 0 and at most %.0f, because "
              "a longer window cannot be reconciled against a 32-bit byte "
              "total at the fastest rung." % MAX_SECONDS, file=sys.stderr)
        return 2
    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("linkfill: set X8_PASSWORD. The byte pipe is root-owned.",
              file=sys.stderr)
        return 2

    import m7load
    board = m7load.Board(args.host, pw)
    try:
        if args.ladder:
            return ladder(board, args, pw)
        res, prod, meta, why = capture(board, args.fill, args.seconds,
                                       args.cap, args.settle)
        if why:
            print("linkfill: %s" % why)
            return 1
        if meta.get("drained"):
            print("    drained %d stale bytes before arming"
                  % meta["drained"])
        return report(res, prod, args.seconds)
    finally:
        board.close()


def capture(board, fill, seconds, cap, settle):
    """Arm, capture and disarm on one descriptor.

    Returns (scan_result, produced_bytes_or_None, meta, reason_or_None).
    """
    arm = lf.encode(T_REQUEST, bytes([V_TXFILL, 0x11])
                    + str(fill).encode("ascii"))
    disarm = lf.encode(T_REQUEST, bytes([V_TXFILL, 0x12]) + b"0")
    local = HERE / "linkfill_board.py"
    remote = "/tmp/x8h7-linkfill.py"
    board.put(local.read_bytes(), remote, 0o755)
    out, _rc = board.sudo(
        "python3 %s %s %s %.2f %d %.2f"
        % (remote, arm.hex(), disarm.hex(), seconds, cap, settle),
        timeout=int(seconds) + 120)

    hexparts = []
    meta = {}
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("hex "):
            hexparts.append(line[4:])
        else:
            bits = line.split()
            if len(bits) == 2 and bits[0] in ("drained", "body", "tail",
                                              "bytes"):
                try:
                    meta[bits[0]] = int(bits[1])
                except ValueError:
                    pass
    if not hexparts:
        tailtext = " / ".join(out.strip().splitlines()[-4:])
        return (None, None, meta,
                "the capture produced no bytes: %s" % tailtext)
    try:
        blob = bytes.fromhex("".join(hexparts))
    except ValueError:
        return (None, None, meta,
                "the capture did not decode as hexadecimal")

    res = scan(blob)
    totals = fill_totals(res["frames"])
    prod = produced(totals[0], totals[-1]) if len(totals) >= 2 else None
    return (res, prod, meta, None)


LADDER_HEADER = ("  length    fill   received      lost  breaks  reverts  "
                 "bad_rx     udr")


def ladder(board, args, pw):
    """Walk the length ladder, measuring the pattern at every rung AND the
    check errors each length CHANGE costs.

    ==================================================================
    THE COUNTERS BRACKET THE CAPTURE, NOT THE ESTABLISH, AND THE FIRST
    VERSION OF THIS BRACKETED THE WRONG ONE.
    ==================================================================

    It read `check_errors` before and after `establish` and printed the
    difference under a heading about the length change. That column read ZERO
    at all nine rungs, and zero was true: moving both ends is clean. The cost
    is not there. It appears once the generator is ARMED, which is after the
    window that column covered - so the table reported a clean change beside
    a loss it had no column for, and invited the reader to conclude the loss
    had no cause.

    Measured 2026-12-05 at a 480 MHz core: establishing 65536 bytes cost 0
    check errors, and the two-second capture that followed cost 2040 of them,
    336 transmit underruns and one revert to the fallback.

    So every counter here is a delta across the CAPTURE. The establish is
    checked separately and only for whether it worked, which is what
    `establish` already returns.

    WHAT THIS STILL CANNOT MEASURE. The exact byte count destroyed by a
    length change, which would need the generator running THROUGH the change.
    The establish waits for a reply it recognizes by the pipe going quiet, and
    a running generator fills every exchange and prevents that - so arming it
    through the change would break the thing being measured.
    """
    import linktable
    import linkcell
    import x8link

    client = x8link.Client(x8link.RelayOverSsh(args.host, pw))
    with open(linktable.BOARD_SCRIPT, "rb") as fh:
        board.put(fh.read(), linktable.REMOTE, 0o755)

    def wire_now():
        text = linkcell.read_verb(client, x8link, x8link.V_WIRE, board,
                                  linktable) or ""
        return linkcell.parse_fields(text)

    def delta(before, after, name):
        if not before or not after:
            return None
        if name not in before or name not in after:
            return None
        return after[name] - before[name]

    sizes = [int(s) for s in args.ladder.split(",") if s.strip()]
    print("=== the counting pattern along the length ladder")
    print("    %d rungs, %.1f s a rung" % (len(sizes), args.seconds))
    print("")
    print(LADDER_HEADER)

    rows = []
    establish_cost = []
    for size in sizes:
        # THE REGION BOUNDS THE FILL, and the verb refuses a figure above it
        # rather than clamping - so it is taken from the length being moved
        # to, not from the one in force when the option was parsed.
        fill = min(args.fill, size - 8)
        pre = wire_now()
        why = linktable.establish(board, client, x8link, size,
                                  args.park_hz, verbose=False)
        if why is not None:
            print("%8d %7s   SKIPPED: %s" % (size, "-", why))
            rows.append((size, None, None, None, None, None, None))
            continue
        armed = wire_now()
        establish_cost.append(delta(pre, armed, "check_errors"))
        in_force = armed.get("exchange_bytes")
        if in_force is not None and in_force != size:
            print("%8d %7s   SKIPPED: both ends read %d after being set to %d"
                  % (size, "-", in_force, size))
            rows.append((size, None, None, None, None, None, None))
            continue

        res, prod, _meta, failed = capture(board, fill, args.seconds,
                                           args.cap, args.settle)
        post = wire_now()
        rev = delta(armed, post, "size_reverts")
        bad = delta(armed, post, "check_errors")
        udr = delta(armed, post, "spi_udr")
        if failed:
            print("%8d %7d   SKIPPED: %s" % (size, fill, failed))
            rows.append((size, fill, None, None, rev, bad, udr))
            continue
        lost, _note = verdict(prod, res["counted"])

        def num(v):
            return "?" if v is None else "%d" % v

        print("%8d %7d %10d %9s %7d %8s %7s %7s"
              % (size, fill, res["counted"], num(lost), len(res["gaps"]),
                 num(rev), num(bad), num(udr)))
        rows.append((size, fill, res["counted"], lost, rev, bad, udr))

    linktable.establish(board, client, x8link, linktable.END_AT,
                        args.park_hz, verbose=False)
    print("")
    ran = [r for r in rows if r[2] is not None]
    if not ran:
        print("linkfill: no rung carried the pattern, so the ladder measured "
              "nothing.")
        return 1
    tot_recv = sum(r[2] for r in ran)
    tot_lost = sum(r[3] for r in ran if r[3] is not None)
    print("    %d of %d rungs carried the pattern, %d bytes received, "
          "%d lost" % (len(ran), len(rows), tot_recv, tot_lost))

    seen = [c for c in establish_cost if c is not None]
    if seen:
        print("    moving both ends cost %d check errors across %d changes"
              % (sum(seen), len(seen)))
    reverted = [r for r in rows if r[4]]
    if reverted:
        # ==========================================================
        # A REVERT MAKES THE ROW'S LENGTH A FICTION, and the loss
        # beside it belongs to the fallback rather than to the
        # length in the first column.
        # ==========================================================
        print("    %d rung(s) REVERTED TO THE FALLBACK DURING THE CAPTURE: %s"
              % (len(reverted), ", ".join(str(r[0]) for r in reverted)))
        print("      so the bytes counted at those rungs crossed at 256, not "
              "at the length named, and the loss is the revert's cost rather "
              "than that length's")
    if tot_lost == 0:
        print("")
        print("linkfill: PASS. Every rung that established carried the "
              "pattern with no byte unaccounted for.")
        return 0
    print("")
    print("linkfill: LOSS on the ladder, %d bytes." % tot_lost)
    return 1


if __name__ == "__main__":
    sys.exit(main())
