#!/usr/bin/env python3
"""Read the coprocessor's counters over the debug port, with the link in any
state - including none at all.

    python tools/m7peek.py --host H --addr 0x24040d30
    python tools/m7peek.py --host H --addr 0x24040d30 --addr 0x24040d14 --twice
    python tools/m7peek.py --selftest

==========================================================================
WHY THIS EXISTS: THE LINK IS THE CHANNEL THAT BREAKS.
==========================================================================

Every counter this firmware publishes is read through a verb, and a verb
needs a round trip over the link. So the counters are unreachable in exactly
the conditions anyone wants them: measured 2026-12-05 at an 8 MHz core, the
link completed about one exchange a MINUTE and no verb could answer inside
its two-second timeout. The whole diagnostic surface vanished with the thing
being diagnosed.

This reads the same memory over serial wire debug, bit-banged from the
application processor's own pins, needing no probe and no cable. It does not
reset the part and does not halt it - see tools/openocd_peek.cfg, which
corrects a recorded belief in this project that attaching necessarily resets.

==========================================================================
ADDRESSES COME FROM THE IMAGE, AND THIS TOOL WILL NOT GUESS THEM.
==========================================================================

The counters are `static`, so they have no linkage and no stable address
across builds - a different image moves them. Get them from the ELF of the
image that is actually running:

    nm <build>/zephyr/zephyr.elf | grep -w nss_edges_n

A HARDCODED TABLE WOULD BE WRONG WITHIN ONE BUILD, which is why this takes
`--addr` and not `--name`. An address from one image read against another
returns a plausible number from the wrong variable, and that is the shape of
failure this project has paid for repeatedly.
"""
import argparse
import os
import pathlib
import re
import sys
import time

HERE = pathlib.Path(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, str(HERE))

CFG_LOCAL = HERE / "openocd_peek.cfg"
CFG_REMOTE = "/tmp/x8h7-peek.cfg"
SAMPLE_REMOTE = "/tmp/x8h7-peek-samples.cfg"

# OpenOCD prints `0x24040d30: 00058a0f` for a word read.
WORD_RE = re.compile(r"^(0x[0-9a-fA-F]+):\s+([0-9a-fA-F]+)")


def parse_words(text):
    """Address to value, from OpenOCD's own output.

    MATCHED ON THE ADDRESS IT ECHOES, not on the order the commands were
    given. A read that fails prints an error instead of a line, and keying on
    order would then shift every later value onto the wrong address - which
    is a wrong number that looks right.
    """
    got = {}
    for line in text.splitlines():
        m = WORD_RE.match(line.strip())
        if m:
            got[int(m.group(1), 16)] = int(m.group(2), 16)
    return got


def parse_rows(text, addrs):
    """The same output, read as a SEQUENCE of snapshots rather than one.

    ==================================================================
    WHY A SEQUENCE IS A DIFFERENT TOOL FROM A PAIR OF READS.
    ==================================================================

    Each attach costs about three seconds, and the event this was built to
    watch - a 65536-byte exchange collapsing after five or six of them -
    lasts about three hundred milliseconds. Two attaches cannot bracket it.
    One attach issuing the same reads in a loop can, and every address in a
    row is read microseconds from the others.

    THAT CLOSENESS IS THE POINT, AND IT IS WHAT VERBS CANNOT GIVE. Reading
    two counters through two verbs means two round trips, and on 2026-12-05
    the gap between them was read as a mechanism: `wire` then `dwt` across a
    collapse reported six and a half armings for every exchange, which was
    the exchanges that happened between the two reads. A row here has no
    such gap.

    ROWS ARE CUT WHEN AN ADDRESS REPEATS, not by counting. A read that fails
    prints an error instead of a line - which is exactly what `parse_words`
    above is keyed on addresses to survive - so a row can be short, and
    counting matches would then slide every later row onto the wrong
    boundary and invent movement that never happened.
    """
    rows = []
    cur = {}
    for line in text.splitlines():
        m = WORD_RE.match(line.strip())
        if not m:
            continue
        a = int(m.group(1), 16)
        if a in cur:
            rows.append(cur)
            cur = {}
        cur[a] = int(m.group(2), 16)
    if cur:
        rows.append(cur)
    return rows


def changed_rows(rows, addrs):
    """The rows that differ from the one before, with their index.

    A sampling run is mostly a quiet link, and printing every identical row
    buries the handful where something happened. The first row is always
    kept, because it is the baseline the rest are read against.
    """
    out = []
    last = None
    for i, r in enumerate(rows):
        now = tuple(r.get(a) for a in addrs)
        if last is None or now != last:
            out.append((i, r))
        last = now
    return out


def selftest():
    checks = []

    def check(cond, what):
        checks.append((what, cond))

    out = ("Open On-Chip Debugger 0.11.0\n"
           "Info : SWD DPIDR 0x6ba02477\n"
           "0x24040d30: 00058a0f \n"
           "0x24040d14: 0000a333 \n")
    got = parse_words(out)
    check(got[0x24040d30] == 0x58a0f, "a word read is parsed")
    check(got[0x24040d14] == 0xa333, "and so is the second")
    check(len(got) == 2, "and the banner lines are not")

    # KEYED ON THE ADDRESS, so a failed read cannot shift later values onto
    # the wrong name. This is the check that would fail if the parser went
    # back to using command order.
    partial = ("0x24040d30: 00058a0f \n"
               "Error: Failed to read memory at 0x24040d14\n"
               "0x24040cf8: 00000011 \n")
    got = parse_words(partial)
    check(0x24040d14 not in got, "a failed read contributes no value")
    check(got[0x24040cf8] == 0x11,
          "and the read after it keeps its own address")
    check(len(got) == 2, "so two of three reads are reported")

    check(parse_words("") == {}, "no output gives no readings")
    check(parse_words("targets\n  0* stm32h7x.cpu0\n") == {},
          "and neither does a target listing")

    # ==============================================================
    # THE SEQUENCE PARSER, INCLUDING THE SHORT-ROW CASE.
    # ==============================================================
    seq = ("0x24040d14: 00000005 \n"
           "0x24040cf8: 00000000 \n"
           "0x24040d14: 00000006 \n"
           "0x24040cf8: 00000000 \n"
           "0x24040d14: 00000007 \n"
           "0x24040cf8: 00000021 \n")
    pair = [0x24040d14, 0x24040cf8]
    rows = parse_rows(seq, pair)
    check(len(rows) == 3, "three snapshots are read out of one session")
    check(rows[0][0x24040d14] == 5 and rows[2][0x24040d14] == 7,
          "and they are in the order they were taken")
    check(rows[2][0x24040cf8] == 0x21,
          "the counter that moved is on the row it moved in")

    # A FAILED READ MUST NOT SLIDE THE ROWS. The second snapshot loses its
    # second address; counting matches would put the third snapshot's first
    # value into it and report movement that never happened.
    gappy = ("0x24040d14: 00000005 \n"
             "0x24040cf8: 00000000 \n"
             "0x24040d14: 00000006 \n"
             "Error: Failed to read memory at 0x24040cf8\n"
             "0x24040d14: 00000007 \n"
             "0x24040cf8: 00000000 \n")
    rows = parse_rows(gappy, pair)
    check(len(rows) == 3, "a short row is still its own snapshot")
    check(rows[1].get(0x24040cf8) is None,
          "the failed read leaves a hole rather than a wrong value")
    check(rows[2][0x24040d14] == 7,
          "and the row after it is not shifted")

    quiet = [{0x1: 4, 0x2: 0}, {0x1: 4, 0x2: 0}, {0x1: 9, 0x2: 0},
             {0x1: 9, 0x2: 0}]
    cut = changed_rows(quiet, [0x1, 0x2])
    check(len(cut) == 2, "identical snapshots collapse to the one that moved")
    check(cut[0][0] == 0 and cut[1][0] == 2,
          "and each keeps the index it was sampled at")

    check(CFG_LOCAL.is_file(),
          "the reader configuration is beside this tool")
    # ==============================================================
    # THE COMMANDS, NOT THE PROSE.
    # ==============================================================
    #
    # The first form of this read the whole file and reported two failures
    # against the configuration's own explanation, which QUOTES the vendor's
    # `reset halt` in order to say why it is absent. A check that matches
    # commentary is a false positive, and a loud one teaches people to
    # ignore the check.
    lines = [ln.split("#", 1)[0].strip()
             for ln in CFG_LOCAL.read_text(encoding="utf-8").splitlines()]
    cmds = [ln for ln in lines if ln]
    body = "\n".join(cmds)
    # IT MUST NOT BE ABLE TO WRITE OR RESET. The one property worth having is
    # that running it changes nothing.
    for forbidden in ("reset halt", "program ", "flash write"):
        check(forbidden not in body,
              "no command in it is %r" % forbidden.strip())
    check("halt" not in cmds, "and none of them is a bare halt")
    check("reset_config none" in cmds,
          "and it declares the reset line is never asserted")
    check("init" in cmds, "it does bring the transport up")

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
        description="Read coprocessor memory over the debug port without "
                    "resetting or halting it. Addresses come from nm on the "
                    "running image's ELF.")
    ap.add_argument("--host")
    ap.add_argument("--addr", action="append", default=[],
                    help="a word address, repeatable. Hex with 0x.")
    ap.add_argument("--twice", action="store_true",
                    help="read, wait, read again, and report what moved - "
                         "which is how a running core is told from a stopped "
                         "one when every counter is static")
    ap.add_argument("--gap", type=float, default=2.0,
                    help="seconds between the two reads of --twice")
    ap.add_argument("--samples", type=int, default=0,
                    help="read every address this many times inside ONE "
                         "attach, printing the snapshots that differ from "
                         "the one before. An attach costs seconds and this "
                         "is the only way to watch something that lasts "
                         "milliseconds")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.host or not args.addr:
        print("m7peek: --host and at least one --addr are required.",
              file=sys.stderr)
        print("        Get addresses with: nm <build>/zephyr/zephyr.elf",
              file=sys.stderr)
        return 2
    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("m7peek: set X8_PASSWORD", file=sys.stderr)
        return 2

    addrs = []
    for a in args.addr:
        try:
            addrs.append(int(a, 0))
        except ValueError:
            print("m7peek: %r is not an address" % a, file=sys.stderr)
            return 2

    import m7load
    board = m7load.Board(args.host, pw)
    try:
        board.put(CFG_LOCAL.read_bytes(), CFG_REMOTE, 0o644)
        cmds = " ".join("-c 'mdw 0x%08x'" % a for a in addrs)

        if args.samples > 0:
            # ======================================================
            # ONE ATTACH, THE READS IN A LOOP INSIDE IT.
            # ======================================================
            #
            # The loop is the debugger's own, so the three seconds an
            # attach costs are paid once instead of once a snapshot.
            # The reads run as fast as the bit-banged transport goes,
            # which is what puts consecutive snapshots close enough
            # together to sit inside a single exchange.
            #
            # NO TIMESTAMP IS TAKEN, deliberately: the embedded
            # interpreter's clock support varies by build, and an
            # empty timestamp would sit in the column a time belongs
            # in and be read as one. The snapshot index is the ordering, the
            # counters themselves say what moved between two of them,
            # and the host times the whole run.
            #
            # ======================================================
            # THE READS GO IN A FILE, AND THERE IS NO LOOP IN IT.
            # ======================================================
            #
            # The first form passed the debugger a `for` loop through
            # `-c`, and it produced an attach with NO readings and no
            # error: the loop's `$i` does not survive the quoting
            # between here and a remote shell, and what arrived was
            # not valid script. A silent attach that reads nothing is
            # the shape this whole tool exists to avoid.
            #
            # So the commands are written to a file and sourced, which
            # is how the configuration beside this tool already
            # travels, and the file holds the reads spelled out rather
            # than a loop - no variable, nothing for a shell to
            # expand, and the count is fixed when the file is written.
            #
            # ======================================================
            # AND EVERY READ IS WRAPPED IN `echo`, WHICH IS NOT
            # DECORATION.
            # ======================================================
            #
            # Sourcing a file echoes the script's FINAL result and
            # nothing else. A file of six plain `mdw` lines performed
            # all six reads and printed one - measured here, and it
            # looked exactly like a loop that had not run. Three forms
            # were tried against the part: a bare `mdw` prints
            # nothing, `read_memory` does not exist in this build, and
            # `echo [mdw ...]` prints the debugger's own
            # `0xADDRESS: value` line that `parse_words` already
            # matches.
            script = "".join("echo [mdw 0x%08x]\n" % a
                             for _ in range(args.samples) for a in addrs)
            board.put(script.encode("ascii"), SAMPLE_REMOTE, 0o644)
            t0 = time.monotonic()
            out, _rc = board.sudo(
                "openocd -f %s -f %s -c shutdown 2>&1"
                % (CFG_REMOTE, SAMPLE_REMOTE),
                timeout=600)
            took = time.monotonic() - t0
            rows = parse_rows(out, addrs)
            if not rows:
                print("m7peek: the attach produced no readings. Raw output:")
                for line in out.strip().splitlines()[-20:]:
                    print("    " + line)
                return 1
            cut = changed_rows(rows, addrs)
            print("%d snapshots in one attach, %.1f s of wall time including "
                  "the attach" % (len(rows), took))
            print("%d of them differ from the snapshot before"
                  % len(cut))
            print("")
            head = "%7s" % "sample"
            for a in addrs:
                head += " %12s" % ("0x%08x" % a)
            print(head)
            for i, r in cut:
                line = "%7d" % i
                for a in addrs:
                    v = r.get(a)
                    line += " %12s" % ("-" if v is None else "%d" % v)
                print(line)
            return 0

        def once():
            out, _rc = board.sudo(
                "openocd -f %s %s -c shutdown 2>&1" % (CFG_REMOTE, cmds),
                timeout=180)
            return parse_words(out), out

        first, raw = once()
        if not first:
            print("m7peek: the attach produced no readings. Raw output:")
            for line in raw.strip().splitlines()[-20:]:
                print("    " + line)
            return 1

        if not args.twice:
            for a in addrs:
                v = first.get(a)
                print("0x%08x  %s" % (a, "%10d  0x%08x" % (v, v) if v
                                      is not None else "NOT READ"))
            return 0

        time.sleep(args.gap)
        second, _ = once()
        print("%-12s %12s %12s %8s" % ("address", "first", "second", "moved"))
        moved = 0
        for a in addrs:
            x, y = first.get(a), second.get(a)
            if x is None or y is None:
                print("%-12s %12s %12s %8s"
                      % ("0x%08x" % a, x, y, "?"))
                continue
            d = y - x
            moved += 1 if d else 0
            print("%-12s %12d %12d %8d" % ("0x%08x" % a, x, y, d))
        print("")
        if moved:
            print("THE CORE IS RUNNING: %d of %d counters moved across "
                  "%.1f s." % (moved, len(addrs), args.gap))
        else:
            print("NOTHING MOVED in %.1f s. Non-zero and static is a core "
                  "that is up but idle, or stopped; all zeros would be the "
                  "reset signature, and this configuration does not reset."
                  % args.gap)
        return 0
    finally:
        board.close()


if __name__ == "__main__":
    sys.exit(main())
