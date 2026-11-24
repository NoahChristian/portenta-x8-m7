#!/usr/bin/env python3
"""Prove the host client, on this machine, with no board attached.

    python tools/test_x8link.py

THE DEVICE IN THESE TESTS IS NOT A MOCK OF THE PROTOCOL. It encodes and
decodes real frames with the real codec, and the identity report it serves is
the BYTES THE FIRMWARE ACTUALLY EMITTED, captured from a run on a simulated
Cortex-M into tests/linkframe/reports.txt. Only the wire is simulated.

That matters because the alternative - a hand-written report in this file -
would be a third implementation of the format, agreeing with the test author
rather than with the firmware. The captured fixture cannot drift without the
firmware's own output changing.

WHAT IS CHECKED, and the refusals are the point:

  * a granted identity exchange parses, and the token is the registered one
  * a REFUSED one raises rather than proceeding - a host that keeps talking
    after a major mismatch is guessing at field positions
  * an unknown verb, and a denied verb, are reported by name
  * a reply carrying someone else's sequence byte is NOT believed
  * a corrupted frame on the wire is not accepted as an answer
"""

import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "shared"))

import linkframe as lf      # noqa: E402
import x8link               # noqa: E402
import whoami as wp         # noqa: E402

REPORTS = REPO / "tests" / "linkframe" / "reports.txt"

_failures = []
_checks = 0
_refusals = 0


def check(cond, name, is_refusal=False):
    global _checks, _refusals
    _checks += 1
    if is_refusal:
        _refusals += 1
    if not cond:
        _failures.append(name)


def load_reports():
    """The granted and refused reports, exactly as the firmware emitted them."""
    if not REPORTS.is_file():
        # Absent evidence is a failure, not a skip.
        return None, None
    granted, refusal, mode = [], [], None
    for line in REPORTS.read_text(encoding="utf-8").splitlines():
        if line.startswith("REPORT-BEGIN"):
            mode = "g"
            continue
        if line.startswith("REFUSAL-BEGIN"):
            mode = "r"
            continue
        if line.startswith(("REPORT-END", "REFUSAL-END")):
            mode = None
            continue
        if mode == "g":
            granted.append(line)
        elif mode == "r":
            refusal.append(line)
    return ("\n".join(granted) + "\n" if granted else None,
            "\n".join(refusal) + "\n" if refusal else None)


class SimDevice:
    """A device that speaks the real frame format.

    corrupt      flip a byte in every reply, to test the client's rejection
    wrong_seq    answer with a sequence byte nobody asked for
    """

    def __init__(self, granted, refusal, corrupt=False, wrong_seq=False,
                 deny=False, unknown=False):
        self.granted = granted
        self.refusal = refusal
        self.corrupt = corrupt
        self.wrong_seq = wrong_seq
        self.deny = deny
        self.unknown = unknown
        self.decoder = lf.Decoder(known_types={x8link.T_REQUEST})

    def exchange(self, data):
        out = bytearray()
        for ftype, payload in self.decoder.feed(data):
            if ftype != x8link.T_REQUEST or len(payload) < 2:
                continue
            verb, seq = payload[0], payload[1]
            args = payload[2:]

            if self.unknown:
                status, body = x8link.S_UNKNOWN, b"no such verb on this build"
            elif self.deny:
                status, body = x8link.S_DENIED, b"not authorized"
            elif verb == x8link.V_WHOAMI:
                asked = args[0] if len(args) == 1 else 1
                text = self.granted if asked == 1 else self.refusal
                status, body = x8link.S_OK, text.encode()
            else:
                status, body = x8link.S_UNKNOWN, b"unknown"

            if self.wrong_seq:
                seq = (seq + 7) & 0xFF
            frame = bytearray(lf.encode(x8link.T_REPLY,
                                        bytes([verb, seq, status]) + body))
            if self.corrupt:
                frame[-1] ^= 0xFF
            out += frame
        return bytes(out)


def client_for(**kw):
    granted, refusal = load_reports()
    if granted is None:
        return None, None
    dev = SimDevice(granted, refusal, **kw)
    return x8link.Client(x8link.Loopback(dev), timeout=0.5), dev


def test_fixture_present():
    granted, refusal = load_reports()
    check(granted is not None,
          "the captured firmware report fixture exists - without it nothing "
          "below checked anything, which is not a pass")
    check(refusal is not None, "the captured refusal fixture exists")
    if granted:
        check("portenta-x8" in granted, "the fixture carries a registered token")
        check(len(refusal.strip().splitlines()) == 2,
              "the captured refusal is exactly the two preamble lines")


def test_granted():
    c, _ = client_for()
    if c is None:
        return
    report = c.whoami()
    check(report.major == 1, "the report declares major 1")
    check(report.refusal is False, "a granted report is not a refusal")
    fields = c.fields()
    check("appid" in fields, "the appid field is present")
    check("portenta-x8" in fields.get("appid", ""),
          "the appid carries the registered token")
    check("board" in fields and "attest" in fields,
          "the required fields came through")
    check(fields.get("link") == "x8h7 byte pipe, framed",
          "this project's own extra field came through")


def test_refusal_is_fatal():
    """A host that proceeds after a major mismatch is guessing at positions."""
    c, _ = client_for()
    if c is None:
        return
    try:
        c.whoami(requested_major=99)
        check(False, "MUST RAISE on a refused major", True)
    except x8link.MajorMismatch as exc:
        check(True, "MUST RAISE on a refused major", True)
        check("speaks" in str(exc) or "1" in str(exc),
              "the refusal message says what the far end does speak")
    except x8link.LinkError as exc:
        check(False, "refusal raised the wrong error type: %s" % exc, True)


def test_unknown_verb():
    c, _ = client_for(unknown=True)
    if c is None:
        return
    try:
        c.whoami()
        check(False, "MUST RAISE when the verb is not known to the device", True)
    except x8link.LinkError as exc:
        check("no such verb" in str(exc),
              "an unknown verb is reported by name, not as a timeout", True)


def test_denied_verb():
    c, _ = client_for(deny=True)
    if c is None:
        return
    try:
        c.whoami()
        check(False, "MUST RAISE when the device denies the verb", True)
    except x8link.LinkError as exc:
        check("not authorized" in str(exc),
              "a denial is reported as a denial", True)


def test_wrong_sequence_not_believed():
    """A reply to a question we did not ask must not be taken as the answer."""
    c, _ = client_for(wrong_seq=True)
    if c is None:
        return
    try:
        c.whoami()
        check(False, "MUST NOT accept a reply with someone else's sequence", True)
    except x8link.LinkError as exc:
        check("no reply" in str(exc),
              "a mismatched sequence times out rather than being believed", True)


def test_corrupt_frame_not_accepted():
    c, dev = client_for(corrupt=True)
    if c is None:
        return
    try:
        c.whoami()
        check(False, "MUST NOT accept a corrupted reply frame", True)
    except x8link.LinkError as exc:
        check("no reply" in str(exc), "a corrupted reply is not an answer", True)
        check(c.decoder.stats.crc_errors >= 1,
              "the corrupted frame was counted as a check-field error")


def test_constants_agree_with_firmware():
    check(x8link.selftest() == 0,
          "the client's constants agree with shared/linkverb.h")


def main():
    for fn in (test_fixture_present, test_granted, test_refusal_is_fatal,
               test_unknown_verb, test_denied_verb,
               test_wrong_sequence_not_believed,
               test_corrupt_frame_not_accepted,
               test_constants_agree_with_firmware):
        fn()

    print("")
    for name in _failures:
        print("FAIL  %s" % name)
    print("# %d check(s), %d failure(s); %d are refusals the client must make"
          % (_checks, len(_failures), _refusals))
    print("# RESULT %s" % ("pass" if not _failures else "FAIL"))
    return 1 if _failures else 0


if __name__ == "__main__":
    sys.exit(main())
