#!/usr/bin/env python3
"""linkframe - the host and Linux-side mirror of shared/linkframe.{c,h}.

THIS IS NOT THE REFERENCE. shared/linkframe.c is, and it compiles for the
Linux side too, so production code there should link that object rather than
import this. This exists because test scripts and bench tooling are written in
Python and linking C from them is friction nobody needs at three in the
morning.

WHAT KEEPS THE TWO HONEST. tools/test_linkframe.py checks this module against
vectors emitted by the C implementation itself, captured in
tests/linkframe/vectors.txt. So a divergence between the two shows up as a
test failure on this machine, rather than as a corrupt frame reported from
whichever end of the link is not being debugged.

The format, the four properties it rests on, and the reasoning are documented
once, in shared/linkframe.h. They are not repeated here, because two copies of
a rationale drift exactly like two copies of a format.
"""

SYNC0 = 0xA5
SYNC1 = 0x5A
LEN_ESCAPE = 0xFF

MAX_FRAME = 1024
# What this end does about the check field. Mirrors enum linkf_crc_policy in
# shared/linkframe.h, value for value, and MANDATORY is zero there for the
# same reason it is the default here.
#
# THE FIELD IS ALWAYS WRITTEN WHEN SENDING, whatever this says. Only the
# receiving side is settable, so all nine combinations of the two ends'
# policies interoperate and there is no pairing to get wrong - unlike the
# exchange length, which both ends must hold identically.
#
# AT `IGNORED` THE FRAMER ALSO LOSES RESYNCHRONIZATION. The check field is
# what rejects a false preamble, so without it any `A5 5A` with a legal
# length is taken as a frame and its bytes consumed. Reasonable on a
# transport that hands over whole frames, as the byte pipe here does; unsafe
# on a byte stream.
CRC_MANDATORY = 0
CRC_OPTIONAL = 1
CRC_IGNORED = 2
CRC_POLICIES = (CRC_MANDATORY, CRC_OPTIONAL, CRC_IGNORED)
CRC_POLICY_NAMES = {CRC_MANDATORY: "mandatory", CRC_OPTIONAL: "optional",
                    CRC_IGNORED: "ignored"}

OVERHEAD_SHORT = 6          # sync(2) type(1) len8(1) crc(2)
OVERHEAD_EXT = 8            # sync(2) type(1) escape(1) len16(2) crc(2)
MAX_PAYLOAD = MAX_FRAME - OVERHEAD_EXT      # 1016
SHORT_MAX = 254             # 0xFF is the escape, so 0xFE is the largest


class FrameError(Exception):
    """A frame that cannot be built. Encoding refuses rather than clamps."""


def crc16(data, crc=0xFFFF):
    """CRC-16/CCITT-FALSE. Check value over b"123456789" is 0x29B1."""
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def encoded_size(payload_len):
    if payload_len <= SHORT_MAX:
        return OVERHEAD_SHORT + payload_len
    return OVERHEAD_EXT + payload_len


def encode(frame_type, payload=b""):
    """Build one frame. Raises rather than truncating or clamping."""
    if not 0 <= frame_type <= 0xFF:
        raise FrameError("frame type %r is not a byte" % (frame_type,))
    payload = bytes(payload)
    if len(payload) > MAX_PAYLOAD:
        raise FrameError("payload of %d bytes exceeds the %d-byte maximum"
                         % (len(payload), MAX_PAYLOAD))

    if len(payload) <= SHORT_MAX:
        head = bytes([frame_type, len(payload)])
    else:
        head = bytes([frame_type, LEN_ESCAPE,
                      len(payload) & 0xFF, (len(payload) >> 8) & 0xFF])

    crc = crc16(head + payload)
    return bytes([SYNC0, SYNC1]) + head + payload + bytes([crc & 0xFF, crc >> 8])


class Stats:
    """Counters mirroring struct linkf_stats, name for name.

    ONE EXCEPTION, AND IT IS DELIBERATELY ABSENT RATHER THAN ZERO. The C
    side carries `compactions`, which counts how often it squeezes its held
    bytes down to make room - it keeps a read offset and moves the remainder
    once per bufferful instead of once per frame. This decoder deletes from
    the front of a bytearray, which has the same semantics in one operation,
    so there is nothing here for that counter to count.

    It is left out instead of present and always zero: reading it raises
    rather than returning a number that would look like "no compactions
    happened". A counter that cannot move is the trap `short_exchanges` fell
    into on the firmware side.
    """

    __slots__ = ("frames", "unknown_type", "crc_errors", "resyncs",
                 "bad_length", "timeouts", "dropped_bytes",
                 "crc_accepted_bad", "crc_unchecked")

    def __init__(self):
        for name in self.__slots__:
            setattr(self, name, 0)

    def __repr__(self):
        return "Stats(%s)" % ", ".join(
            "%s=%d" % (n, getattr(self, n)) for n in self.__slots__)


class Decoder:
    """Streaming decoder. Mirrors struct linkf_rx and parse_front().

    Feed it any chunking, including one byte at a time. Complete frames come
    back from feed() as a list of (type, payload) pairs.

    known_types, if given, is the set of types this consumer understands;
    anything else is delivered anyway - the length makes it skippable and the
    stream must stay in sync - but counted in stats.unknown_type, because
    silence is how a version mismatch hides.
    """

    def __init__(self, known_types=None, crc_policy=None):
        self._buf = bytearray()
        self.stats = Stats()
        self.known_types = set(known_types) if known_types is not None else None
        # MANDATORY unless told otherwise, matching the C side, where the
        # value is zero so a zeroed structure is strict.
        self.crc_policy = (CRC_MANDATORY if crc_policy is None
                           else crc_policy)
        if self.crc_policy not in CRC_POLICIES:
            raise FrameError("not a check-field policy: %r"
                             % (crc_policy,))

    def set_crc_policy(self, policy):
        """Refuse an unknown value rather than clamp to one of the three.

        A clamp would leave the caller believing frames are checked when
        they are not, or the other way about, with nothing said.
        """
        if policy not in CRC_POLICIES:
            return False
        self.crc_policy = policy
        return True

    def feed(self, data):
        out = []
        for byte in bytes(data):
            if len(self._buf) == MAX_FRAME:
                # Full, and the front still is not a valid frame, so it cannot
                # be one. Shift by one for the same reason as every other
                # rejection here.
                self.stats.resyncs += 1
                del self._buf[0]
            self._buf.append(byte)
            while True:
                frame = self._parse_front()
                if frame is None:
                    break
                if frame is not True:
                    out.append(frame)
        return out

    def idle(self):
        """Report that the inter-frame idle period elapsed.

        The one place held bytes are discarded instead of shifted: the sender
        stopped mid-frame, so they are stale by definition.
        """
        if self._buf:
            self.stats.timeouts += 1
            self.stats.dropped_bytes += len(self._buf)
            self._buf.clear()

    def _parse_front(self):
        """None = need more. True = progress, no frame. tuple = a frame."""
        b = self._buf
        n = len(b)

        if n < 2:
            return None
        if b[0] != SYNC0 or b[1] != SYNC1:
            self.stats.resyncs += 1
            del b[0]
            return True
        if n < 4:
            return None

        if b[3] != LEN_ESCAPE:
            payload_len = b[3]
            hdr = 4
        else:
            if n < 6:
                return None
            payload_len = b[4] | (b[5] << 8)
            hdr = 6
            # One length must have exactly one encoding, or the check field
            # protects a field two senders disagree about.
            if payload_len <= SHORT_MAX:
                self.stats.bad_length += 1
                self.stats.resyncs += 1
                del b[0]
                return True

        if payload_len > MAX_PAYLOAD:
            self.stats.bad_length += 1
            self.stats.resyncs += 1
            del b[0]
            return True

        total = hdr + payload_len + 2
        if n < total:
            return None

        if self.crc_policy == CRC_IGNORED:
            # Not computed at all, which is the saving. Counted, so a
            # capture says how many frames crossed unexamined rather than
            # looking like a clean run.
            self.stats.crc_unchecked += 1
        else:
            want = crc16(bytes(b[2:hdr + payload_len]))
            got = b[total - 2] | (b[total - 1] << 8)
            if want != got:
                self.stats.crc_errors += 1
                if self.crc_policy == CRC_MANDATORY:
                    # Shift one rather than flush. This is also what
                    # rejects a false preamble, which is why the other two
                    # policies give up synchronization as well as integrity.
                    self.stats.resyncs += 1
                    del b[0]
                    return True
                self.stats.crc_accepted_bad += 1

        frame_type = b[2]
        payload = bytes(b[hdr:hdr + payload_len])
        del b[:total]

        self.stats.frames += 1
        if self.known_types is not None and frame_type not in self.known_types:
            self.stats.unknown_type += 1
        return (frame_type, payload)
