#!/usr/bin/env python3
"""Prove the frame library, on the host, with no hardware attached.

    python tools/test_linkframe.py

TWO KINDS OF CHECK, AND THE FIRST IS THE ONE THAT MATTERS MOST.

  AGREEMENT. The host implementation is checked byte for byte against vectors
  emitted by the C implementation, captured in tests/linkframe/vectors.txt by
  running it on a simulated Cortex-M. Two implementations of one wire format
  is the real risk here: both can pass their own tests and still disagree, and
  the disagreement then appears as a corrupt frame reported by whichever end
  is not being debugged. This is the check that catches that.

  BEHAVIOR. Truncation, a corrupted check field, an unknown type and a
  mid-frame resynchronization - the four cases the plan names - plus illegal
  lengths and the boundary either side of the extended-length escape.

MANY OF THESE EXIST ONLY TO SHOW THE PARSER STILL REFUSES THINGS, and they are
marked. A frame library tested only with good frames has been tested with the
one input nobody doubted.

Exits non-zero on any failure, so it is usable as a gate.
"""

import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import linkframe as lf  # noqa: E402

VECTORS = HERE.parent / "tests" / "linkframe" / "vectors.txt"

_failures = []
_checks = 0
_fires = 0


def check(cond, name, must_reject=False):
    global _checks, _fires
    _checks += 1
    if must_reject:
        _fires += 1
    if not cond:
        _failures.append(name)


# ---------------------------------------------------------------- agreement

def test_agreement():
    """Byte-for-byte against what the C implementation actually produced."""
    if not VECTORS.is_file():
        # A missing vector file is a FAILURE, not a skip. Silently passing
        # because the evidence is absent is the worst outcome available.
        check(False, "tests/linkframe/vectors.txt is missing - the agreement "
                     "check could not run, which is not a pass")
        return

    seen = 0
    for line in VECTORS.read_text(encoding="utf-8").splitlines():
        parts = line.split()
        if not parts:
            continue
        if parts[0] == "CRC-CHECK":
            check(lf.crc16(b"123456789") == int(parts[1], 16),
                  "checksum agrees with the C implementation's check value")
            continue
        if parts[0] != "VECTOR":
            continue

        # Pipe-delimited fields, space-separated bytes:
        #   VECTOR <type> <len> | <payload bytes> | <frame bytes>
        # The spaces are deliberate - see the note in the emitting code. They
        # also make an empty payload unambiguous instead of a collapsed run
        # of whitespace.
        fields = line.split("|")
        if len(fields) != 3:
            check(False, "malformed vector line: %r" % line)
            continue

        head = fields[0].split()
        ftype, plen = head[1], head[2]
        payload = bytes.fromhex(fields[1].replace(" ", ""))
        expected = bytes.fromhex(fields[2].replace(" ", ""))
        check(len(payload) == int(plen),
              "vector payload length field matches its hex (type %s)" % ftype)
        got = lf.encode(int(ftype, 16), payload)
        check(got == expected,
              "host encoder matches C byte for byte: type %s, %s-byte payload"
              % (ftype, plen))
        # And the host decoder must accept what the C encoder produced.
        dec = lf.Decoder(known_types={int(ftype, 16)})
        frames = dec.feed(expected)
        check(frames == [(int(ftype, 16), payload)],
              "host decoder accepts the C encoder's frame: type %s" % ftype)
        seen += 1

    check(seen >= 6, "at least six vectors were compared (found %d)" % seen)


# ----------------------------------------------------------------- behavior

def test_roundtrip():
    for ftype, payload in [(0x01, b""), (0x01, b"hello"), (0x7E, b"xyz"),
                           (0x02, bytes(range(256)) * 2)]:
        if len(payload) > lf.MAX_PAYLOAD:
            payload = payload[:lf.MAX_PAYLOAD]
        dec = lf.Decoder(known_types={ftype})
        got = dec.feed(lf.encode(ftype, payload))
        check(got == [(ftype, payload)],
              "round trip, type 0x%02X, %d bytes" % (ftype, len(payload)))
        check(dec.stats.crc_errors == 0 and dec.stats.resyncs == 0,
              "round trip leaves clean counters, type 0x%02X" % ftype)


def test_byte_at_a_time():
    frame = lf.encode(0x01, b"dribble")
    dec = lf.Decoder(known_types={0x01})
    out = []
    for i in range(len(frame)):
        out += dec.feed(frame[i:i + 1])
    check(out == [(0x01, b"dribble")], "reassembled from single bytes")


def test_length_boundary():
    """254 and 255 bytes - either side of the escape. The likeliest divergence."""
    short = bytes(range(254))
    ext = bytes(range(255))
    fs = lf.encode(0x02, short)
    fe = lf.encode(0x02, ext)
    check(len(fs) == lf.OVERHEAD_SHORT + 254, "254 bytes uses the short form")
    check(fs[3] == 254, "254 bytes writes the length inline")
    check(len(fe) == lf.OVERHEAD_EXT + 255, "255 bytes uses the extended form")
    check(fe[3] == lf.LEN_ESCAPE, "255 bytes writes the escape")
    check(fe[4] == 255 and fe[5] == 0, "extended length is little-endian")
    for payload, frame in ((short, fs), (ext, fe)):
        dec = lf.Decoder(known_types={0x02})
        check(dec.feed(frame) == [(0x02, payload)],
              "%d-byte payload round trips" % len(payload))


def test_max_payload():
    payload = bytes(i & 0xFF for i in range(lf.MAX_PAYLOAD))
    frame = lf.encode(0x03, payload)
    check(len(frame) == lf.MAX_FRAME, "the largest frame is exactly the cap")
    dec = lf.Decoder(known_types={0x03})
    check(dec.feed(frame) == [(0x03, payload)], "the largest payload round trips")


def test_reject_too_long():
    try:
        lf.encode(0x01, b"x" * (lf.MAX_PAYLOAD + 1))
        check(False, "MUST REJECT a payload one byte past the cap", True)
    except lf.FrameError:
        check(True, "MUST REJECT a payload one byte past the cap", True)


def test_reject_truncation():
    frame = lf.encode(0x01, b"hello")
    dec = lf.Decoder(known_types={0x01})
    check(dec.feed(frame[:-1]) == [],
          "MUST REJECT: a truncated frame is not delivered", True)
    check(dec.stats.frames == 0, "a truncated frame is not counted as a frame")
    # The idle report, not a reboot, is what frees the parser.
    dec.idle()
    check(dec.stats.timeouts == 1, "an idle report abandons the partial frame")
    check(dec.stats.dropped_bytes == len(frame) - 1,
          "the abandoned bytes are counted")
    check(dec.feed(frame) == [(0x01, b"hello")],
          "the next good frame arrives after a timeout")


def test_reject_bad_crc():
    frame = bytearray(lf.encode(0x01, b"hello"))
    frame[-1] ^= 0xFF
    dec = lf.Decoder(known_types={0x01})
    check(dec.feed(bytes(frame)) == [],
          "MUST REJECT: a corrupted check field is not delivered", True)
    check(dec.stats.crc_errors >= 1, "a corrupted check field is counted")

    frame = bytearray(lf.encode(0x01, b"hello"))
    frame[5] ^= 0x01
    dec = lf.Decoder(known_types={0x01})
    check(dec.feed(bytes(frame)) == [],
          "MUST REJECT: a one-bit payload flip is caught", True)


def test_crc_policy():
    """All three policies, against a good frame and a corrupted one.

    THE GOOD FRAME MUST SURVIVE ALL THREE, which is what says the policies
    interoperate: the sender always writes the field, so every combination
    of the two ends' settings carries data. The corrupted frame is what says
    each policy does something different.

    These mirror the cases in shared/linkframe_selftest.c one for one, so a
    disagreement between the two implementations shows up as one of them
    failing rather than as a silent difference in behavior on the wire.
    """
    good = lf.encode(0x01, b"payload")

    for policy, delivered, errors in (
            (lf.CRC_MANDATORY, 0, 1),
            (lf.CRC_OPTIONAL, 1, 1),
            (lf.CRC_IGNORED, 1, 0)):
        name = lf.CRC_POLICY_NAMES[policy]

        dec = lf.Decoder(known_types={0x01}, crc_policy=policy)
        check(len(dec.feed(good)) == 1,
              "a good frame is delivered under %s" % name)
        check(dec.stats.crc_errors == 0,
              "and counts no error under %s" % name)

        bad = bytearray(good)
        bad[-3] ^= 0x01            # a payload byte, so the field disagrees
        dec = lf.Decoder(known_types={0x01}, crc_policy=policy)
        got = dec.feed(bytes(bad))
        check(len(got) == delivered,
              "a corrupted frame is delivered %d time(s) under %s"
              % (delivered, name), policy == lf.CRC_MANDATORY)
        check(dec.stats.crc_errors == errors,
              "the disagreement is counted %d time(s) under %s"
              % (errors, name))

    # The two counters that say WHY a frame was delivered.
    bad = bytearray(good)
    bad[-3] ^= 0x01
    dec = lf.Decoder(known_types={0x01}, crc_policy=lf.CRC_OPTIONAL)
    dec.feed(bytes(bad))
    check(dec.stats.crc_accepted_bad == 1,
          "optional records what it accepted anyway")
    check(dec.stats.crc_unchecked == 0,
          "and does not claim it skipped the check")

    dec = lf.Decoder(known_types={0x01}, crc_policy=lf.CRC_IGNORED)
    dec.feed(bytes(bad))
    check(dec.stats.crc_unchecked == 1,
          "ignored records that it did not look")
    check(dec.stats.crc_accepted_bad == 0,
          "and does not claim it accepted a bad one")

    # An unknown value must be refused, in both directions.
    dec = lf.Decoder(known_types={0x01})
    check(dec.crc_policy == lf.CRC_MANDATORY,
          "the default policy is mandatory")
    check(dec.set_crc_policy(7) is False,
          "MUST REJECT: an unknown policy is refused by the setter", True)
    check(dec.crc_policy == lf.CRC_MANDATORY,
          "and the refusal leaves the old one in force")
    try:
        lf.Decoder(crc_policy=7)
        check(False, "MUST REJECT: an unknown policy is refused at "
                     "construction", True)
    except lf.FrameError:
        check(True, "MUST REJECT: an unknown policy is refused at "
                    "construction", True)


def test_unknown_type_delivered_and_counted():
    dec = lf.Decoder(known_types={0x01})
    got = dec.feed(lf.encode(0x7E, b"xyz"))
    check(got == [(0x7E, b"xyz")],
          "an unknown type is still delivered, because length makes it skippable")
    check(dec.stats.unknown_type == 1, "an unknown type is counted")
    check(dec.stats.frames == 1, "an unknown type is still a valid frame")
    got = dec.feed(lf.encode(0x01, b"ok"))
    check(got == [(0x01, b"ok")], "the stream stays in sync across an unknown type")


def test_resync_after_garbage():
    noise = bytes([0x00, lf.SYNC0, 0x11, lf.SYNC0, lf.SYNC1, 0x01, 0x02,
                   0xDE, 0xAD, 0x00, 0x00])
    dec = lf.Decoder(known_types={0x01})
    got = dec.feed(noise + lf.encode(0x01, b"tail"))
    check(got == [(0x01, b"tail")], "a frame after garbage is still found", True)
    check(dec.stats.resyncs >= 1, "resynchronizing is counted")


def test_frame_nested_in_a_bad_one():
    """The case the one-byte shift exists for. Flushing would lose it."""
    inner = lf.encode(0x01, b"inner")
    outer = bytearray([lf.SYNC0, lf.SYNC1, 0x01, 40])
    outer += inner
    while len(outer) < 4 + 40 + 2:
        outer.append(0x00)
    dec = lf.Decoder(known_types={0x01})
    got = dec.feed(bytes(outer))
    check((0x01, b"inner") in got,
          "MUST FIND a good frame nested inside a rejected one", True)
    check(dec.stats.crc_errors >= 1, "the enclosing bad frame was rejected")


def test_reject_illegal_extended_length():
    """A length that fits the short form must not use the extended one."""
    head = bytes([0x01, lf.LEN_ESCAPE, 0x02, 0x00])
    payload = bytes([0xAA, 0xBB])
    crc = lf.crc16(head + payload)
    frame = bytes([lf.SYNC0, lf.SYNC1]) + head + payload + bytes([crc & 0xFF, crc >> 8])
    dec = lf.Decoder(known_types={0x01})
    check(dec.feed(frame) == [],
          "MUST REJECT an extended length that fits the short form", True)
    check(dec.stats.bad_length >= 1, "the illegal length is counted")


def test_back_to_back():
    dec = lf.Decoder(known_types={0x01})
    got = dec.feed(lf.encode(0x01, b"one") + lf.encode(0x01, b"two"))
    check(got == [(0x01, b"one"), (0x01, b"two")],
          "two frames in one feed both arrive")


def main():
    for fn in (test_agreement, test_roundtrip, test_byte_at_a_time,
               test_length_boundary, test_max_payload, test_reject_too_long,
               test_reject_truncation, test_reject_bad_crc,
               test_crc_policy,
               test_unknown_type_delivered_and_counted,
               test_resync_after_garbage, test_frame_nested_in_a_bad_one,
               test_reject_illegal_extended_length, test_back_to_back):
        fn()

    print("")
    for name in _failures:
        print("FAIL  %s" % name)
    print("# %d check(s), %d failure(s); %d exist only to show it still refuses"
          % (_checks, len(_failures), _fires))
    print("# RESULT %s" % ("pass" if not _failures else "FAIL"))
    return 1 if _failures else 0


if __name__ == "__main__":
    sys.exit(main())
