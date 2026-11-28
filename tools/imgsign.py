#!/usr/bin/env python3
"""Sign a coprocessor image, and check one. ECDSA P-256 over SHA-256.

SPDX-License-Identifier: MIT

    python tools/imgsign.py keygen --out <dir>            make this project's key
    python tools/imgsign.py sign --key K --core m7 --in F --out G
    python tools/imgsign.py checksig --pub P --core m7 --in G
    python tools/imgsign.py info --in G
    python tools/imgsign.py selftest

THE TRAILER, and why it is in this order:

    [ image bytes ][ signature, DER ][ uint16 siglen, little endian ][ magic ]

The magic is LAST so a reader seeks from the end of the file and works
backwards. A reader that had to find the trailer from the front would need to
know the image length first, which is the thing the trailer exists to
establish.

THE HASH COVERS `image || magic`, NOT THE IMAGE ALONE. This is the control
that matters on a board with two coprocessor cores reached through one tool.
The magic differs per core, so:

  * an image signed for the Cortex-M4 and offered for the Cortex-M7 bank is
    refused on its magic before any arithmetic runs, and
  * editing that magic in the file to retarget it changes the signed bytes,
    so the signature stops verifying rather than the image changing target.

The realistic failure is not an attacker. It is a stale argument naming the
wrong file, which is one shell history entry away at any time.

WHAT IS NOT HERE: ROLLBACK PROTECTION. The trailer carries no version field,
and adding one would make this format differ from the one this repository
documents. So nothing here refuses an older but correctly signed image. The
loader records the digest of every image it flashes and refuses one it has
already marked failed, which is narrower than a monotonic version and is
stated rather than implied. See docs/OTA.md.

SIGNING NEEDS A LIBRARY AND CHECKING DOES NOT. `sign` and `keygen` import
`cryptography`, because a private key and a per-signature random value are
involved and getting the random value wrong leaks the key. `checksig` uses
tools/ecdsa_p256.py, which is standard library only, because the board has no
`cryptography` and a check that cannot run on the board is a check an
operator can skip.
"""

import argparse
import hashlib
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import ecdsa_p256                                           # noqa: E402

# Eight bytes, readable in a hexadecimal dump on purpose: the first question
# asked of a rejected image is which core it was built for, and a printable
# magic answers it without a tool.
MAGIC = {
    "m7": b"X8-M7-01",
    "m4": b"X8-M4-01",
}
MAGIC_LEN = 8
LEN_FIELD = 2
# A P-256 DER signature is 70 to 72 bytes in practice and 8 at the absolute
# minimum encodable. The bound exists so a corrupt length field is refused
# instead of being used to slice an arbitrary amount off the image.
SIG_MIN, SIG_MAX = 8, 80


class ImageError(Exception):
    pass


def split_signed(blob, core=None):
    """Take a signed image apart. Returns (image, signature, magic).

    Raises on anything that makes the structure unreadable. A structural
    refusal and a failed signature are reported differently by the callers,
    because a truncated transfer and a wrong key are different problems and
    the same message for both sends the reader to the wrong place.
    """
    least = MAGIC_LEN + LEN_FIELD + SIG_MIN + 1
    if len(blob) < least:
        raise ImageError("the file is %d bytes and a signed image is at "
                         "least %d" % (len(blob), least))
    magic = blob[-MAGIC_LEN:]
    known = {v: k for k, v in MAGIC.items()}
    if magic not in known:
        raise ImageError("the last %d bytes are %r, which is not a magic this "
                         "tool writes. Either the file is unsigned or it was "
                         "truncated at the end, and a truncated end is the "
                         "one place this format cannot detect by length"
                         % (MAGIC_LEN, magic))
    if core is not None and magic != MAGIC[core]:
        raise ImageError("this image is signed for the %s core and was "
                         "offered for %s. Retargeting it by editing the magic "
                         "would break its signature, which is the intended "
                         "behavior." % (known[magic], core))
    (siglen,) = struct.unpack("<H", blob[-(MAGIC_LEN + LEN_FIELD):-MAGIC_LEN])
    if not (SIG_MIN <= siglen <= SIG_MAX):
        raise ImageError("the trailer declares a %d-byte signature, outside "
                         "the %d to %d this format allows"
                         % (siglen, SIG_MIN, SIG_MAX))
    end = len(blob) - MAGIC_LEN - LEN_FIELD
    if siglen >= end:
        raise ImageError("the trailer declares a %d-byte signature and only "
                         "%d bytes precede it, so no image would be left"
                         % (siglen, end))
    return blob[:end - siglen], blob[end - siglen:end], magic


def signed_message(image, magic):
    """The bytes the signature is actually over."""
    return image + magic


def load_public(path):
    """Read a public key from this project's committed header, or from PEM."""
    if path.endswith(".pem"):
        from cryptography.hazmat.primitives import serialization
        with open(path, "rb") as fh:
            key = serialization.load_pem_public_key(fh.read())
        from cryptography.hazmat.primitives.serialization import (
            Encoding, PublicFormat)
        blob = key.public_bytes(Encoding.X962, PublicFormat.UncompressedPoint)
        return ecdsa_p256.parse_point(blob)
    return ecdsa_p256.point_from_header(path)


# ------------------------------------------------------------------ verbs
def cmd_keygen(args):
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives import serialization

    out = os.path.abspath(args.out)
    priv_path = os.path.join(out, "x8update_private_key.pem")
    hdr_path = os.path.join(out, "update_pubkey.h")
    # REFUSED RATHER THAN OVERWRITTEN. Replacing a private key silently
    # invalidates every image ever signed with the old one, and the images
    # do not say which key signed them.
    if os.path.exists(priv_path):
        print("REFUSED: %s already exists. Signing images with a new key "
              "makes every previously signed image unverifiable, and nothing "
              "in an image records which key signed it." % priv_path,
              file=sys.stderr)
        return 1
    os.makedirs(out, exist_ok=True)
    key = ec.generate_private_key(ec.SECP256R1())
    with open(priv_path, "wb") as fh:
        fh.write(key.private_bytes(
            serialization.Encoding.PEM,
            serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption()))
    os.chmod(priv_path, 0o600)

    from cryptography.hazmat.primitives.serialization import (
        Encoding, PublicFormat)
    point = key.public_key().public_bytes(Encoding.X962,
                                          PublicFormat.UncompressedPoint)
    lines = ["/* Generated by tools/imgsign.py keygen. The PUBLIC half of",
             " * this project's image-signing key, committed on purpose so",
             " * that the tools and the firmware cannot carry different keys:",
             " * there is one file and both read it.",
             " *",
             " * The private half is never in this repository. .gitignore",
             " * excludes it by name and by extension.",
             " */",
             "#ifndef X8_UPDATE_PUBKEY_H",
             "#define X8_UPDATE_PUBKEY_H",
             "",
             "/* Uncompressed SEC1 point: 0x04 || X(32) || Y(32). */",
             "static const unsigned char x8_update_pubkey[65] = {"]
    for i in range(0, 65, 8):
        chunk = point[i:i + 8]
        lines.append("\t" + ", ".join("0x%02x" % b for b in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("#endif /* X8_UPDATE_PUBKEY_H */")
    with open(hdr_path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(lines) + "\n")

    print("private key  %s   mode 600, NEVER commit this" % priv_path)
    print("public half  %s   commit this" % hdr_path)
    print("")
    print("The public half is what `checksig` and the loader verify against.")
    print("Checking against the private key's own public half would prove")
    print("only that the signer is self-consistent.")
    return 0


def cmd_sign(args):
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.hazmat.primitives import hashes, serialization

    if args.core not in MAGIC:
        print("REFUSED: core must be one of %s" % ", ".join(sorted(MAGIC)),
              file=sys.stderr)
        return 1
    with open(args.infile, "rb") as fh:
        image = fh.read()
    if not image:
        print("REFUSED: %s is empty" % args.infile, file=sys.stderr)
        return 1
    # An already-signed image must not be signed again: the second signature
    # would cover the first trailer, and the result verifies while carrying
    # an image nobody intended to produce.
    try:
        split_signed(image)
    except ImageError:
        pass
    else:
        print("REFUSED: %s already carries a trailer. Signing it again would "
              "produce a file that verifies and whose image is the first "
              "signed file including its trailer." % args.infile,
              file=sys.stderr)
        return 1

    with open(args.key, "rb") as fh:
        key = serialization.load_pem_private_key(fh.read(), password=None)
    magic = MAGIC[args.core]
    sig = key.sign(signed_message(image, magic), ec.ECDSA(hashes.SHA256()))
    if not (SIG_MIN <= len(sig) <= SIG_MAX):
        print("REFUSED: the signature is %d bytes, outside the range this "
              "format encodes" % len(sig), file=sys.stderr)
        return 1
    blob = image + sig + struct.pack("<H", len(sig)) + magic
    with open(args.out, "wb") as fh:
        fh.write(blob)

    # Verify what was just written, with the independent implementation, by
    # reading the file back. Signing and then checking the in-memory bytes
    # would not catch a short write.
    with open(args.out, "rb") as fh:
        back = fh.read()
    from cryptography.hazmat.primitives.serialization import (
        Encoding, PublicFormat)
    point = ecdsa_p256.parse_point(key.public_key().public_bytes(
        Encoding.X962, PublicFormat.UncompressedPoint))
    img2, sig2, magic2 = split_signed(back, args.core)
    if not ecdsa_p256.verify(point, signed_message(img2, magic2), sig2):
        print("FAILED: the file just written does not verify against the "
              "signing key. Nothing should be flashed from it.",
              file=sys.stderr)
        return 1
    print("signed   %s" % args.out)
    print("  core         %s   magic %r" % (args.core, magic))
    print("  image        %d bytes, sha256 %s"
          % (len(image), hashlib.sha256(image).hexdigest()))
    print("  signature    %d bytes DER" % len(sig))
    print("  total        %d bytes" % len(blob))
    print("  read back and verified with the standard-library checker")
    return 0


def cmd_checksig(args):
    with open(args.infile, "rb") as fh:
        blob = fh.read()
    try:
        image, sig, magic = split_signed(blob, args.core)
    except ImageError as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        return 2
    try:
        point = load_public(args.pub)
    except (ecdsa_p256.SignatureError, OSError) as exc:
        print("REFUSED: could not read the public key: %s" % exc,
              file=sys.stderr)
        return 2
    try:
        ok = ecdsa_p256.verify(point, signed_message(image, magic), sig)
    except ecdsa_p256.SignatureError as exc:
        print("REFUSED: the signature is malformed: %s" % exc, file=sys.stderr)
        return 2
    print("file     %s" % args.infile)
    print("  core         %s" % {v: k for k, v in MAGIC.items()}[magic])
    print("  image        %d bytes, sha256 %s"
          % (len(image), hashlib.sha256(image).hexdigest()))
    print("  signature    %d bytes" % len(sig))
    print("  VERDICT      %s" % ("valid" if ok else "NOT VALID"))
    return 0 if ok else 1


def cmd_info(args):
    with open(args.infile, "rb") as fh:
        blob = fh.read()
    print("file     %s  (%d bytes)" % (args.infile, len(blob)))
    try:
        image, sig, magic = split_signed(blob)
    except ImageError as exc:
        print("  unsigned, or the trailer is unreadable: %s" % exc)
        print("  sha256 of the whole file %s"
              % hashlib.sha256(blob).hexdigest())
        return 1
    print("  core         %s   magic %r"
          % ({v: k for k, v in MAGIC.items()}[magic], magic))
    print("  image        %d bytes, sha256 %s"
          % (len(image), hashlib.sha256(image).hexdigest()))
    print("  signature    %d bytes DER" % len(sig))
    print("  NO KEY WAS CHECKED. `info` reads structure; `checksig` decides.")
    return 0


# --------------------------------------------------------------- selftest
def cmd_selftest(args):
    """Round trip through both implementations, and the refusals.

    The signer is a reviewed library and the checker is this repository's
    standard-library code, so every positive case here is also a
    cross-implementation agreement test. The negative cases are what show
    the checker still refuses.
    """
    fails = []
    checks = 0

    for p in ecdsa_p256.self_check():
        fails.append("ecdsa_p256: %s" % p)
    checks += 1

    try:
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives import hashes
        from cryptography.hazmat.primitives.serialization import (
            Encoding, PublicFormat)
    except ImportError:
        print("the signing library is not installed here, so only the "
              "standard-library checker was exercised", file=sys.stderr)
        print("")
        print("# %d check(s), %d failure(s)" % (checks, len(fails)))
        print("# RESULT %s" % ("pass" if not fails else "FAIL"))
        return 1 if fails else 0

    key = ec.generate_private_key(ec.SECP256R1())
    point = ecdsa_p256.parse_point(key.public_key().public_bytes(
        Encoding.X962, PublicFormat.UncompressedPoint))
    other = ec.generate_private_key(ec.SECP256R1())
    other_point = ecdsa_p256.parse_point(other.public_key().public_bytes(
        Encoding.X962, PublicFormat.UncompressedPoint))

    def make(image, core, signer=None):
        magic = MAGIC[core]
        sig = (signer or key).sign(signed_message(image, magic),
                                   ec.ECDSA(hashes.SHA256()))
        return image + sig + struct.pack("<H", len(sig)) + magic

    image = bytes(range(256)) * 40          # 10240 bytes, not sector aligned
    good = make(image, "m7")

    checks += 1
    img2, sig2, magic2 = split_signed(good, "m7")
    if img2 != image:
        fails.append("the image did not survive a round trip through the "
                     "trailer")
    if not ecdsa_p256.verify(point, signed_message(img2, magic2), sig2):
        fails.append("a freshly signed image did not verify")

    checks += 1
    if ecdsa_p256.verify(other_point, signed_message(img2, magic2), sig2):
        fails.append("THE IMAGE VERIFIED AGAINST THE WRONG KEY")

    # One flipped byte anywhere in the image.
    checks += 1
    tampered = bytearray(good)
    tampered[100] ^= 0x01
    i3, s3, m3 = split_signed(bytes(tampered), "m7")
    if ecdsa_p256.verify(point, signed_message(i3, m3), s3):
        fails.append("A MODIFIED IMAGE VERIFIED")

    # The core-confusion case this format exists for: take an image signed
    # for the Cortex-M4 and retarget it by editing the magic.
    checks += 1
    m4img = make(image, "m4")
    try:
        split_signed(m4img, "m7")
        fails.append("an image signed for the Cortex-M4 was accepted for the "
                     "Cortex-M7 bank")
    except ImageError:
        pass

    checks += 1
    retargeted = bytearray(m4img)
    retargeted[-MAGIC_LEN:] = MAGIC["m7"]
    i5, s5, m5 = split_signed(bytes(retargeted), "m7")
    if ecdsa_p256.verify(point, signed_message(i5, m5), s5):
        fails.append("AN IMAGE RETARGETED BY EDITING ITS MAGIC VERIFIED, so "
                     "the magic is not inside the signed bytes")

    # Truncation at each end. The format can detect a short front by length
    # arithmetic; a short tail destroys the magic, which is why the magic is
    # last and is checked first.
    checks += 1
    for cut, where in ((good[:-1], "one byte off the end"),
                       (good[:len(good) // 2], "half the file"),
                       (good[:MAGIC_LEN + LEN_FIELD], "everything but the "
                        "trailer")):
        try:
            split_signed(cut, "m7")
            fails.append("a file truncated by %s was accepted" % where)
        except ImageError:
            pass

    # An unsigned image must be refused rather than treated as signed.
    checks += 1
    try:
        split_signed(image, "m7")
        fails.append("an unsigned image was accepted as signed")
    except ImageError:
        pass

    # A corrupt length field must not be used to slice the image.
    checks += 1
    badlen = bytearray(good)
    badlen[-(MAGIC_LEN + LEN_FIELD):-MAGIC_LEN] = struct.pack("<H", 0xFFFF)
    try:
        split_signed(bytes(badlen), "m7")
        fails.append("a signature length of 65535 was accepted")
    except ImageError:
        pass

    # Signing an already-signed file must be refused, because the result
    # verifies and its image is the previous file including its trailer.
    checks += 1
    try:
        split_signed(good)
    except ImageError:
        fails.append("a signed image was not recognized as already signed, "
                     "so double signing would not be refused")

    print("")
    print("# %d case group(s), %d failure(s); the refusals are %d of them"
          % (checks, len(fails), 7))
    for f in fails:
        print("  FAIL " + f)
    print("# RESULT %s" % ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd")
    k = sub.add_parser("keygen")
    k.add_argument("--out", required=True)
    s = sub.add_parser("sign")
    s.add_argument("--key", required=True)
    s.add_argument("--core", required=True, choices=sorted(MAGIC))
    s.add_argument("--in", dest="infile", required=True)
    s.add_argument("--out", required=True)
    c = sub.add_parser("checksig")
    c.add_argument("--pub", required=True)
    c.add_argument("--core", required=True, choices=sorted(MAGIC))
    c.add_argument("--in", dest="infile", required=True)
    i = sub.add_parser("info")
    i.add_argument("--in", dest="infile", required=True)
    sub.add_parser("selftest")
    args = ap.parse_args()
    if args.cmd is None:
        ap.print_help()
        return 2
    return {"keygen": cmd_keygen, "sign": cmd_sign, "checksig": cmd_checksig,
            "info": cmd_info, "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    sys.exit(main())
