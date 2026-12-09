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
    # CLOSED 2026-12-06. `nss-interrupt-per-word` lived here: the
    # slave-select interrupt could not see what it was named for, because
    # the controller negates chip select once per word by configuration.
    # The entry's own exercise was "a build without it either carries the 32
    # MHz rung or refutes this account", and running it REFUTED the account:
    # 32 MHz already carried all nine lengths WITH the handler configured,
    # and the per-word core cost measures 104 cycles in total against the
    # 300 to 900 an edge this entry assumed. The handler is gone either way,
    # since it kept a counter no decision read. Dated in docs/MEASURED.md,
    # 2026-12-06. Left as a comment rather than deleted so the next reader
    # finds the refutation instead of re-deriving the estimate.
    # CLOSED 2026-12-08. `length-gate-one-direction` lived here: the gate
    # read only the driver's check counters and drove only host-to-
    # coprocessor traffic. `tools/linklen.py` now runs a return leg with the
    # counting pattern at every length and fails on the coprocessor's own
    # `check_errors`, `short_exchanges`, `spi_udr` and `size_reverts`. Its
    # first board run passed 9 of 9 lengths in both directions on image
    # `938cba92`, recorded in `length_gate.csv` with `directions` `forward
    # return` and dated in docs/MEASURED.md.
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
    {
        "key": "return-edge-loss-small-lengths",
        "claim": "linklen passes 9 of 9 lengths in both directions on "
                 "firmware 0.2.0",
        "why": "a pass is a draw, and the release does it too. Ten gate "
               "runs at 256 and 512 on each image, 2026-12-08, the "
               "coprocessor reset before each: 0.2.0 (dbca7886) lost a "
               "return leg in 3 runs of 10, 3 legs of 20; the 0.1.12 "
               "release (938cba92) in 6 of 10, 8 legs of 20. Every loss was "
               "exactly one exchange of payload (244 or 500 bytes), with no "
               "check errors, and all 40 forward legs were whole. So it is "
               "not a 0.2.0 regression, and a single passing gate run says "
               "little about these two lengths. Cause not found",
        "exercise": "read the coprocessor's `fill_total` against the last "
                    "exchange it armed, at the end of a failing return leg, "
                    "to tell a fill that was never sent from one the host "
                    "dropped",
    },
    {
        "key": "bcm4-reads-clear-at-boot",
        "claim": "the M7 starts the M4 only when the part has not",
        "why": "the boot record (periph 4, image a1763322 and 37199525, "
               "2026-12-08) gives three readings of SYSCFG UR1 in time "
               "order. Zephyr's start-up read came back SET: hardware "
               "semaphore 4 is locked by the M7 (0x80000300), and soc_m7.c "
               "locks it only on that branch. m4link_init(), after "
               "x8h7_coreclock_init(), read 0x00010000 - BCM7 set, BCM4 "
               "CLEAR - with the SYSCFG clock already on (APB4ENR "
               "0x00010002), and again 1 ms later. Seconds later it reads "
               "0x00010001. So the bit itself reads clear for a while after "
               "start-up; it is not the clock. The boot request it causes "
               "lands on a running core and does nothing",
        "exercise": "read UR1 at several points in main() - before and "
                    "after x8h7_coreclock_init(), and on a timer for the "
                    "first second - to find when it reads clear and when it "
                    "returns; and read FLASH_OPTSR_CUR beside it, which UR1 "
                    "mirrors",
    },
    {
        "key": "can-bit-rate-on-the-wire",
        "claim": "both CAN controllers run at the bit rate the host asks "
                 "for, on a 100 MHz clock from the second loop that a core "
                 "clock trial does not move",
        "why": "`can1` at 500 kbit/s exchanged frames both ways with a "
               "second node, 2026-12-08, with no core clock trial running. "
               "`can0` has no transceiver on this carrier and has never "
               "been on a bus",
        "exercise": "the same `cansend` and `candump` exchange on `can1` "
                    "during a 120 MHz core clock trial; `can0` needs a "
                    "transceiver",
    },
    {
        "key": "serial-port-bytes",
        "claim": "/dev/ttyX0 carries bytes both ways at the configured baud, "
                 "with hardware flow control when asked",
        "why": "bytes are measured (2026-12-08): 20000 of 20000 at 115200 "
               "and 50000 of 50000 at 921600 through a transmit-to-receive "
               "jumper. Hardware flow control has never been asked for",
        "exercise": "request-to-send jumpered to clear-to-send, `stty "
                    "crtscts`, and a write held while clear-to-send is "
                    "forced off",
    },
    {
        "key": "interrupts-reach-the-host",
        "claim": "a pin-expander edge and a clock alarm each raise an "
                 "interrupt the host's modules deliver",
        "why": "pin edges do (2026-12-08, 20 of 20 on PB10). The alarm "
               "cannot be asked for: the host's x8h7_rtc.c has its alarm "
               "operations inside `#if 0`, so `RTC_ALM_SET` returns EINVAL",
        "exercise": "enable the alarm operations in the host's clock module, "
                    "then an alarm a minute ahead through "
                    "`/sys/class/rtc/rtc1/wakealarm`",
    },
    {
        "key": "analog-scale",
        "claim": "each Industrial I/O (IIO) raw value is a 16-bit count of "
                 "the converter's reference span, and input N in the host's "
                 "numbering is the pin the board labels AN",
        "why": "two inputs of eight (2026-12-08, docs/MEASURED.md). A5 "
               "(converter 3) fits 21131.6 counts/V, A0 (converter 1) "
               "21152.6, so 65535 counts is 3.10 V on both, and each reads "
               "on its own host number and no other. Converter 2 and the "
               "mapping of the other six numbers to pins are unchecked. The "
               "host module's `in_voltage_scale` (0.000976562) matches none "
               "of it",
        "exercise": "the same sweep on A1 (converter 2), then 1.000 V on "
                    "each remaining input in turn through `in_voltageN_raw` "
                    "and the `block` verb",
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
