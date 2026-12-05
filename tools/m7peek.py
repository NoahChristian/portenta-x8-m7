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
