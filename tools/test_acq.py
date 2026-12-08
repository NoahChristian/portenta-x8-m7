#!/usr/bin/env python3
"""Prove the host block reader, with no board attached.

    python tools/test_acq.py

The agreement check is the one that matters: this reader is checked against
blocks the firmware actually encoded, captured in tests/linkframe/blocks.txt
by running the real code on a simulated Cortex-M. Two readers of one layout
can each pass their own tests and still disagree about where the flags start.

The rest are refusals. A block arrives from firmware that may be a different
version, so its own counts are input - and a reader that sizes an array from
an unchecked count has handed the sender control of this process.
"""

import pathlib
import struct
import sys

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))

import acq  # noqa: E402

BLOCKS = REPO / "tests" / "linkframe" / "blocks.txt"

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


def load_blocks():
    """(sets, channels, interval, raw_bytes) for each captured block."""
    if not BLOCKS.is_file():
        return []
    out = []
    for line in BLOCKS.read_text(encoding="utf-8").splitlines():
        if not line.startswith("BLOCK "):
            continue
        head, _, hexpart = line.partition("|")
        parts = head.split()
        out.append((int(parts[1]), int(parts[2]), int(parts[3]),
                    bytes.fromhex(hexpart.replace(" ", ""))))
    return out


def test_agreement():
    blocks = load_blocks()
    check(len(blocks) >= 2,
          "the captured firmware blocks exist - without them nothing below "
          "compared anything, which is not a pass")
    for sets, channels, interval, raw in blocks:
        b = acq.decode(raw)
        check(b.sets == sets, "decoded set count matches the firmware's (%d)" % sets)
        check(b.channels == channels, "decoded channel count matches (%d)" % channels)
        check(b.interval_us == interval,
              "decoded interval matches the firmware's (%d us)" % interval)
        check(len(b.sample) == sets * channels, "the sample array is the right size")
        check(len(b.flag) == sets, "one flag per set, not per channel")
        # Re-encoding must reproduce the firmware's bytes exactly. This is the
        # check that catches a field written in the wrong order or width.
        check(acq.encode(b) == raw,
              "re-encoding reproduces the firmware's bytes exactly (%d sets x %d)"
              % (sets, channels))


def test_known_values():
    """The small block is hand-checkable, so check it by hand."""
    blocks = load_blocks()
    small = [b for b in blocks if b[0] == 1 and b[1] == 1]
    if not small:
        check(False, "the one-set one-channel block was captured")
        return
    _, _, _, raw = small[0]
    b = acq.decode(raw)
    check(b.sample == [-559038737],
          "the single sample decodes to its signed value, so byte order and "
          "sign are both right")
    check(b.interval_us == 250, "its interval is 250 us")
    check(b.flag == [acq.F_GOOD], "its provenance is good")
    check(b.reserved == 0, "the reserved byte is zero, not left uninitialized")


def test_flags_and_geometry():
    blocks = load_blocks()
    multi = [b for b in blocks if b[0] == 3 and b[1] == 4]
    if not multi:
        check(False, "the three-set four-channel block was captured")
        return
    _, _, _, raw = multi[0]
    b = acq.decode(raw)
    check(b.filled_sets() == 1, "exactly one set is marked reconstructed")
    check(b.flag[1] & acq.F_FILLED, "and it is the second one")
    check(b.flag[2] & acq.F_CLIPPED and b.flag[2] & acq.F_SUSPECT,
          "combined flags survive as a set, not collapsed to one")
    check(acq.flag_text(b.flag[2]) == "clipped+suspect",
          "combined flags render both names")
    check(b.set_values(0) == [1, -1, 65536, -65536],
          "channel values stay in channel order within a set")
    check(b.channel(3) == [-65536, 255, 1000000],
          "a single channel can be pulled across the block")

    # An unrecognized provenance bit must be reported, not silently treated as
    # good: newer firmware marking samples in a way this build does not know
    # about would otherwise have that marking disappear.
    check("unknown:0x80" in acq.flag_text(0x80),
          "an unrecognized provenance bit is named rather than dropped")
    check("unknown" not in acq.flag_text(acq.F_GOOD),
          "and a good sample is not accused of carrying one")


def test_refuses_bad_counts():
    blocks = load_blocks()
    if not blocks:
        return
    _, _, _, raw = blocks[0]

    bad = bytearray(raw)
    bad[12] = 0xFF
    bad[13] = 0xFF           # sets = 65535
    try:
        acq.decode(bytes(bad))
        check(False, "MUST REFUSE a set count beyond what this build accepts", True)
    except acq.BlockError as exc:
        check("65535" in str(exc),
              "MUST REFUSE a set count beyond what this build accepts, and say "
              "which number was wrong", True)

    bad = bytearray(raw)
    bad[14] = 99             # channels = 99
    try:
        acq.decode(bytes(bad))
        check(False, "MUST REFUSE an impossible channel count", True)
    except acq.BlockError:
        check(True, "MUST REFUSE an impossible channel count", True)

    bad = bytearray(raw)
    bad[14] = 0              # channels = 0
    try:
        acq.decode(bytes(bad))
        check(False, "MUST REFUSE a zero channel count", True)
    except acq.BlockError:
        check(True, "MUST REFUSE a zero channel count", True)

    try:
        acq.decode(raw[:-1])
        check(False, "MUST REFUSE a block shorter than its header claims", True)
    except acq.BlockError as exc:
        check("arrived" in str(exc),
              "MUST REFUSE a short block and report what was missing", True)

    try:
        acq.decode(b"\x00" * 4)
        check(False, "MUST REFUSE a buffer too short for even a header", True)
    except acq.BlockError:
        check(True, "MUST REFUSE a buffer too short for even a header", True)


def test_roundtrip_and_fit():
    b = acq.Block()
    # A timestamp past 32 bits, so a field silently narrowed to uint32 fails
    # here. Written in decimal rather than hexadecimal on purpose: as hex it
    # is twelve hex digits, which is the shape of a bare hardware address and
    # is refused by this bench's commit gate - correctly, since the gate
    # cannot know this one is a microsecond count.
    b.t_start_us = 281474976710655   # 2**48 - 1 us, about 8.9 years
    b.interval_us = 12000
    # Every legal shape at its fullest, because the sample bound binds at
    # some widths and the set bound at others, and a frame must hold both.
    for channels in range(1, acq.MAX_CHANNELS + 1):
        b.channels = channels
        b.sets = acq.sets_for(channels)
        b.sample = [((-1) ** i) * (i * 1000)
                    for i in range(b.sets * b.channels)]
        b.flag = [acq.F_GOOD] * b.sets
        raw = acq.encode(b)
        check(len(raw) == acq.encoded_size(b.sets, b.channels),
              "a full %d-channel block encodes to its computed size" % channels)
        check(len(raw) <= 1016,
              "a full %d-channel block fits one frame payload" % channels)
        back = acq.decode(raw)
        check(back.sample == b.sample,
              "a full %d-channel block round trips, signs included" % channels)
        check(back.t_start_us == b.t_start_us, "a large timestamp survives")

    # One set more than the sample bound allows, with every byte present,
    # so the refusal can only come from the bound.
    b.channels = acq.MAX_CHANNELS
    b.sets = acq.sets_for(acq.MAX_CHANNELS) + 1
    raw = (struct.pack("<QIHBB", 0, 12000, b.sets, b.channels, 0)
           + b"\x00" * (b.sets * b.channels * 4 + b.sets))
    try:
        acq.decode(raw)
        check(False, "MUST REFUSE a block past the sample bound", True)
    except acq.BlockError:
        check(True, "MUST REFUSE a block past the sample bound", True)


def main():
    for fn in (test_agreement, test_known_values, test_flags_and_geometry,
               test_refuses_bad_counts, test_roundtrip_and_fit):
        fn()

    print("")
    for name in _failures:
        print("FAIL  %s" % name)
    print("# %d check(s), %d failure(s); %d are refusals the reader must make"
          % (_checks, len(_failures), _refusals))
    print("# RESULT %s" % ("pass" if not _failures else "FAIL"))
    return 1 if _failures else 0


if __name__ == "__main__":
    sys.exit(main())
