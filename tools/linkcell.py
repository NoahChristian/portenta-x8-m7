#!/usr/bin/env python3
"""Drive ONE length-by-clock cell, repeatedly, and report what it cost.

Why this exists, and why it is not `linktable.py --sizes N --clocks M`.

THE TEMPO OF A SWEEP IS WRONG FOR DEBUGGING, and the defects are at the slow
rungs where a sweep is slowest. `linktable.py` scales its window with the core
clock so that every rung collects about the same number of exchanges, which is
what makes an ENVELOPE comparable - and which costs 25 minutes at 32 MHz and
12 at 8 MHz. Chasing one cell through that machinery pays the envelope's price
for none of its benefit, and it also pays the gate, the identity read, the
script push and the table writer.

So this drives one cell and nothing else. A run is about thirty seconds.

IT WRITES NOTHING: no `sweep_log.csv`, no `measured_<N>MHz.md`, no
`length_gate.csv`. That is what makes it legitimate for it to bypass the
length-axis gate, which exists to stop a SWEEP being read as an envelope when
only some lengths work. Nothing here can be read as an envelope, because
nothing here is recorded. The standing rule it keeps is the other one: a run
against a rung that does not work yet is a diagnostic, so keep it out of the
sweep log and the measured tables.

WHAT IT REPORTS BESIDES THE ERROR RATE. The coprocessor's `dwt` verb gives
what an arming cost in core cycles and how much of that was spent stalled on
memory, from the core's own trace unit. Two cautions travel with those
figures and are printed with them:

  A FIGURE FROM ONE IMAGE MAY NOT BE SET BESIDE A FIGURE FROM ANOTHER. The
  instrument perturbs the layout it measures, and layout is a variable that
  has been measured moving the error rate on this link thirtyfold.

  THE MAXIMA ARE RUNNING MAXIMA since boot, so they do not fall between runs
  and only their first appearance means anything.
"""
import argparse
import os
import pathlib
import sys

HERE = pathlib.Path(os.path.dirname(os.path.abspath(__file__)))
REPO = HERE.parent
sys.path.insert(0, str(HERE))

# The rate a cell is parked at between runs. 6.3 MHz rather than the module
# default, because a rung swept or probed with a lowered park rate is parked
# there and naming anything else states a rate the link is not at.
PARK_HZ = 6300000

# Long enough that an underrun rate of a few hundredths of a percent is
# resolved rather than rounded to zero: at 512 bytes and a 12.5 MHz bus this
# is about 29000 exchanges.
PROBE_SECONDS = 30.0


def parse_fields(text):
    """The `name value` lines of a verb reply, as integers.

    Anything that is not exactly two tokens with an integer second is
    ignored rather than guessed at, so a reply that gains a prose line does
    not become a field called by its first word.
    """
    got = {}
    for line in text.splitlines():
        parts = line.split()
        if len(parts) != 2:
            continue
        try:
            got[parts[0]] = int(parts[1])
        except ValueError:
            continue
    return got


def deltas(before, after):
    """What each counter moved by. Absent before means it started at zero."""
    return {k: after[k] - before.get(k, 0) for k in after}


def rate_pct(errors, checked):
    """The bad-check percentage, or None when nothing was checked.

    NONE RATHER THAN ZERO, and this is the trap the gate exists for: a check
    value over content nothing produced cannot fail, so a cell that drove no
    traffic would otherwise report 0.000% and read as the cleanest cell in
    the table.
    """
    if not checked:
        return None
    return 100.0 * errors / checked


def summarize(d, after):
    """Per-arming figures from one run's deltas, with the running maxima.

    Returns zeros for the per-arming figures when no arming was counted,
    rather than dividing - and the caller is expected to notice `armings`
    before reading them, which `describe` below does.
    """
    n = d.get("arm_n", 0)
    return {
        "armings": n,
        "cyc_per_arm": (d.get("arm_cyc_tot", 0) / n) if n else 0.0,
        "lsu_per_arm": (d.get("lsu_tot", 0) / n) if n else 0.0,
        "cyc_max": after.get("arm_cyc_max", 0),
        "lsu_max": after.get("lsu_max", 0),
        "lsu_sat": d.get("lsu_sat", 0),
    }


def describe(size, hz, s, errors, checked, instrumented=True):
    """One line for one run, or the reason it says nothing.

    A RUN THAT DROVE NOTHING IS REFUSED, not reported. One of five probe runs
    on 2026-12-05 returned 27 armings against 29000 for its neighbors,
    because the traffic never started - and with a zero error count it would
    have printed as the cleanest run of the five.
    """
    pct = rate_pct(errors, checked)
    if pct is None:
        return ("%7d %7.2f   NO TRAFFIC: %d checked, so no rate. The run "
                "drove nothing and says nothing." % (size, hz / 1e6, checked))
    if not instrumented:
        return ("%7d %7.2f %9s %9s %9s %8s %8s %7s %6d/%-7d %8.3f"
                % (size, hz / 1e6, "-", "-", "-", "-", "-", "-",
                   errors, checked, pct))
    return ("%7d %7.2f %9d %9.1f %9d %8.2f %8d %7d %6d/%-7d %8.3f"
            % (size, hz / 1e6, s["armings"], s["cyc_per_arm"], s["cyc_max"],
               s["lsu_per_arm"], s["lsu_max"], s["lsu_sat"],
               errors, checked, pct))


HEADER = ("%7s %7s %9s %9s %9s %8s %8s %7s %14s %8s"
          % ("length", "MHz", "armings", "cyc/arm", "cyc max", "lsu/arm",
             "lsu max", "sat", "bad/checked", "bad %"))


def read_verb(client, x8link, verb, board=None, linktable=None, tries=6):
    """Read a text verb, settling the link between attempts.

    AT A SLOW CORE CLOCK A VERB DOES NOT ALWAYS ANSWER INSIDE THE CLIENT'S
    TIMEOUT right after a load, which is the same reason the sweep's
    coprocessor columns come back empty on those rungs. A single attempt lost
    a whole run's bracketing. The counters are lifetime totals, so a late
    read is still the right number; only the bracketing would be lost.

    Returns the reply text, or None when it never answered or the firmware
    does not know the verb.
    """
    last = None
    for _ in range(tries):
        try:
            status, rep = client.request(verb, b"")
            if status != 0:
                return None
            return rep.decode("utf-8", "replace")
        except Exception as exc:                            # noqa: BLE001
            last = exc
            if board is not None and linktable is not None:
                linktable.settle(board, client, x8link)
    if last is not None:
        print("  the verb never answered: %s" % last)
    return None


def selftest():
    checks = []

    def check(cond, what):
        checks.append((what, cond))

    reply = ("arm_n 100\narm_cyc_tot 131960\narm_cyc_max 1434\n"
             "lsu_tot 10039\nlsu_max 137\nlsu_sat 0\ncpu_hz 32000000\n")
    f = parse_fields(reply)
    check(f["arm_n"] == 100, "a two-token line becomes a field")
    check(f["cpu_hz"] == 32000000, "and so does the last one")
    check(parse_fields("prose with several words\n") == {},
          "a prose line is ignored rather than becoming a field")
    check(parse_fields("frame_crc mandatory\n") == {},
          "and so is a field whose value is not a number")

    d = deltas({"arm_n": 40}, {"arm_n": 100, "lsu_tot": 7})
    check(d["arm_n"] == 60, "a delta is the difference")
    check(d["lsu_tot"] == 7,
          "a counter absent from the first read started at zero")

    # THE ZEROS TRAP, and every check here exists to show it still fires.
    check(rate_pct(0, 0) is None,
          "nothing checked gives no rate, never zero percent")
    check(rate_pct(0, 1000) == 0.0, "nothing bad in a thousand is zero")
    check(abs(rate_pct(5, 1000) - 0.5) < 1e-9, "and five in a thousand")

    s = summarize({"arm_n": 100, "arm_cyc_tot": 131960, "lsu_tot": 10039,
                   "lsu_sat": 0},
                  {"arm_cyc_max": 1434, "lsu_max": 137})
    check(abs(s["cyc_per_arm"] - 1319.6) < 0.05,
          "cycles an arming divides the total by the count")
    check(abs(s["lsu_per_arm"] - 100.39) < 0.01,
          "and so does the stall count")
    check(s["cyc_max"] == 1434, "the running maximum is carried through")

    empty = summarize({}, {})
    check(empty["armings"] == 0 and empty["cyc_per_arm"] == 0.0,
          "no armings divides nothing rather than raising")

    line = describe(512, 12500000, empty, 0, 0)
    check("NO TRAFFIC" in line,
          "a run that drove nothing is refused by name, not printed as clean")
    check("0.000" not in line,
          "and it does not print a rate at all")

    line = describe(512, 12500000, s, 11, 28961)
    check("0.038" in line, "a real run prints its rate")
    check("1319.6" in line, "and the cost of its armings")

    line = describe(512, 12500000, empty, 11, 28961, instrumented=False)
    check("0.038" in line,
          "an uninstrumented image still reports its error rate")
    check("-" in line, "with the arming columns blank rather than zero")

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


def main():
    ap = argparse.ArgumentParser(
        description="Drive one length-by-clock cell repeatedly. Writes "
                    "nothing: no sweep log, no markdown, no gate record.")
    ap.add_argument("--host")
    ap.add_argument("--size", type=int, default=512,
                    help="exchange length in bytes")
    ap.add_argument("--clock", type=int, default=12500000,
                    help="the one link clock to hold still")
    ap.add_argument("--seconds", type=float, default=PROBE_SECONDS,
                    help="traffic per run. NOT scaled by the core clock, "
                         "unlike the sweep: a probe is comparing runs of "
                         "itself at one rung, where the window only has to "
                         "be long enough to resolve the rate")
    ap.add_argument("--runs", type=int, default=5,
                    help="how many times to establish the cell and drive it")
    ap.add_argument("--park-hz", type=int, default=PARK_HZ,
                    help="the rate the link is parked at between runs")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.host:
        print("linkcell: --host is required", file=sys.stderr)
        return 2

    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("linkcell: set X8_PASSWORD", file=sys.stderr)
        return 2

    import linktable
    import m7load
    import x8link

    board = m7load.Board(args.host, pw)
    client = x8link.Client(x8link.RelayOverSsh(args.host, pw))

    with open(linktable.BOARD_SCRIPT, "rb") as fh:
        blob = fh.read()
    board.put(blob, linktable.REMOTE, 0o755)

    ident = linktable.run_identity(board, client, m7load)
    print("")
    print("firmware %s, image %s" % (ident.get("fw", "?"),
                                     ident.get("image_sha256", "")[:16]))

    probe = parse_fields(read_verb(client, x8link, x8link.V_DWT, board,
                                   linktable) or "")
    instrumented = "arm_n" in probe
    if instrumented:
        hz = probe.get("cpu_hz") or 0
        print("the arming instrument answers; core %d MHz, one cycle %.1f ns"
              % (hz // 1000000, (1e9 / hz) if hz else 0.0))
    else:
        # NAMED, because an instrument that is absent and one that measured
        # nothing both show as blanks otherwise.
        print("NO ARMING INSTRUMENT in this image: X8H7_DWT_LSU is 0, or the "
              "firmware predates the `dwt` verb. Error rates below are "
              "still real; the arming columns are blank.")
    print("%.0f s a run, %d run(s), parked at %.2f MHz between them"
          % (args.seconds, args.runs, args.park_hz / 1e6))
    print("")
    print(HEADER)

    frame_hex = linktable.wire_frame_hex(x8link)
    filler_hex = linktable.filler_frame_hex()
    worst = None

    for _ in range(args.runs):
        why = linktable.establish(board, client, x8link, args.size,
                                  args.park_hz, verbose=False)
        if why is not None:
            print("%7d %7.2f   SKIPPED: %s"
                  % (args.size, args.clock / 1e6, why))
            continue
        before = parse_fields(read_verb(client, x8link, x8link.V_DWT, board,
                                        linktable) or "") \
            if instrumented else {}
        try:
            out, rc = linktable.sudo(
                board,
                "python3 %s --size %d --clocks %d --seconds %.2f "
                "--wire-frame %s --payload-hex %s --writers 1 "
                "--safe-hz %d --keep-order"
                % (linktable.REMOTE, args.size, args.clock, args.seconds,
                   frame_hex, filler_hex, args.park_hz),
                timeout=int(args.seconds * 4) + 180)
        except Exception as exc:                            # noqa: BLE001
            print("%7d %7.2f   the board-side run raised %s: %s"
                  % (args.size, args.clock / 1e6, type(exc).__name__, exc))
            continue
        after = parse_fields(read_verb(client, x8link, x8link.V_DWT, board,
                                       linktable) or "") \
            if instrumented else {}

        row = None
        for line in out.splitlines():
            parsed = linktable.parse_row(line)
            if parsed is not None:
                row = parsed
        if row is None:
            print("%7d %7.2f   no row came back from the board"
                  % (args.size, args.clock / 1e6))
            continue

        errors = int(row.get("crc_errors") or 0)
        checked = int(row.get("crc_checked") or 0)
        s = summarize(deltas(before, after), after) if instrumented \
            else summarize({}, {})
        print(describe(args.size, args.clock, s, errors, checked,
                       instrumented))
        pct = rate_pct(errors, checked)
        if pct is not None and (worst is None or pct > worst):
            worst = pct

    linktable.establish(board, client, x8link, linktable.END_AT,
                        args.park_hz, verbose=False)
    print("")
    if worst is not None:
        print("worst run: %.3f%% of checks bad" % worst)
    print("left at %d bytes." % linktable.END_AT)
    if instrumented:
        print("`cyc max` and `lsu max` are RUNNING maxima since boot, so "
              "they do not fall between runs.")
        print("These figures belong to THIS IMAGE only: the instrument "
              "perturbs the layout it measures.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
