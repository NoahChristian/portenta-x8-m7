#!/usr/bin/env python3
"""Verify an ECDSA P-256 signature with nothing but the standard library.

SPDX-License-Identifier: MIT

WHY THIS EXISTS RATHER THAN A LIBRARY CALL. The decision to flash the
coprocessor is taken on the board, and the board has no `cryptography`
package, no package manager and no compiler - measured 2026-11-28: `pip`,
`opkg`, `rpm`, `dpkg` and `apk` are all absent, as are `gcc` and `cc`. So a
signature check that imports a library runs on the host and nowhere else,
and a check that runs only on the host is a check an operator can skip by
copying a file to the board by hand.

`hashlib` is present on the board, so the hashing is the standard library's.
Everything else here is integer arithmetic.

WHAT THIS DOES NOT DO. It does not sign. Signing needs a private key and a
per-signature random value, and getting that random value wrong leaks the key
- so signing stays in `tools/imgsign.py`, which uses a reviewed library on a
host that has one. Verification has no secret and no randomness, which is
what makes reimplementing it reasonable.

THE TWO IMPLEMENTATIONS ARE CHECKED AGAINST EACH OTHER. `imgsign.py
selftest` signs with the library and verifies with this file, and also
verifies a published test vector, so a mistake here has to agree with an
independent implementation to go unnoticed.
"""

import hashlib
import re

# Curve P-256, from Federal Information Processing Standard 186-4.
P = 0xffffffff00000001000000000000000000000000ffffffffffffffffffffffff
A = P - 3
B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
GX = 0x6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296
GY = 0x4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5
N = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551

# The point at infinity. Represented as None so that an accidental use as a
# coordinate pair raises rather than computing with a sentinel number.
INF = None


class SignatureError(Exception):
    """Raised for anything that makes a verdict impossible to reach.

    Kept distinct from a verdict of "not valid": a malformed signature and a
    well-formed signature over different bytes are different events, and a
    caller that catches this and reports "invalid" would turn a bug in its
    own input handling into an apparent attack.
    """


def _inv(x, m):
    return pow(x, m - 2, m)


def _on_curve(pt):
    if pt is INF:
        return True
    x, y = pt
    if not (0 <= x < P and 0 <= y < P):
        return False
    return (y * y - (x * x * x + A * x + B)) % P == 0


def _add(p1, p2):
    if p1 is INF:
        return p2
    if p2 is INF:
        return p1
    x1, y1 = p1
    x2, y2 = p2
    if x1 == x2:
        if (y1 + y2) % P == 0:
            return INF
        # Doubling. The tangent slope needs 2*y1 inverted, and y1 == 0 would
        # mean a point of order two, which P-256 does not have.
        lam = (3 * x1 * x1 + A) * _inv(2 * y1, P) % P
    else:
        lam = (y2 - y1) * _inv(x2 - x1, P) % P
    x3 = (lam * lam - x1 - x2) % P
    return (x3, (lam * (x1 - x3) - y1) % P)


def _mul(k, pt):
    """Double-and-add. Not constant time, and it does not need to be: every
    input here is public, and a signature check has no secret to leak."""
    k %= N
    result = INF
    addend = pt
    while k:
        if k & 1:
            result = _add(result, addend)
        addend = _add(addend, addend)
        k >>= 1
    return result


# ------------------------------------------------- distinguished encoding
def der_to_rs(sig):
    """Pull (r, s) out of a DER SEQUENCE of two INTEGERs.

    Strict on purpose: a permissive parser accepts several encodings of the
    same number, and two tools disagreeing about which bytes are the
    signature is how a file passes one check and fails the next.
    """
    if len(sig) < 8:
        raise SignatureError("signature is %d bytes, too short to be a DER "
                             "sequence of two integers" % len(sig))
    if sig[0] != 0x30:
        raise SignatureError("signature does not begin with a DER SEQUENCE "
                             "tag (0x30), found 0x%02x" % sig[0])
    body_len = sig[1]
    if body_len & 0x80:
        raise SignatureError("multi-byte DER length in a signature this "
                             "small; refusing rather than guessing")
    if 2 + body_len != len(sig):
        raise SignatureError("DER sequence declares %d body bytes and the "
                             "signature carries %d" % (body_len, len(sig) - 2))
    out = []
    off = 2
    for which in ("r", "s"):
        # Bounds first: an index past the end raises IndexError, which is
        # not a SignatureError and escapes a caller's "no verdict" handling.
        if off + 2 > len(sig):
            raise SignatureError("%s's DER header is cut off" % which)
        if sig[off] != 0x02:
            raise SignatureError("expected a DER INTEGER tag for %s, found "
                                 "0x%02x" % (which, sig[off]))
        ilen = sig[off + 1]
        if ilen == 0 or ilen > 33:
            raise SignatureError("%s has an implausible DER length of %d"
                                 % (which, ilen))
        raw = sig[off + 2:off + 2 + ilen]
        if len(raw) != ilen:
            raise SignatureError("%s is truncated" % which)
        if raw[0] & 0x80:
            raise SignatureError("%s is encoded as a negative integer" % which)
        if len(raw) > 1 and raw[0] == 0 and not (raw[1] & 0x80):
            raise SignatureError("%s carries a non-minimal leading zero byte"
                                 % which)
        out.append(int.from_bytes(raw, "big"))
        off += 2 + ilen
    # Nothing may follow s inside the sequence: bytes there would make two
    # different files carry the same signature.
    if off != len(sig):
        raise SignatureError("%d bytes follow s inside the DER sequence"
                             % (len(sig) - off))
    return out[0], out[1]


def parse_point(blob):
    """Accept an uncompressed SEC1 point: 0x04 || X(32) || Y(32)."""
    if len(blob) != 65:
        raise SignatureError("a public key point is 65 bytes uncompressed; "
                             "got %d" % len(blob))
    if blob[0] != 0x04:
        raise SignatureError("public key is not an uncompressed point "
                             "(leading byte 0x%02x, expected 0x04)" % blob[0])
    pt = (int.from_bytes(blob[1:33], "big"), int.from_bytes(blob[33:65], "big"))
    # The on-curve check is the whole validation. P-256's cofactor is 1, so
    # every curve point other than infinity has order N, and an uncompressed
    # encoding cannot express infinity. There is no separate order check:
    # `_mul` reduces its scalar modulo N, so N * Q would come out as infinity
    # for any input at all and could never fail.
    if not _on_curve(pt):
        raise SignatureError("the public key point is not on curve P-256")
    return pt


def point_from_header(path):
    """Read the committed public key out of its C header.

    The public half is committed as a header so that the firmware and the
    tools cannot end up carrying different keys: there is one file, and both
    read it. The parser takes the bytes out of the initializer rather than
    requiring a particular formatting.
    """
    with open(path, "r", encoding="utf-8") as fh:
        text = fh.read()
    m = re.search(r"\{([^}]*)\}", text, re.S)
    if not m:
        raise SignatureError("%s has no braced initializer in it" % path)
    byte_strs = re.findall(r"0x([0-9a-fA-F]{1,2})", m.group(1))
    if not byte_strs:
        raise SignatureError("%s has a braced initializer with no hexadecimal "
                             "byte values in it" % path)
    return parse_point(bytes(int(b, 16) for b in byte_strs))


# ---------------------------------------------------------------- verify
def verify(public_point, message, signature_der):
    """True if the signature is valid over SHA-256 of `message`.

    Returns a bool. Raises SignatureError only when no verdict is reachable -
    a malformed encoding or a public key that is not a curve point.
    """
    r, s = der_to_rs(signature_der)
    if not (1 <= r < N) or not (1 <= s < N):
        # Out of range is a verdict, not a malformed input: zero is a
        # perfectly well-encoded integer and a forgery attempt would use it.
        return False
    digest = hashlib.sha256(message).digest()
    # P-256's order and SHA-256's output are both 256 bits, so no truncation
    # is needed; the whole digest is the integer.
    e = int.from_bytes(digest, "big")
    w = _inv(s, N)
    pt = _add(_mul(e * w % N, (GX, GY)), _mul(r * w % N, public_point))
    if pt is INF:
        return False
    return pt[0] % N == r


# A fixed vector, with its provenance stated exactly, because a
# known-answer test whose origin is vague is a test nobody can re-derive.
#
#   THE KEY PAIR IS PUBLISHED. The private scalar below is the one in the
#   National Institute of Standards and Technology's P-256 with SHA-256
#   example. Multiplying it by the base point with the code in this file
#   reproduces the published public point, which is itself a check on the
#   point arithmetic - a wrong `_mul` would not land on the published Q.
#
#   THE SIGNATURE WAS PRODUCED HERE, on 2026-11-28, by OpenSSL through the
#   `cryptography` package, version 50.0.2, and pasted verbatim. It is NOT
#   the published signature: ECDSA signing is randomized, so the published
#   one belongs to a different message than the one below, and an earlier
#   draft of this file paired the two and could not even decode its own
#   message hex. The value of the vector is that an independent
#   implementation produced it; the digits are recorded rather than recalled.
VECTOR_D = 0x519b423d715f8b581f4fa8ee59f4771a5b44c8130b4e3eacca54a56dda72b464
VECTOR_QX = 0x1ccbe91c075fc7f4f033bfa248db8fccd3565de94bbfb12f3c59ff46c271bf83
VECTOR_QY = 0xce4014c68811f9a21a1fdb2c0e6113e06db7ca93b7404e78dc7ccd5ca89a4ca9
VECTOR_MSG = bytes.fromhex(
    "5905238877c77421f73e43ee3da6f2d9e2ccad5fc942dcec0cbd25482935faaf")
VECTOR_SIG = bytes.fromhex(
    "3044022077489c922be84a5f633b0f604b85ec8a997ed241cbd660b3714650f6ed33"
    "5d750220463c0b890ffb7d991c82b6383b91b751b69450f5823709b017dc2ae83574"
    "5ead")


def self_check():
    """Known-answer tests, so a broken copy of this file says so.

    The negative cases exist because a verifier that returns True
    unconditionally passes every positive test there is.
    """
    problems = []

    def der(r_, s_):
        def enc(v):
            raw = v.to_bytes((v.bit_length() + 8) // 8 or 1, "big")
            return bytes([0x02, len(raw)]) + raw
        body = enc(r_) + enc(s_)
        return bytes([0x30, len(body)]) + body

    # The point arithmetic checks itself first: derive the public point from
    # the published private scalar and compare against the published point.
    derived = _mul(VECTOR_D, (GX, GY))
    if derived is INF or derived != (VECTOR_QX, VECTOR_QY):
        problems.append("multiplying the published private scalar by the base "
                        "point did not reproduce the published public point, "
                        "so the curve arithmetic here is wrong")
        return problems

    try:
        q = parse_point(b"\x04" + VECTOR_QX.to_bytes(32, "big")
                        + VECTOR_QY.to_bytes(32, "big"))
    except SignatureError as exc:
        return ["the known-answer public key was rejected: %s" % exc]

    r, s = der_to_rs(VECTOR_SIG)
    if not verify(q, VECTOR_MSG, VECTOR_SIG):
        problems.append("a known-good signature did not verify")
    if verify(q, VECTOR_MSG + b"x", VECTOR_SIG):
        problems.append("A MODIFIED MESSAGE VERIFIED")
    if verify(q, VECTOR_MSG, der(r, s ^ 1)):
        problems.append("A MODIFIED SIGNATURE VERIFIED")
    if verify(q, VECTOR_MSG, der(s, r)):
        problems.append("r and s swapped still verified")
    if verify(q, VECTOR_MSG, der(0, s)):
        problems.append("r = 0 verified")
    if verify(q, VECTOR_MSG, der(r, N)):
        problems.append("s = n verified")
    # Each must raise SignatureError specifically: any other exception
    # escapes a caller's "no verdict" handling.
    for bad, why in ((b"", "empty"),
                     (b"\x31\x06\x02\x01\x01\x02\x01\x01", "wrong tag"),
                     (b"\x30\x06\x02\x01\x01\x02\x02\x01", "truncated"),
                     (b"\x30\x08\x02\x02\x00\x01\x02\x01\x01\x00",
                      "non-minimal integer"),
                     (b"\x30\x08\x02\x01\x01\x02\x01\x01\x00\x00",
                      "bytes after s inside the sequence"),
                     (b"\x30\x06\x02\x04\x01\x02\x03\x04",
                      "s's header past the end")):
        try:
            der_to_rs(bad)
            problems.append("a malformed signature (%s) parsed" % why)
        except SignatureError:
            pass
        except Exception as exc:                        # noqa: BLE001
            problems.append("a malformed signature (%s) raised %s, not "
                            "SignatureError" % (why, type(exc).__name__))
    # (1, 2) is not on the curve. The on-curve check is the only thing that
    # refuses it: N * (1, 2) computes as infinity, like N times anything.
    try:
        parse_point(b"\x04" + (1).to_bytes(32, "big") + (2).to_bytes(32, "big"))
        problems.append("the off-curve point (1, 2) was accepted as a key")
    except SignatureError:
        pass
    return problems


if __name__ == "__main__":
    import sys
    probs = self_check()
    print("# ecdsa_p256 known-answer check: %d problem(s)" % len(probs))
    for p in probs:
        print("  FAIL " + p)
    print("# RESULT %s" % ("pass" if not probs else "FAIL"))
    sys.exit(1 if probs else 0)
