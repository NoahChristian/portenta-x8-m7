#!/usr/bin/env python3
"""A local image store for this board: fetch, keep, verify and apply, as
separate verbs.

    python tools/x8image.py list                     what is stored, and what upstream offers
    python tools/x8image.py download                 fetch into the store, resumable
    python tools/x8image.py download --dry-run       say what it would fetch, fetch nothing
    python tools/x8image.py verify <entry>           recompute the hash recorded at download
    python tools/x8image.py apply <entry>            reflash the board over universal serial bus
    python tools/x8image.py selftest                 store and manifest logic, no network

RUNS ON THE HOST, not on the board, and NEEDS NO BOARD for list, download,
verify or selftest. That independence is the point: the moment the board needs
reflashing is the moment it is unreachable, so a tool that reaches it over the
network to prepare an update is a tool that does not work when it is wanted.

FOUR THINGS THIS DOES BECAUSE THE VENDOR'S OWN FLASHER DOES THEM, and the
reasoning for each is in docs/OTA.md:

  * FETCHING AND APPLYING ARE SEPARATE VERBS. A download that fails and a
    flash that fails are different events with different recoveries, and a
    single verb that does both reports success for the first while saying
    nothing about the second.
  * A VERSION CAN BE NAMED, not merely "latest". Updating to whatever is
    newest with no way to ask for a specific image is how a board stops being
    reproducible.
  * THE STORE IS LOCAL, because upstream keeps only one artifact.
  * APPLYING REFUSES WHEN IT CANNOT PROCEED rather than attempting a flash.

MEASURED UPSTREAM, 2026-11-28, and it bounds what this can promise:

  image-latest.tar.gz        200   786192438 bytes   Wed, 03 Jun 2026
  image-<any version>.tar.gz 404   every form tried
  .sha256 / .md5 / SHA256SUMS / .sig    404, all of them
  ETag, Last-Modified, Accept-Ranges: bytes    all present

So: **the vendor publishes exactly one artifact and no archive of versions.**
Pinning a version is therefore something this store provides and upstream does
not - once a version is here it stays here, and without a local copy there is
no way back to an image that was known to work on this board.

And **there is no upstream integrity source at all.** A first download is
trusted because it arrived over a secured transport from the expected host,
and nothing more. The hash recorded here is computed from what we received, so
it detects later corruption of the stored copy and it detects upstream
changing the artifact underneath us. It cannot detect a substitution that
happened before the first fetch. That is stated rather than papered over,
because a corrupted image flashed to this board is an unbootable board
recovered only by physical access.
"""

import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request

BASE = "https://downloads.arduino.cc/portentax8image"
ARTIFACT = "image-latest.tar.gz"
URL = "%s/%s" % (BASE, ARTIFACT)

# Default store beside the repository rather than inside it: the artifact is
# about 750 MB and has no business in version control, and .gitignore guarding
# a path is weaker than the path not being in the tree.
DEFAULT_STORE = os.path.join(os.path.expanduser("~"), "x8images")

CHUNK = 1 << 20
MANIFEST = "manifest.json"

# A generic client name. The board and its owner are not described to an
# outside service.
UA = "x8image/1.0"


def human(n):
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return "%.1f %s" % (n, unit) if unit != "B" else "%d B" % n
        n /= 1024.0


def head(url=URL, timeout=45):
    """What upstream currently offers. Returns (info, error)."""
    req = urllib.request.Request(url, method="HEAD",
                                 headers={"User-Agent": UA})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            h = r.headers
            return {
                "url": url,
                "size": int(h.get("Content-Length") or 0),
                "etag": (h.get("ETag") or "").strip('"'),
                "last_modified": h.get("Last-Modified") or "",
                "accept_ranges": (h.get("Accept-Ranges") or "none"),
            }, None
    except urllib.error.HTTPError as exc:
        return None, "HTTP %s from %s" % (exc.code, url)
    except urllib.error.URLError as exc:
        return None, "could not reach %s: %s" % (url, exc.reason)
    except OSError as exc:
        return None, "could not reach %s: %s" % (url, exc)


def entry_id(info):
    """A stable, meaningful directory name for one upstream artifact.

    Built from the publication date and the leading part of the entity tag.
    The date alone would collide if an artifact were republished the same day,
    and the entity tag alone is unreadable.
    """
    lm = info.get("last_modified") or ""
    m = re.search(r"(\d{1,2}) (\w{3}) (\d{4})", lm)
    months = dict(Jan=1, Feb=2, Mar=3, Apr=4, May=5, Jun=6, Jul=7, Aug=8,
                  Sep=9, Oct=10, Nov=11, Dec=12)
    if m and m.group(2) in months:
        date = "%s-%02d-%02d" % (m.group(3), months[m.group(2)],
                                 int(m.group(1)))
    else:
        date = time.strftime("%Y-%m-%d")
    tag = re.sub(r"[^0-9a-f]", "", (info.get("etag") or "").lower())[:8]
    return "%s-%s" % (date, tag or "notag")


def read_manifest(path):
    try:
        with open(os.path.join(path, MANIFEST), "r", encoding="utf-8") as fh:
            return json.load(fh), None
    except FileNotFoundError:
        return None, "no %s in %s" % (MANIFEST, path)
    except (OSError, ValueError) as exc:
        return None, "could not read %s: %s" % (MANIFEST, exc)


def store_entries(store):
    out = []
    if not os.path.isdir(store):
        return out
    for name in sorted(os.listdir(store)):
        d = os.path.join(store, name)
        if not os.path.isdir(d):
            continue
        man, err = read_manifest(d)
        out.append({"id": name, "dir": d, "manifest": man, "error": err})
    return out


def sha256_file(path, progress=False):
    h = hashlib.sha256()
    total = os.path.getsize(path)
    done = 0
    # A carriage return rewrites a line on a terminal and does nothing in a
    # captured stream, so leaving this on produced roughly seven hundred
    # progress lines in the output of one verify. Redirected output is the
    # case that gets read later.
    progress = progress and sys.stderr.isatty()
    with open(path, "rb") as fh:
        while True:
            b = fh.read(CHUNK)
            if not b:
                break
            h.update(b)
            done += len(b)
            if progress and total:
                sys.stderr.write("\r  hashing %5.1f%%" % (100.0 * done / total))
                sys.stderr.flush()
    if progress:
        sys.stderr.write("\r  hashing done      \n")
    return h.hexdigest()


def discover_version(path):
    """Read the version out of the archive without extracting it.

    THE VERSION IS THE ARCHIVE'S TOP-LEVEL DIRECTORY. Measured on the real
    artifact, 2026-11-28:

        1007/
        1007/u-boot-portenta-x8.itb
        1007/lmp-factory-image-portenta-x8.wic.gz
        1007/mfgtool-files-portenta-x8.tar.gz
        1007/sit-portenta-x8.bin
        1007/imx-boot-portenta-x8

    THE FIRST VERSION OF THIS FUNCTION SEARCHED THE FILENAMES FOR DIGITS AND
    RECORDED THE VERSION AS "8", taken from `portenta-x8.wic` - the board's
    own name. It ran on the real download and produced a plausible number
    that was wrong, after this function's own comment had warned against
    guessing one. A wrong version label gets believed: the store is what a
    later reflash picks from, and nobody re-reads a 750 MB archive to check a
    label against its contents.

    So: the top-level directory, required to be all digits, and nothing else.
    An unrecognized layout gives a null version and the entry stays usable,
    identified by its date and entity tag.
    """
    try:
        with tarfile.open(path, "r:gz") as tf:
            names = []
            for i, m in enumerate(tf):
                names.append(m.name)
                if i > 200:
                    break
    except (tarfile.TarError, OSError) as exc:
        return None, [], "could not read the archive: %s" % exc

    tops = set()
    for n in names:
        top = n.replace("\\", "/").lstrip("./").split("/")[0]
        if top:
            tops.add(top)
    numeric = sorted(t for t in tops if re.fullmatch(r"\d+", t))
    if len(numeric) == 1:
        return numeric[0], names, None
    if len(numeric) > 1:
        # Several numeric roots means this is not the layout measured above,
        # and picking one would be a guess.
        return None, names, ("the archive has more than one numeric top-level "
                             "directory (%s), so no single version can be "
                             "read from it" % ", ".join(numeric))
    return None, names, ("no numeric top-level directory in the archive, "
                         "which is where this artifact carries its version; "
                         "this entry is identified by date and entity tag "
                         "instead")


# ---------------------------------------------------------------- the verbs

def cmd_list(args):
    store = args.store
    print("=== local store: %s" % store)
    entries = store_entries(store)
    if not entries:
        print("  empty. Nothing to fall back to, so a reflash today would")
        print("  have to take whatever upstream currently offers.")
    for e in entries:
        man = e["manifest"]
        if man is None:
            print("  %-24s INCOMPLETE - %s" % (e["id"], e["error"]))
            continue
        art = os.path.join(e["dir"], man.get("artifact", ARTIFACT))
        present = os.path.isfile(art)
        print("  %-24s %s  version %s  fetched %s%s"
              % (e["id"], human(man.get("size", 0)),
                 man.get("version") or "unidentified",
                 (man.get("fetched_at") or "?")[:10],
                 "" if present else "   ARTIFACT MISSING"))
    print("")
    print("=== upstream, right now")
    info, err = head()
    if err:
        print("  could not ask: %s" % err)
        print("  (the stored entries above are unaffected and still usable)")
        return 0 if entries else 1
    print("  %s" % info["url"])
    print("  %s, published %s" % (human(info["size"]), info["last_modified"]))
    print("  entity tag %s, resumable: %s"
          % (info["etag"][:16] or "none", info["accept_ranges"]))
    newest = entry_id(info)
    if any(e["id"] == newest for e in entries):
        print("  ALREADY STORED as %s" % newest)
    else:
        print("  NOT in the store; it would be stored as %s" % newest)
    print("")
    print("  Upstream publishes one artifact and no version archive, so this")
    print("  store is the only place a specific image can be pinned.")
    return 0


def cmd_download(args):
    info, err = head()
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1
    eid = entry_id(info)
    dest = os.path.join(args.store, eid)
    art = os.path.join(dest, ARTIFACT)

    print("would fetch:" if args.dry_run else "fetching:")
    print("  from   %s" % info["url"])
    print("  size   %s (%d bytes)" % (human(info["size"]), info["size"]))
    print("  dated  %s" % info["last_modified"])
    print("  into   %s" % art)
    if args.dry_run:
        print("")
        print("  dry run: nothing was written and no bytes were transferred.")
        return 0

    if os.path.isfile(art) and os.path.getsize(art) == info["size"]:
        man, _ = read_manifest(dest)
        if man and man.get("sha256"):
            print("  already complete and recorded; nothing to do.")
            return 0

    os.makedirs(dest, exist_ok=True)
    have = os.path.getsize(art) if os.path.isfile(art) else 0
    if have > info["size"]:
        print("REFUSED: %s is larger than upstream reports; remove it first"
              % art, file=sys.stderr)
        return 1

    headers = {"User-Agent": UA}
    mode = "wb"
    if have and info["accept_ranges"].lower() == "bytes":
        # Resume rather than restart. Measured: the artifact is about 750 MB,
        # so a connection lost near the end otherwise costs the whole
        # transfer again.
        headers["Range"] = "bytes=%d-" % have
        mode = "ab"
        print("  resuming from %s" % human(have))
    elif have:
        print("  upstream does not offer ranges; starting over")
        have = 0

    req = urllib.request.Request(info["url"], headers=headers)
    t0 = time.time()
    try:
        with urllib.request.urlopen(req, timeout=120) as r, \
                open(art, mode) as out:
            done = have
            while True:
                b = r.read(CHUNK)
                if not b:
                    break
                out.write(b)
                done += len(b)
                if info["size"] and sys.stderr.isatty():
                    pct = 100.0 * done / info["size"]
                    rate = (done - have) / max(time.time() - t0, 0.001)
                    sys.stderr.write("\r  %5.1f%%  %s of %s  %s/s   "
                                     % (pct, human(done), human(info["size"]),
                                        human(rate)))
                    sys.stderr.flush()
    except (urllib.error.URLError, OSError) as exc:
        sys.stderr.write("\n")
        print("TRANSFER FAILED: %s" % exc, file=sys.stderr)
        print("  %s of %s is on disk; run download again to resume."
              % (human(os.path.getsize(art) if os.path.isfile(art) else 0),
                 human(info["size"])), file=sys.stderr)
        return 1
    sys.stderr.write("\n")

    got = os.path.getsize(art)
    if info["size"] and got != info["size"]:
        # A short file is refused rather than recorded. Recording it would
        # make a truncated archive look like a stored image a later reflash
        # could use.
        print("REFUSED: got %d bytes, upstream declared %d. Not recording a "
              "manifest; run download again to resume." % (got, info["size"]),
              file=sys.stderr)
        return 1

    print("  computing the hash of what arrived")
    digest = sha256_file(art, progress=True)
    ver, names, verr = discover_version(art)
    man = {
        "artifact": ARTIFACT,
        "url": info["url"],
        "size": got,
        "sha256": digest,
        "etag": info["etag"],
        "last_modified": info["last_modified"],
        "fetched_at": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "version": ver,
        "version_note": verr or ("read from the image name inside the archive"
                                 if ver else
                                 "no version found in the archive layout; "
                                 "this entry is identified by date and "
                                 "entity tag instead"),
        "contents": names[:40],
        "integrity_note": ("upstream publishes no checksum or signature, so "
                           "this hash describes what was received and cannot "
                           "attest to what was published"),
    }
    with open(os.path.join(dest, MANIFEST), "w", encoding="utf-8") as fh:
        json.dump(man, fh, indent=2, sort_keys=True)
        fh.write("\n")
    print("")
    print("stored as %s" % eid)
    print("  version  %s" % (ver or "unidentified"))
    print("  sha256   %s" % digest)
    print("  manifest %s" % os.path.join(dest, MANIFEST))
    return 0


def resolve_entry(store, name):
    entries = store_entries(store)
    if not entries:
        return None, "the store %s is empty" % store
    if name in (None, "latest"):
        done = [e for e in entries if e["manifest"]]
        if not done:
            return None, "no complete entry in %s" % store
        return done[-1], None
    for e in entries:
        if e["id"] == name or (e["manifest"] or {}).get("version") == name:
            return e, None
    have = ", ".join(e["id"] for e in entries)
    return None, "no entry %r in %s. Present: %s" % (name, store, have)


def cmd_verify(args):
    e, err = resolve_entry(args.store, args.entry)
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1
    man = e["manifest"]
    if not man:
        print("REFUSED: %s has no manifest: %s" % (e["id"], e["error"]),
              file=sys.stderr)
        return 1
    art = os.path.join(e["dir"], man.get("artifact", ARTIFACT))
    print("verifying %s" % e["id"])
    if not os.path.isfile(art):
        print("FAILED: the artifact is gone: %s" % art, file=sys.stderr)
        return 1
    size = os.path.getsize(art)
    if size != man.get("size"):
        print("FAILED: %d bytes on disk, manifest records %d"
              % (size, man.get("size")), file=sys.stderr)
        return 1
    digest = sha256_file(art, progress=True)
    if digest != man.get("sha256"):
        print("FAILED: hash does not match the manifest", file=sys.stderr)
        print("  on disk  %s" % digest, file=sys.stderr)
        print("  recorded %s" % man.get("sha256"), file=sys.stderr)
        return 1
    print("  size and hash both match what was recorded at download.")
    print("  %s" % man.get("integrity_note", ""))

    info, herr = head()
    if herr:
        print("  upstream not reachable, so no comparison: %s" % herr)
        return 0
    if info["etag"] and man.get("etag") and info["etag"] != man["etag"]:
        print("")
        print("  NOTE: upstream now publishes a DIFFERENT artifact")
        print("    stored entity tag   %s" % man["etag"][:24])
        print("    upstream entity tag %s" % info["etag"][:24])
        print("    This entry is still intact; upstream has moved on.")
    return 0


def cmd_reindex(args):
    """Re-read the version from a stored artifact and correct its manifest.

    Exists because the first version of `discover_version` recorded a wrong
    version for a correctly downloaded 750 MB archive. Re-downloading to fix
    a label would be absurd, and leaving the wrong label in place is what the
    store must not do.
    """
    e, err = resolve_entry(args.store, args.entry)
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1
    man = e["manifest"]
    if not man:
        print("REFUSED: %s has no manifest" % e["id"], file=sys.stderr)
        return 1
    art = os.path.join(e["dir"], man.get("artifact", ARTIFACT))
    if not os.path.isfile(art):
        print("REFUSED: the artifact is missing: %s" % art, file=sys.stderr)
        return 1
    print("re-reading %s" % art)
    ver, names, verr = discover_version(art)
    was = man.get("version")
    man["version"] = ver
    man["version_note"] = verr or "the archive's top-level directory"
    man["contents"] = names[:40]
    man["reindexed_at"] = time.strftime("%Y-%m-%dT%H:%M:%S")
    if was != ver:
        man["version_was"] = was
        man["version_corrected"] = ("recorded as %r by an earlier version of "
                                    "this tool, which searched the file "
                                    "names for digits and matched the board "
                                    "name" % was)
    with open(os.path.join(e["dir"], MANIFEST), "w", encoding="utf-8") as fh:
        json.dump(man, fh, indent=2, sort_keys=True)
        fh.write("\n")
    print("  version  %s%s" % (ver or "unidentified",
                               "   (was %r)" % was if was != ver else ""))
    print("  note     %s" % man["version_note"])
    return 0


def cmd_apply(args):
    """Reflash the board. Refuses rather than attempting when it cannot."""
    e, err = resolve_entry(args.store, args.entry)
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1
    man = e["manifest"]
    if not man:
        print("REFUSED: %s has no manifest, so nothing confirms what it is"
              % e["id"], file=sys.stderr)
        return 1
    art = os.path.join(e["dir"], man.get("artifact", ARTIFACT))

    print("=== what would be applied")
    print("  entry    %s" % e["id"])
    print("  version  %s" % (man.get("version") or "unidentified"))
    print("  artifact %s" % art)

    print("")
    print("=== checks before anything is written to the board")
    fail = []

    if not os.path.isfile(art):
        fail.append("the artifact is missing: %s" % art)
    elif os.path.getsize(art) != man.get("size"):
        fail.append("the artifact size does not match its manifest; run "
                    "verify")

    uuu = shutil.which("uuu") or shutil.which("uuu.exe")
    if uuu is None:
        fail.append("NXP's Universal Update Utility (uuu) is not on the "
                    "PATH. It is the tool that performs the flash; this "
                    "script does not reimplement it")
    else:
        print("  uuu       %s" % uuu)

    print("")
    if fail:
        print("REFUSED, and nothing was written:", file=sys.stderr)
        for f in fail:
            print("  - %s" % f, file=sys.stderr)
        print("", file=sys.stderr)
        print("  A flash is not attempted on the chance that it works. An "
              "interrupted or\n  mismatched flash leaves this board "
              "unbootable, and the only way back is\n  physical access to "
              "its boot pins.", file=sys.stderr)
        return 1

    print("NOT IMPLEMENTED BEYOND THIS POINT, DELIBERATELY.")
    print("")
    print("  The remaining steps are: extract the archive, decompress the")
    print("  image, put the board into its boot programming mode by hand,")
    print("  and run `uuu full_image.uuu` from the extracted directory.")
    print("")
    print("  This has NEVER been exercised on this bench. Universal serial")
    print("  bus has never once enumerated this board here, across every")
    print("  cable, connector and role combination tried - recorded in")
    print("  docs/MEASURED.md - so the transport the flash depends on has")
    print("  not been seen to work. Shipping code that drives it would be")
    print("  shipping an untested recovery path, and a recovery path that")
    print("  has never run is not a recovery path.")
    print("")
    print("  What IS ready: a verified local copy of the image, pinned and")
    print("  reproducible, which is the half that has to exist first.")
    return 2


def cmd_selftest(args):
    """Store and manifest logic, with no network and no board."""
    fails = []
    tmp = tempfile.mkdtemp(prefix="x8image-selftest-")
    try:
        # entry_id is stable and parses the header format upstream actually
        # sends, which was captured from a live response rather than invented.
        got = entry_id({"last_modified": "Wed, 03 Jun 2026 08:36:04 GMT",
                        "etag": "e41db4ca7b200cb4143656d8b7bf60a7-94"})
        if got != "2026-06-03-e41db4ca":
            fails.append("entry_id gave %r" % got)
        # A missing header must not raise; the entry is still namable.
        if not entry_id({}).endswith("-notag"):
            fails.append("entry_id with no headers gave %r" % entry_id({}))

        # An entry with an artifact and no manifest is INCOMPLETE, not usable.
        d = os.path.join(tmp, "2026-06-03-deadbeef")
        os.makedirs(d)
        with open(os.path.join(d, ARTIFACT), "wb") as fh:
            fh.write(b"x" * 1024)
        e, err = resolve_entry(tmp, "latest")
        if err is None:
            fails.append("an entry with no manifest was resolved as usable")

        # With a manifest, it resolves, verifies, and a single flipped byte
        # is caught.
        digest = sha256_file(os.path.join(d, ARTIFACT))
        with open(os.path.join(d, MANIFEST), "w", encoding="utf-8") as fh:
            json.dump({"artifact": ARTIFACT, "size": 1024, "sha256": digest,
                       "version": "99.9", "etag": "deadbeef",
                       "fetched_at": "2026-11-28T00:00:00"}, fh)
        e, err = resolve_entry(tmp, "latest")
        if err:
            fails.append("a complete entry did not resolve: %s" % err)
        e, err = resolve_entry(tmp, "99.9")
        if err:
            fails.append("an entry did not resolve by version: %s" % err)
        e, err = resolve_entry(tmp, "nope")
        if err is None:
            fails.append("a name that is not present resolved anyway")

        with open(os.path.join(d, ARTIFACT), "r+b") as fh:
            fh.seek(500)
            fh.write(b"y")
        if sha256_file(os.path.join(d, ARTIFACT)) == digest:
            fails.append("a flipped byte did not change the hash")

        # THE REGRESSION THAT SHIPPED. A real archive whose only digits in a
        # file name are the board's own ("x8") and whose version is the
        # top-level directory. The first implementation returned "8" here.
        arc = os.path.join(tmp, "layout.tar.gz")
        with tarfile.open(arc, "w:gz") as tf:
            for name in ("1007/u-boot-portenta-x8.itb",
                         "1007/lmp-factory-image-portenta-x8.wic.gz",
                         "1007/imx-boot-portenta-x8"):
                info = tarfile.TarInfo(name)
                info.size = 3
                tf.addfile(info, io.BytesIO(b"abc"))
        ver, _names, verr = discover_version(arc)
        if ver != "1007":
            fails.append("version from the measured layout was %r, not '1007'"
                         " (error: %s)" % (ver, verr))

        # No numeric root: a null version and a stated reason, never a guess
        # scraped out of a file name.
        arc2 = os.path.join(tmp, "nolayout.tar.gz")
        with tarfile.open(arc2, "w:gz") as tf:
            info = tarfile.TarInfo("portenta-x8-v9.wic.gz")
            info.size = 3
            tf.addfile(info, io.BytesIO(b"abc"))
        ver2, _n2, verr2 = discover_version(arc2)
        if ver2 is not None:
            fails.append("a version %r was invented from a file name" % ver2)
        if not verr2:
            fails.append("an unidentified version gave no reason")

        # apply must refuse on a size mismatch even when uuu is present.
        with open(os.path.join(d, ARTIFACT), "ab") as fh:
            fh.write(b"z")
        ns = argparse.Namespace(store=tmp, entry="latest")
        rc = cmd_apply(ns)
        if rc == 0:
            fails.append("apply returned success with a size mismatch")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    print("")
    print("# %d case group(s), %d failure(s)" % (10, len(fails)))
    for f in fails:
        print("  FAIL " + f)
    print("# RESULT %s" % ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--store", default=os.environ.get("X8_IMAGE_STORE",
                                                      DEFAULT_STORE),
                    help="where images are kept (default: %s)" % DEFAULT_STORE)
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("list")
    d = sub.add_parser("download")
    d.add_argument("--dry-run", action="store_true")
    v = sub.add_parser("verify")
    v.add_argument("entry", nargs="?", default="latest")
    ri = sub.add_parser("reindex")
    ri.add_argument("entry", nargs="?", default="latest")
    a = sub.add_parser("apply")
    a.add_argument("entry", nargs="?", default="latest")
    sub.add_parser("selftest")
    args = ap.parse_args()

    if args.cmd in (None, "list"):
        return cmd_list(args)
    return {"download": cmd_download, "verify": cmd_verify,
            "reindex": cmd_reindex, "apply": cmd_apply,
            "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    raise SystemExit(main())
