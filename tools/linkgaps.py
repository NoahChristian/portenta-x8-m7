#!/usr/bin/env python3
"""Claims this project has NOT exercised, named out loud on every gate run.

==========================================================================
WHY THIS IS NOT A DOCUMENT.
==========================================================================

`docs/NEXT.md` held this list and was deleted on 2026-12-05. It reached 958
lines, two thirds of them settled; it carried two defects the tree had already
fixed as though they were live; and three items written into it on one
afternoon were stale by that evening, one of them refuted by an instrument
built the same day. Checked against the code, one of three defect items
survived. Comments at the site of the defect fail the same way for a narrower
reason: they are read only by someone who already opened that file, and the
repeated failure in this project is not opening it.

What has actually been seen to fire here is a control that runs whether or not
anyone chose to run it: `noheredoc.py` refusing a heredoc, `aphorismcheck`
refusing a comparison, the length gate refusing a sweep after a version bump.
So an unexercised claim lives HERE, in a module that `linkcheck.py` calls, and
`linkcheck.py` is the gate that must pass by hand before any flash. Every
flash therefore reads this list.

==========================================================================
WHAT BELONGS IN IT, AND WHAT DOES NOT.
==========================================================================

A GAP IS A CLAIM THE PROJECT MAKES AND HAS NOT TESTED. Not a defect - a defect
belongs where the defective code is, or better, fixed. Not a measurement not
yet taken - that is work, and work does not need a watchdog. A gap is
specifically the dangerous shape: something believed, published in a status
table or a header, and never exercised. A counter reading zero because nothing
pushed it is the canonical case, and this project has shipped several.

Each entry says what would exercise it, because the thing that gets forgotten
is not the gap but what closing it costs.

ENTRIES ARE REMOVED WHEN EXERCISED, AND THE REMOVAL IS THE RECORD. The
measurement goes to docs/MEASURED.md with its date; the entry goes away. An
entry that is "done" and still here is the rot this module exists to avoid, so
`--selftest` refuses an entry that claims to be closed.
"""
import argparse
import re
import sys

# Each gap: a short key, the claim, and what would exercise it.
#
# THE CLAIM IS QUOTED AS THE PROJECT STATES IT, not paraphrased, so that a
# reader can tell whether the claim has since changed. A claim that no longer
# appears anywhere is itself a reason to delete the entry.
GAPS = [
    {
        "key": "ui-queue-depth",
        "claim": "driver patch 0017 keeps what a reader did not ask for and "
                 "counts what is dropped; `ui_rx_dropped` reads zero",
        "why": "zero proves only that nothing overflowed. Driven on "
               "2026-12-05 at about 760 kB/s of payload for two seconds a "
               "rung by `tools/linkfill.py`, `ui_rx_dropped` stayed at 0 "
               "with a reader draining continuously - so the pipe has now "
               "been pushed and the queue still has not been reached. The "
               "partial-read fix is untouched either way, because that path "
               "needs a reader asking for less than one subframe",
        "exercise": "a reader that asks for FEWER bytes than the subframe "
                    "carries, which is what patch 0017 retains for, and "
                    "separately a reader that stops draining while "
                    "`tools/linkfill.py --ladder` runs, so the 8 KB queue "
                    "fills rather than being kept empty by the reader",
    },
    {
        "key": "rate-bps",
        "claim": "the transport announces the rate the coprocessor can "
                 "service, and a content change sends a package unasked",
        "why": "`rate_bps` has never appeared in a package. It needs 4096 "
               "payload bytes through the frame layer and the sessions that "
               "installed it put about 40 across",
        "exercise": "4096 payload bytes through the frame layer, then check "
                    "that the FIRST package carrying a rate goes out "
                    "unasked - that is the content-change rule working for a "
                    "field other than the one it was written for",
    },
    {
        "key": "nss-interrupt-per-word",
        "claim": "the slave-select interrupt exists to catch the controller "
                 "releasing chip select before the agreed length, which "
                 "raises no completion at all",
        "why": "measured 2026-12-05 out of the controller's own registers: "
               "`CONREG` holds a burst length of one 32-bit word and "
               "`CONFIGREG` has `SS_CTL` set, so the controller negates chip "
               "select after EVERY word. Counted either side: 63.5 rising "
               "edges an exchange at 256 bytes against 64 words, and about "
               "17200 at 65536 against 16384. So the handler runs about "
               "300000 times a second and sees the same event in a healthy "
               "exchange as in an abandoned one - it cannot do the job it is "
               "named for, and the level `stall_reason` reads to choose "
               "between a 400 ms bound and a 10 s one is a line toggling at "
               "hundreds of kilohertz",
        "exercise": "the edges are now counted: 63.99 an exchange at 256 "
                    "bytes against 64 words, 196500 a second there and about "
                    "318000 at 65536, against a ceiling of 390625 that the "
                    "link clock alone sets. Descending the core clock does "
                    "not lower that rate, only the cycles serving it - about "
                    "200 to 330 a edge at 64 MHz, which is swept, and 100 to "
                    "160 at 32 MHz, which answers nothing. WHAT REMAINS is "
                    "the cost of one `nss_rising`, which is assumed at a "
                    "hundred-odd cycles and measured nowhere. Settle it by "
                    "removing the interrupt rather than by timing it: it "
                    "increments one counter and cannot see what it is named "
                    "for, so a build without it either carries the 32 MHz "
                    "rung or refutes this account",
    },
    {
        "key": "length-gate-one-direction",
        "claim": "`tools/linklen.py` passing at a rung means the lengths on "
                 "it carry traffic, and it reports 0 bad at every length",
        "why": "that zero is read from the DRIVER's `crc_errors` and "
               "`crc_checked`, which count the host-to-coprocessor "
               "direction only. The coprocessor's own `check_errors` counts "
               "the other one and the gate never reads it. Measured "
               "2026-12-05: the gate passed 9 of 9 lengths at a 480 MHz "
               "core while that unread counter took about 43 errors a "
               "length, and `docs/returnpath.md` records the same lengths "
               "reverting to the fallback within two seconds once the "
               "coprocessor-to-host direction was driven. A gate that reads "
               "one direction attests to one direction",
        "exercise": "read the coprocessor's `check_errors` through the "
                    "`wire` verb either side of each length's traffic and "
                    "fail the gate on it, which is the same bracket "
                    "`tools/linkfill.py --ladder` already takes",
    },
    {
        "key": "length-mismatch-warning",
        "claim": "the length-disagreement warning fires and names both "
                 "numbers",
        "why": "it has been seen to fire, but against a false "
               "`exchange_now 0` the coprocessor should not have sent - "
               "never against a genuine disagreement",
        "exercise": "set the driver's `exchange_bytes` to a length the "
                    "coprocessor is not clocking, and confirm the warning "
                    "still names both",
    },
    {
        "key": "power-cycle-epoch",
        "claim": "the boot epoch survives a reset and continues",
        "why": "proved across a debug-port reset. A POWER CYCLE is untested, "
               "and the honest expectation is that the count does NOT "
               "survive one, because the backup supply pin is not wired to a "
               "cell on this carrier. That is the limit the header claims",
        "exercise": "pull power, boot, read `epoch` and `epoch_valid`. A "
                    "minute at the bench, and it either confirms the stated "
                    "limit or finds the header overclaiming",
    },
    {
        "key": "rx-dropped-at-clock",
        "claim": "36 `rx_dropped` in 19281 exchanges at a 60 MHz core is "
                 "expected to fall at a higher core clock",
        "why": "expected, not measured. The figure was taken at one clock "
               "with payload scaling on",
        "exercise": "the same traffic at 120 MHz and at 480 MHz, with "
                    "`rx_dropped` read either side",
    },
    {
        "key": "vendor-errptr-cast",
        "claim": "the vendor's flow-control pin acquisition works",
        "why": "it tests an error pointer by casting it to `int` on a 64-bit "
               "kernel, which throws away the top half of the pointer. The "
               "compiler says so twice. It happens to work because an error "
               "pointer's low 32 bits are still a small negative number",
        "exercise": "a patch of its own using `IS_ERR` and `PTR_ERR`, which "
                    "is what the rest of the kernel uses. Vendor code, so "
                    "not folded into one of ours",
    },
]


def report(out=None, quiet=False):
    """Name every gap. Returns how many there are."""
    out = out or sys.stdout
    if not GAPS:
        print("linkgaps: nothing unexercised is recorded.", file=out)
        return 0
    if quiet:
        print("linkgaps: %d claim(s) NOT EXERCISED: %s"
              % (len(GAPS), ", ".join(g["key"] for g in GAPS)), file=out)
        return len(GAPS)
    print("", file=out)
    print("=" * 70, file=out)
    print("%d CLAIM(S) THIS PROJECT HAS NOT EXERCISED" % len(GAPS), file=out)
    print("=" * 70, file=out)
    print("Not defects. Things believed and never tested - a counter reading "
          "zero", file=out)
    print("because nothing pushed it is the shape that has shipped here "
          "before.", file=out)
    for g in GAPS:
        print("", file=out)
        print("  %s" % g["key"], file=out)
        print("    claims:   %s" % g["claim"], file=out)
        print("    but:      %s" % g["why"], file=out)
        print("    exercise: %s" % g["exercise"], file=out)
    print("", file=out)
    print("Closing one means removing its entry here and dating the "
          "measurement", file=out)
    print("in docs/MEASURED.md. An entry that is done and still here is the "
          "rot", file=out)
    print("this module exists to avoid.", file=out)
    return len(GAPS)


def selftest():
    checks = []

    def check(cond, what):
        checks.append((what, cond))

    keys = [g["key"] for g in GAPS]
    check(len(keys) == len(set(keys)), "every key is unique")
    check(all(g["key"] and g["key"] == g["key"].strip() for g in GAPS),
          "no key is blank or padded")

    for g in GAPS:
        for field in ("claim", "why", "exercise"):
            check(bool(g.get(field)),
                  "%s states its %s" % (g["key"], field))

    # AN ENTRY MAY NOT CLAIM TO BE CLOSED. The whole failure this replaces was
    # a document full of items marked done that nobody removed, so a gap that
    # says it is finished is refused rather than displayed.
    #
    # ==================================================================
    # MATCHED ON WHOLE WORDS, BECAUSE A SUBSTRING FIRED ON `abandoned`.
    # ==================================================================
    #
    # This tested `c in blob`, so "done" matched inside "abandoned" and
    # refused an entry on 2026-12-05 that said nothing about being closed.
    # `condone` and `pardoned` are the same shape, and so is `prefixed` for
    # "fixed". This module is printed by the gate that must pass before every
    # flash, and the recorded lesson about a gate that fires on correct work
    # is that people learn to skip past it - which costs the control, not the
    # entry.
    closed = ("closed", "done", "fixed", "verified", "exercised 20",
              "no longer")
    for g in GAPS:
        blob = (g["claim"] + " " + g["why"] + " " + g["exercise"]).lower()
        hit = [c for c in closed
               if re.search(r"\b" + re.escape(c) + r"\b", blob)]
        check(not hit,
              "%s does not describe itself as closed%s"
              % (g["key"], (" (found %r)" % hit[0]) if hit else ""))

    # AND IT MUST STILL FIRE. A narrowed check is exactly the edit that can
    # turn a gate off silently, so the words are planted here and the
    # substring case is asserted NOT to fire.
    for word in closed:
        planted = "this one is %s now" % word
        check(bool(re.search(r"\b" + re.escape(word) + r"\b", planted)),
              "a planted %r is still refused" % word)
    check(not re.search(r"\bdone\b", "an abandoned exchange"),
          "and `abandoned` is not read as `done`")
    check(not re.search(r"\bfixed\b", "a prefixed value"),
          "and `prefixed` is not read as `fixed`")

    # And the report has to actually name them, because a reporter that
    # prints a count and no names is how a list stops being read.
    import io
    buf = io.StringIO()
    n = report(buf, quiet=False)
    text = buf.getvalue()
    check(n == len(GAPS), "the report counts every gap")
    check(all(g["key"] in text for g in GAPS),
          "and names every one of them")
    check("NOT EXERCISED" in text, "and says plainly what they are")

    buf = io.StringIO()
    report(buf, quiet=True)
    check(all(g["key"] in buf.getvalue() for g in GAPS),
          "the quiet form still names them, because a count alone is "
          "ignorable")

    bad = 0
    for what, ok in checks:
        if not ok:
            print("  FAILED    %s" % what)
            bad += 1
    print("")
    print("selftest: %d of %d checks passed" % (len(checks) - bad,
                                                len(checks)))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(
        description="Name the claims this project has not exercised. "
                    "Called by tools/linkcheck.py, which is the gate that "
                    "must pass before any flash.")
    ap.add_argument("--quiet", action="store_true",
                    help="one line, still naming each key")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    report(quiet=args.quiet)
    # ZERO EITHER WAY. A gap is not a failure - it is a thing not yet done,
    # and a gate that refused the flash for one would be bypassed on the
    # first flash anyone actually needed. It is loud, not blocking.
    return 0


if __name__ == "__main__":
    sys.exit(main())
