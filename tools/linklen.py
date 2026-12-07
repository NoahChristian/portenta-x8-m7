#!/usr/bin/env python3
"""Prove the link carries every exchange length, not only the fallback.

SPDX-License-Identifier: MIT

    python tools/linklen.py --host H
    python tools/linklen.py --host H --sizes 256,1024,65536
    python tools/linklen.py --selftest

WHY THIS IS A GATE AND NOT A COLUMN IN THE SWEEP.

On 2026-12-04 the length negotiation stopped working: the coprocessor's
mismatch detector had been compiled out, and repairing it made each end
retreat to the fallback before the other could follow. Every length above 256
bytes then refused to establish. The sweep tool handled that correctly - it
printed SKIPPED for eight of nine lengths and measured the ninth - and four
core-clock rungs were recorded that way. Each of those tables is six points at
one length, and every one of them reads like a rung measurement, because the
only thing distinguishing it from one is the number of rows.

That is what this refuses. A performance figure taken on an image whose length
axis does not work is a figure about the fallback, and
docs/measured/sweeps/coreclock-60mhz.md is the record of what the same board
did across five lengths on 2026-12-01, so the capability is not hypothetical.

WHAT IT CHECKS, PER LENGTH:

  - the length ESTABLISHES: both ends read it back, which is the step that
    fails today;
  - traffic FLOWS at it: a nonzero transfer count, because a length that
    establishes and carries nothing has proven the command path and not the
    link;
  - the check field is CLEAN: zero bad out of a nonzero checked count. A
    checked count of zero would pass a comparison against zero errors while
    proving nothing was examined.

WHY A FAST CORE CLOCK, AND WHY IT REFUSES A SLOW ONE.

The length axis is a property of the code; the rungs measure what the silicon
will carry at a given clock. Measured 2026-12-04 at the fallback: 24 MHz runs
the coprocessor to 99.9% busy at a 10 MHz bus, and 16 MHz fails 92% to 98% of
its checks at every bus clock. Running this gate there would fail for the
rung's reason and be read as the length axis being broken, so it refuses below
--min-mhz and says which it is.

HOW THE PASS IS CARRIED TO THE SWEEP, and why it is keyed on the version.

Every rung in a core-clock series is a separate build with its own digest, so
keying the attestation on the digest would demand this gate at every rung -
including the rungs where it must refuse. The firmware version names the code,
which is what the length axis belongs to, so the attestation is keyed there.
The digest of the build that actually passed is recorded beside it, and a
sweep whose image has the attested version but a different digest is told so
rather than being silently covered by it.

THE DIGEST IS RECORDED AS ITS LAST SIXTEEN HEX, in `image_sha_tail`, the
same width and the same end as `sweep_log.csv` - one definition,
`linktable.SHA_TAIL`. Until 2026-12-07 this file carried all sixty-four in
a column named `image_sha256`, because the sweep log's change on 2026-12-06
was made in linktable alone. The rows written before then were cut to their
tails in place, so an old row still matches the image it recorded.
"""
import argparse
import datetime
import os
import pathlib
import sys

HERE = pathlib.Path(os.path.dirname(os.path.abspath(__file__)))
REPO = HERE.parent
sys.path.insert(0, str(HERE))

# The file the sweep reads. Appended, never rewritten: a gate result is
# evidence about one image at one time, and the history of which versions have
# carried the length axis is worth more than the latest line.
ATTEST = REPO / "docs" / "measured" / "length_gate.csv"
ATTEST_COLUMNS = ("stamp", "fw", "image_sha_tail", "core_mhz",
                  "clock_req_hz", "lengths", "result")


def sha_tail(digest):
    """The part of a digest this file records; empty stays empty.

    Imported inside the function for the reason `required_sizes()` gives.
    A digest already cut to its tail comes back unchanged, so a caller may
    pass either the whole digest or a recorded tail.
    """
    import linktable
    return digest[-linktable.SHA_TAIL:] if digest else ""

# Below this the gate refuses rather than runs. 64 MHz is the slowest rung
# measured to carry the fallback at every bus clock with no check error.
MIN_MHZ = 64

# One clock, because this gate moves the length axis and holds everything
# else still. 12.5 MHz is what both trees agree the link boots at, which
# tools/linkpair.py checks across the two trees.
GATE_HZ = 12500000

# Long enough that a length which establishes and then stalls is caught by
# the transfer count rather than by the window being too short to notice.
GATE_SECONDS = 0.4


def attest_rows(path=ATTEST):
    """Every recorded gate result, oldest first, as dictionaries."""
    rows = []
    try:
        with open(path, encoding="utf-8") as fh:
            lines = [line.rstrip("\n") for line in fh]
    except OSError:
        return rows
    if not lines:
        return rows
    header = lines[0].split(",")
    for line in lines[1:]:
        if not line.strip():
            continue
        parts = line.split(",")
        if len(parts) != len(header):
            continue
        rows.append(dict(zip(header, parts)))
    return rows


def row_lengths(row):
    """The lengths a recorded row actually covered, as a set of integers.

    Anything unparsable is dropped rather than guessed at, so a malformed row
    covers nothing and cannot attest to a length it does not name.
    """
    out = set()
    for part in (row.get("lengths") or "").split():
        try:
            out.add(int(part))
        except ValueError:
            continue
    return out


def required_sizes():
    """The ladder a pass has to cover before it attests to the length axis.

    Read from linktable rather than restated here, because the gate's whole
    job is to prove the axis the SWEEP is about to measure. Imported inside
    the function so this module stays importable when linktable is not
    needed.
    """
    import linktable
    sizes = set(linktable.SIZES_FINE)
    sizes.add(linktable.FALLBACK)
    return sizes


def attest_lookup(fw, digest, path=ATTEST, require=None):
    """What the gate record says about this image.

    Returns one of:

      ("passed", row)      this exact build passed over the whole ladder
      ("version", row)     this VERSION passed the whole ladder, another build
      ("failed", row)      this version has a recorded failure
      ("partial", row)     this version has only a pass over FEWER lengths
      ("absent", None)     nothing recorded

    A pass on another build of the same version is reported as its own answer
    rather than folded into "passed", because the operator is the one who
    knows whether the two builds differ in anything but a clock divider.

    ======================================================================
    COVERAGE IS CHECKED, AND IT WAS NOT BEFORE. THAT WAS A FALSE CLEAN.
    ======================================================================

    This selected the last row whose `result` was `pass` and never looked at
    which lengths that row covered. So a one-length run - `--sizes 65536`,
    which is the natural way to exercise a single transition repeatedly -
    recorded a pass that SHADOWED the nine-length pass, and
    `tools/linktable.py` then printed "the length axis was proven on this
    build" on the strength of one length. The sweep's refusal is only as good
    as this lookup, so a gate satisfied by a subset of what it gates lets a
    sweep of nine lengths be believed when one length was proven. A
    list-based check is evidence only about the entries it holds.

    Found 2026-12-05 while repeating the 65536-to-fallback transition to prove
    the wedge fix. It was avoided that day by running the full ladder eleven
    times instead of the single transition, which is the slow way round the
    defect rather than a fix for it.

    `require` is the set of lengths a pass must cover, defaulting to the
    sweep's own ladder. A reduced run is still recorded and still honest about
    what it ran; it just no longer speaks for lengths it never drove.
    """
    if not fw:
        return ("absent", None)
    if require is None:
        require = required_sizes()
    want = set(require)

    mine = [r for r in attest_rows(path) if r.get("fw") == fw]
    passes = [r for r in mine if r.get("result") == "pass"]
    covering = [r for r in passes if want <= row_lengths(r)]

    exact = [r for r in covering
             if digest and r.get("image_sha_tail") == sha_tail(digest)]
    if exact:
        return ("passed", exact[-1])
    if covering:
        return ("version", covering[-1])
    # A RECORDED FAILURE OUTRANKS A REDUCED PASS. Both refuse the sweep, and
    # naming the failure is what tells the operator the axis was tried and
    # did not hold rather than merely under-tested.
    fails = [r for r in mine if r.get("result") != "pass"]
    if fails:
        return ("failed", fails[-1])
    if passes:
        return ("partial", passes[-1])
    return ("absent", None)


def missing_lengths(row, require=None):
    """Which required lengths a row does not cover, ascending."""
    if require is None:
        require = required_sizes()
    return sorted(set(require) - row_lengths(row))


def record(fw, digest, core_mhz, hz, sizes, ok, path=ATTEST):
    """Append one line, writing the header when the file is new."""
    new = not os.path.exists(path)
    stamp = datetime.datetime.now().astimezone().strftime(
        "%Y-%m-%dT%H:%M:%S%z")
    row = (stamp, fw or "", sha_tail(digest), str(core_mhz), str(hz),
           " ".join(str(s) for s in sizes), "pass" if ok else "fail")
    with open(path, "a", encoding="utf-8", newline="\n") as fh:
        if new:
            fh.write(",".join(ATTEST_COLUMNS) + "\n")
        fh.write(",".join(row) + "\n")
    return row


def verdict(size, why, row):
    """Did this length pass, and what is the sentence for it.

    Separated from the board so it can be tested without hardware, which is
    what the selftest below exercises. `why` is None when the length
    established, or the sentence that says what stopped it; `row` is the
    parsed ROW line, or None when none came back.
    """
    if why is not None:
        return (False, "did not establish: %s" % why)
    if row is None:
        return (False, "established, but the board reported no row")
    if row.get("aborted"):
        return (False, "established, then aborted: %s" % row["aborted"])

    moved = int(row.get("transfers", 0) or 0)
    checked = int(row.get("crc_checked", 0) or 0)
    bad = int(row.get("crc_errors", 0) or 0)
    after = int(row.get("size_after", 0) or 0)

    if moved <= 0:
        return (False, "established, and then nothing crossed it")
    if checked <= 0:
        return (False, "%d transfers, and not one of them was checked"
                       % moved)
    if bad:
        return (False, "%d of %d checks bad" % (bad, checked))
    if after and after != size:
        return (False, "ended at %d bytes rather than %d, so it did not hold"
                       % (after, size))
    return (True, "%d transfers, 0 of %d checks bad" % (moved, checked))


def selftest():
    """The host-side logic, with no board.

    EVERY CASE THAT SHOULD FAIL IS HERE TWICE OVER: a gate that has only been
    seen to pass has not been tested, and this one exists because a sweep of
    one length read as a sweep of nine.
    """
    checks = 0
    bad = 0

    def check(cond, what):
        nonlocal checks, bad
        checks += 1
        if cond:
            print("  ok        %s" % what)
        else:
            print("  FAILED    %s" % what)
            bad += 1

    def refused(got, what):
        nonlocal checks, bad
        checks += 1
        if not got[0]:
            print("  refused   %s (%s)" % (what, got[1]))
        else:
            print("  FAILED    %s was accepted" % what)
            bad += 1

    clean = {"size": 1024, "hz": GATE_HZ, "transfers": 300,
             "crc_checked": 300, "crc_errors": 0, "size_after": 1024}
    ok, why = verdict(1024, None, clean)
    check(ok, "a length that established and carried clean traffic passes")
    check("300 transfers" in why, "the pass names what it counted")

    refused(verdict(1024, "the coprocessor reads 256 after being told 1024",
                    None),
            "a length that did not establish")

    # THE ZEROS CASE, WHICH IS THE ONE THAT MATTERS. A check value over
    # content nothing produced cannot fail, so a point with no traffic in it
    # would otherwise satisfy "zero errors" while proving nothing crossed.
    refused(verdict(1024, None, dict(clean, transfers=0, crc_checked=0)),
            "a length that established and carried nothing")
    refused(verdict(1024, None, dict(clean, crc_checked=0)),
            "transfers with nothing checked")

    refused(verdict(1024, None, dict(clean, crc_errors=1)),
            "one bad check in three hundred")
    refused(verdict(1024, None, dict(clean, size_after=256)),
            "a length that reverted to the fallback under its own traffic")
    refused(verdict(1024, None, dict(clean, aborted="write_failed")),
            "a length the board aborted")
    refused(verdict(1024, None, None), "a length with no row at all")

    # The attestation, against a file this writes and reads back, because the
    # sweep's refusal is only as good as the lookup under it.
    import tempfile
    # The ladder these cases are judged against, stated here so the checks
    # read as coverage questions rather than as facts about linktable's list.
    want = [256, 1024]
    with tempfile.TemporaryDirectory() as tmp:
        path = pathlib.Path(tmp) / "length_gate.csv"
        check(attest_lookup("0.1.7", "aa", path, want)[0] == "absent",
              "an image with no record is absent rather than passed")
        record("0.1.7", "aa", 64, GATE_HZ, [256, 1024], False, path)
        check(attest_lookup("0.1.7", "aa", path, want)[0] == "failed",
              "a recorded failure is not a pass")
        record("0.1.7", "aa", 64, GATE_HZ, [256, 1024], True, path)
        check(attest_lookup("0.1.7", "aa", path, want)[0] == "passed",
              "the build that passed is recognized")
        check(attest_lookup("0.1.7", "bb", path, want)[0] == "version",
              "another build of the same version is named, not assumed")
        check(attest_lookup("0.1.8", "aa", path, want)[0] == "absent",
              "a version with no record of its own is absent")
        check(len(attest_rows(path)) == 2,
              "both lines were appended, so a result is never overwritten")

    # THE RECORDED WIDTH. A whole digest goes in as its tail, a lookup with
    # the whole digest still finds it, and a digest sharing only the HEAD is
    # another build - the case a head-truncated column would have merged.
    full = "0123456789abcdef" * 3 + "fedcba9876543210"
    head_twin = "0123456789abcdef" * 3 + "0000000000000000"
    with tempfile.TemporaryDirectory() as tmp:
        path = pathlib.Path(tmp) / "length_gate.csv"
        row = record("0.3.0", full, 480, GATE_HZ, [256, 1024], True, path)
        check(row[2] == "fedcba9876543210",
              "the row carries the last sixteen hex, not the whole digest")
        check(attest_rows(path)[0].get("image_sha_tail") == row[2],
              "under the column name the sweep log uses")
        check(attest_lookup("0.3.0", full, path, want)[0] == "passed",
              "the whole digest finds its own recorded tail")
        check(attest_lookup("0.3.0", head_twin, path, want)[0] == "version",
              "a digest sharing only the head is another build")
        record("0.3.1", "", 480, GATE_HZ, [256, 1024], True, path)
        check(attest_rows(path)[1].get("image_sha_tail") == "",
              "an unreported digest stays empty rather than padded")

    # ==================================================================
    # COVERAGE, which is the false clean this gate had until 2026-12-05.
    # Every check here fails against the lookup as it was written.
    # ==================================================================
    with tempfile.TemporaryDirectory() as tmp:
        path = pathlib.Path(tmp) / "length_gate.csv"

        # THE SHADOWING CASE, exactly as it would have happened: the full
        # ladder passes, then a single-length run is recorded afterwards to
        # repeat one transition. The later row must not speak for the axis,
        # and the earlier one must still be what answers.
        record("0.1.9", "aa", 480, GATE_HZ, [256, 1024], True, path)
        record("0.1.9", "aa", 480, GATE_HZ, [65536], True, path)
        state, row = attest_lookup("0.1.9", "aa", path, want)
        check(state == "passed",
              "a later one-length pass does not shadow the full ladder")
        check(row_lengths(row) >= set(want),
              "and the row that answers is the one that covered the ladder")

        # A reduced pass ALONE is named rather than accepted.
        record("0.2.0", "cc", 480, GATE_HZ, [65536], True, path)
        state, row = attest_lookup("0.2.0", "cc", path, want)
        check(state == "partial",
              "a pass over fewer lengths than the sweep needs is partial")
        check(missing_lengths(row, want) == [256, 1024],
              "and the lengths it never drove are named, ascending")

        # The same row, judged against what it did cover, is a pass. The rule
        # is coverage of what is asked for, not a count of lengths.
        check(attest_lookup("0.2.0", "cc", path, [65536])[0] == "passed",
              "a reduced pass still attests to the subset it ran")

        # A FAILURE OUTRANKS A REDUCED PASS, so the operator is told the axis
        # was tried and did not hold rather than merely under-tested.
        record("0.2.1", "dd", 480, GATE_HZ, [65536], True, path)
        record("0.2.1", "dd", 480, GATE_HZ, [256, 1024], False, path)
        check(attest_lookup("0.2.1", "dd", path, want)[0] == "failed",
              "a recorded failure outranks a pass over a subset")

        # A malformed lengths field attests to nothing, rather than to
        # whatever an int() of it would have guessed.
        record("0.2.2", "ee", 480, GATE_HZ, ["wibble"], True, path)
        check(attest_lookup("0.2.2", "ee", path, want)[0] == "partial",
              "a row whose lengths cannot be read covers nothing")

        # And the real ladder is what the default requires, so the gate asks
        # for the sweep's own list rather than a copy of it that can drift.
        check(256 in required_sizes() and 65536 in required_sizes(),
              "the default requirement is the sweep's own ladder")

    print("")
    print("selftest: %d of %d checks passed" % (checks - bad, checks))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(
        description="Prove every exchange length establishes and carries "
                    "traffic. A gate: it writes no table and no sweep log.")
    ap.add_argument("--host")
    ap.add_argument("--sizes",
                    help="comma-separated lengths in bytes. The default is "
                         "linktable.py's fine ladder, the fallback to the "
                         "ceiling")
    ap.add_argument("--clock", type=int, default=GATE_HZ,
                    help="the one link clock to hold still while the length "
                         "moves")
    ap.add_argument("--seconds", type=float, default=GATE_SECONDS,
                    help="traffic per length")
    ap.add_argument("--min-mhz", type=int, default=MIN_MHZ,
                    help="refuse to run below this core clock, where a "
                         "failure would be the rung rather than the length "
                         "axis")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()

    if not args.host:
        print("linklen: --host is required", file=sys.stderr)
        return 2
    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("linklen: set X8_PASSWORD", file=sys.stderr)
        return 2

    import linktable
    import m7load
    import x8link

    sizes = ([int(s) for s in args.sizes.split(",")] if args.sizes
             else list(linktable.SIZES_FINE))
    sizes.sort()
    if linktable.FALLBACK not in sizes:
        # THE FALLBACK IS ALWAYS IN THE LADDER. It is the one length both
        # builds know without agreeing, so a run where it fails is a dead
        # link rather than a length-axis result, and the sentence has to be
        # able to say which.
        sizes.insert(0, linktable.FALLBACK)

    board = m7load.Board(args.host, pw)
    transport = x8link.RelayOverSsh(args.host, pw)
    client = x8link.Client(transport)

    print("=== the length axis: does every exchange length establish and "
          "carry")
    print("    lengths, bytes: %s" % ", ".join(str(s) for s in sizes))
    print("    link clock held at %d Hz for all of them" % args.clock)

    results = []
    ok_all = True
    try:
        with open(linktable.BOARD_SCRIPT, "rb") as fh:
            blob = fh.read()
        compile(blob.decode("utf-8"), str(linktable.BOARD_SCRIPT), "exec")
        board.put(blob, linktable.REMOTE, 0o755)

        ident = linktable.run_identity(board, client, m7load)
        fw = ident.get("fw", "")
        digest = ident.get("image_sha256", "")

        core_mhz = None
        try:
            _, rep = client.request(x8link.V_WIRE, b"")
            for line in rep.decode("utf-8", "replace").splitlines():
                parts = line.split()
                if len(parts) == 2 and parts[0] == "cpu_hz":
                    core_mhz = round(int(parts[1]) / 1e6)
        except Exception as exc:                            # noqa: BLE001
            print("  the running image did not report its core clock: %s"
                  % exc)

        if core_mhz is None:
            print("")
            print("linklen: REFUSED. The core clock could not be read, and "
                  "this gate must not run below %d MHz - a failure there "
                  "would be the rung rather than the length axis."
                  % args.min_mhz)
            return 2
        print("    coprocessor core clock, MHz: %d" % core_mhz)
        if core_mhz < args.min_mhz:
            print("")
            print("linklen: REFUSED at %d MHz. Run this at %d MHz or above; "
                  "at 24 MHz the coprocessor is already 99.9%% busy at a "
                  "10 MHz bus and at 16 MHz it fails most of its checks, so "
                  "a failure here would name the wrong thing."
                  % (core_mhz, args.min_mhz))
            return 2

        print("")
        for size in sizes:
            try:
                why = linktable.establish(board, client, x8link, size,
                                          args.clock)
            except Exception as exc:                        # noqa: BLE001
                why = "establishing it raised %s: %s" % (type(exc).__name__,
                                                         exc)
            row = None
            if why is None:
                try:
                    out, _ = linktable.sudo(
                        board,
                        "python3 %s --size %d --clocks %d --seconds %.2f "
                        "--wire-frame %s --payload-hex %s --safe-hz %d "
                        "--keep-order"
                        % (linktable.REMOTE, size, args.clock, args.seconds,
                           linktable.wire_frame_hex(x8link),
                           linktable.filler_frame_hex(), args.clock),
                        timeout=900)
                    for line in out.splitlines():
                        parsed = linktable.parse_row(line)
                        if parsed is not None:
                            row = parsed
                except Exception as exc:                    # noqa: BLE001
                    why = "driving it raised %s: %s" % (type(exc).__name__,
                                                        exc)

            good, sentence = verdict(size, why, row)
            results.append((size, good, sentence))
            ok_all = ok_all and good
            print("  %-6s %-5s %s" % (size, "ok" if good else "FAILED",
                                      sentence))

        # BACK TO THE FALLBACK BEFORE ANYTHING ELSE RUNS, whatever happened
        # above. A gate that leaves the link at the last length it tried
        # hands the next command a state this one chose.
        print("")
        print("=== back to the %d-byte fallback" % linktable.FALLBACK)
        back = linktable.establish(board, client, x8link, linktable.FALLBACK,
                                   args.clock)
        if back is not None:
            print("  COULD NOT: %s" % back)
            ok_all = False

        row = record(fw, digest, core_mhz, args.clock, sizes, ok_all)
        print("")
        print("=== recorded in %s" % ATTEST.name)
        print("    fw %s, image %s" % (fw or "(unreported)",
                                       (digest or "(unreported)")[:16]))
    finally:
        try:
            transport.close()
        finally:
            board.close()

    failed = [s for s, good, _ in results if not good]
    print("")
    if ok_all:
        print("linklen: PASS. %d of %d lengths established and carried "
              "clean traffic." % (len(results), len(results)))
        return 0
    print("linklen: FAIL. These lengths did not carry the link: %s"
          % ", ".join(str(s) for s in failed))
    print("    A sweep taken on this image measures the lengths that work, "
          "which is not the envelope. See docs/MEASURED.md.")
    return 1


if __name__ == "__main__":
    sys.exit(main())
