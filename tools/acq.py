#!/usr/bin/env python3
"""acq - the host and Linux-side reader for acquisition blocks.

MIRROR, NOT REFERENCE. shared/acq.{c,h} is the reference and compiles for the
Linux side too, so production code there should link that object. This exists
for host tooling, where linking C is friction.

tools/test_acq.py checks this against blocks the C implementation actually
encoded, captured in tests/linkframe/blocks.txt. A disagreement is therefore a
test failure here rather than a block that one end reads differently from the
other.

THE COUNTS IN A BLOCK ARE INPUT. A block arrives over a link from firmware
that may be a different version, so the set and channel counts are checked
against what this build will accept BEFORE they are used to size anything. The
invariants the format rests on are documented once, in shared/acq.h.
"""

import struct

# The bound is on samples, not channels times sets: see shared/acq.h, where
# the same three numbers are defined and the reason is written down.
MAX_CHANNELS = 8
MAX_SETS = 48
MAX_SAMPLES = 192
HDR_BYTES = 16


def sets_for(channels):
    """The most sets a block of `channels` can hold."""
    return min(MAX_SAMPLES // channels, MAX_SETS)

F_GOOD = 0x00
F_FILLED = 0x01
F_CLIPPED = 0x02
F_SUSPECT = 0x04

FLAG_NAMES = ((F_FILLED, "filled"), (F_CLIPPED, "clipped"),
              (F_SUSPECT, "suspect"))


class BlockError(Exception):
    """A block that cannot be trusted. Never a partially decoded one."""


def flag_text(flag):
    if flag == F_GOOD:
        return "good"
    names = [name for bit, name in FLAG_NAMES if flag & bit]
    unknown = flag & ~(F_FILLED | F_CLIPPED | F_SUSPECT)
    if unknown:
        # An unrecognized provenance bit is reported, not dropped. A newer
        # firmware marking samples in a way this build does not understand
        # must not have that marking silently become "good".
        names.append("unknown:0x%02X" % unknown)
    return "+".join(names)


class Block(object):
    __slots__ = ("t_start_us", "interval_us", "sets", "channels", "reserved",
                 "sample", "flag")

    def __init__(self):
        self.t_start_us = 0
        self.interval_us = 0
        self.sets = 0
        self.channels = 0
        self.reserved = 0
        self.sample = []     # flat, interleaved by set
        self.flag = []

    def set_values(self, index):
        """The channel values of one sample set."""
        base = index * self.channels
        return self.sample[base:base + self.channels]

    def channel(self, ch):
        """One channel across the whole block."""
        return [self.sample[i * self.channels + ch] for i in range(self.sets)]

    def good_sets(self):
        return sum(1 for f in self.flag if f == F_GOOD)

    def filled_sets(self):
        return sum(1 for f in self.flag if f & F_FILLED)

    def __repr__(self):
        return ("Block(t_start_us=%d, interval_us=%d, sets=%d, channels=%d, "
                "filled=%d)" % (self.t_start_us, self.interval_us, self.sets,
                                self.channels, self.filled_sets()))


def encoded_size(sets, channels):
    return HDR_BYTES + sets * channels * 4 + sets


def encode(block):
    out = bytearray()
    out += struct.pack("<QIHBB", block.t_start_us, block.interval_us,
                       block.sets, block.channels, block.reserved)
    for v in block.sample:
        out += struct.pack("<i", v)
    out += bytes(block.flag)
    return bytes(out)


def decode(data):
    data = bytes(data)
    if len(data) < HDR_BYTES:
        raise BlockError("%d bytes is too short to hold a block header (%d)"
                         % (len(data), HDR_BYTES))

    t_start, interval, sets, channels, reserved = struct.unpack_from(
        "<QIHBB", data, 0)

    # Bounds before arithmetic. A count trusted without a bound is not a
    # count; it is whatever the sender decided this reader should allocate.
    if channels == 0 or channels > MAX_CHANNELS:
        raise BlockError("channel count %d is outside 1..%d"
                         % (channels, MAX_CHANNELS))
    if sets > MAX_SETS:
        raise BlockError("set count %d exceeds the %d this build accepts"
                         % (sets, MAX_SETS))
    if sets * channels > MAX_SAMPLES:
        raise BlockError("%d sets x %d channels is %d samples, past the %d "
                         "this build accepts" % (sets, channels,
                                                 sets * channels, MAX_SAMPLES))

    need = encoded_size(sets, channels)
    if len(data) < need:
        raise BlockError("block claims %d sets x %d channels, needing %d bytes, "
                         "but only %d arrived" % (sets, channels, need, len(data)))

    b = Block()
    b.t_start_us = t_start
    b.interval_us = interval
    b.sets = sets
    b.channels = channels
    b.reserved = reserved

    n = HDR_BYTES
    count = sets * channels
    b.sample = list(struct.unpack_from("<%di" % count, data, n)) if count else []
    n += count * 4
    b.flag = list(data[n:n + sets])
    return b


def describe(block):
    """A readable rendering, for a console or a capture."""
    lines = ["t_start %d us   interval %d us   %d set(s) x %d channel(s)"
             % (block.t_start_us, block.interval_us, block.sets, block.channels)]
    if block.interval_us and block.sets:
        lines.append("  mean set spacing %.1f us"
                     % (block.interval_us / float(block.sets)))
    lines.append("  provenance: %d good, %d filled"
                 % (block.good_sets(), block.filled_sets()))
    for i in range(block.sets):
        lines.append("  [%2d] %-18s %s"
                     % (i, flag_text(block.flag[i]),
                        " ".join("%11d" % v for v in block.set_values(i))))
    return "\n".join(lines)
