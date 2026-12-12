#!/usr/bin/env python3
"""The loader for the Cortex-M7: verify, flash, prove it runs, keep or revert.

SPDX-License-Identifier: MIT

    python tools/m7load.py status    --host H
    python tools/m7load.py preflight --host H      what a flash needs, read-only
    python tools/m7load.py prepare   --host H      once per board: hold,
                                                   revert, key
    python tools/m7load.py stage   --host H --image signed.bin --pub P
    python tools/m7load.py flash   --host H --yes-flash
    python tools/m7load.py gate    --host H
    python tools/m7load.py confirm --host H
    python tools/m7load.py revert  --host H --yes-flash
    python tools/m7load.py rehearse                 the refusals, no board
    python tools/m7load.py selftest

Works on this project's image and on the vendor's stock image; `prepare`
adds to a stock image what this project's image already carries.

WHAT THIS REPLACES. The vendor flashes this core from `program-h7.sh` at
every boot, comparing a version string read over the inter-chip link against
one read out of the image on disk. On this board that comparison cannot
succeed - measured 2026-11-28, the link's version attribute times out - so
the script always takes its update branch. It is held off by local policy,
and this tool is what takes its place: the same OpenOCD invocation with a
decision in front of it and a proof behind it.

THE STEPS ARE SEPARATE VERBS ON PURPOSE. A flash costs erase cycles, and a
flash run to find out what would happen spends them on an answer `stage` and
`rehearse` both produce without touching the board. So `stage` decides and a
refusal there costs nothing, `flash` writes and therefore asks for a flag,
`gate` asks the firmware to speak for itself, and `confirm` is the only thing
that marks an image good.

WHAT THE SIGNATURE IS FOR, AND WHAT THE OTHER CHECKS ARE FOR. The signature
decides whether an image may run. It is checked twice: by `stage` on the
host, and by `flash` on the board, against the key `prepare` pinned there,
before anything is written. See `pinned_point`. The length and read-back
checks are TRANSFER-INTEGRITY guards: they catch a copy that stopped early
or a write that did not take, and they are not security. They are named that
way here so that nobody later reads a passing read-back as an authenticity
result.

THE REVERT NEEDS LINUX TO BOOT, AND THAT IS THE REMAINING GAP. There is no
bootloader on the Cortex-M7 to choose between two images, so an unconfirmed
flash is undone by `x8m7confirm.service` on the next Linux boot. If Linux
boots, the revert is automatic. If Linux does not boot, the coprocessor stays
on the unconfirmed image - and is still recoverable, because serial wire
debug answers whether or not that core is running anything. Closing the gap
properly means a second slot and a selector on the coprocessor itself; the
flash geometry allows it, measured, and it is not built. See docs/OTA.md.
"""

import argparse
import hashlib
import json
import os
import pathlib
import posixpath
import subprocess
import sys
import time

# Print the board's own output without crashing on it.
#
# This tool relays text from the board, and the board writes UTF-8. A Windows
# console defaults to a code page that has no arrow character, so
# `install-revert` died with UnicodeEncodeError on a '→' AFTER the remote
# work had already succeeded - leaving the operator with a traceback and no
# statement of what the board now had. A flash sequence is the wrong place to
# learn that the reporting path is narrower than the data going through it.
for _s in (sys.stdout, sys.stderr):
    try:
        _s.reconfigure(encoding="utf-8", errors="replace")
    except (AttributeError, ValueError):
        pass

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

import imgsign                                              # noqa: E402
import ecdsa_p256                                           # noqa: E402

REPO = os.path.dirname(HERE)
USER = "fio"

OPENOCD_CFG = "/usr/arduino/extra/openocd_script-imx_gpio.cfg"
M7_BASE = "0x8000000"
# Always present in the root filesystem, and a valid image for this core. It
# is the fallback for the first flash, when there is no previous image of
# ours to go back to.
VENDOR_IMAGE = "/usr/arduino/extra/STM32H747AII6_CM7.bin"

# WHERE THE LOADER KEEPS ITS RECORD, chosen per board by `Board.layout()`.
#
# This project's two-bank image mounts /data in both banks, and the record
# lives there so a bank switch cannot strand it (docs/MEASURED.md,
# 2026-12-07). A stock image has no /data; its /var survives the vendor's
# own updates, so the record goes in /var/lib/x8m7. A board whose fstab
# names /data but has not mounted it is refused: writing a second record
# elsewhere would split the history of one coprocessor across two places.
DATA_STATE_DIR = "/data/x8m7"
STOCK_STATE_DIR = "/var/lib/x8m7"


class Layout(object):
    """The loader's files under one state directory."""

    def __init__(self, state_dir):
        self.dir = state_dir
        self.staged = posixpath.join(state_dir, "staged.bin")
        self.staged_signed = posixpath.join(state_dir, "staged.signed.bin")
        self.staged_meta = posixpath.join(state_dir, "staged.json")
        self.pending = posixpath.join(state_dir, "pending.json")
        self.current = posixpath.join(state_dir, "current.json")
        self.previous = posixpath.join(state_dir, "previous.bin")
        self.failed = posixpath.join(state_dir, "failed.json")
        self.journal = posixpath.join(state_dir, "journal")


# The vendor's boot-time reflash. Its unit also loads the bridge modules, so
# the hold empties ExecStart alone; masking the unit would unload Linux's
# view of every bridged peripheral. Same text as the layer's hold-m7 class
# writes into this project's image, so every tool that looks for the marker
# finds either one.
REFLASH_UNIT = "stm32h7-program.service"
HOLD_SHIPPED = ("/usr/lib/systemd/system/stm32h7-program.service.d/"
                "hold-m7.conf")
HOLD_LOCAL = "/etc/systemd/system/stm32h7-program.service.d/hold-m7.conf"
HOLD_MARK = "automatic reflash held"
HOLD_TEXT = """\
[Service]
# Local policy: hold the M7 at the firmware it is already running,
# so the kernel can be changed without also changing the M7.
# Written by tools/m7load.py prepare; delete this file to restore
# the vendor behavior of reflashing on a version mismatch.
ExecStart=
ExecStart=/bin/echo stm32h7: automatic reflash held by local policy
"""

# THE KEY THE BOARD ITSELF CHECKS AGAINST, pinned by `prepare` and read by
# `flash` before anything is written. With the checker beside it, standard
# library only, because the board has no `cryptography`.
PIN_DIR = "/etc/x8m7"
PIN_KEY = PIN_DIR + "/update_pubkey.h"
PIN_TOOLS = ("imgsign.py", "ecdsa_p256.py")
DEFAULT_PUB = os.path.join(REPO, "tools", "update_pubkey.h")

REVERT_UNIT_PATH = "/etc/systemd/system/x8m7confirm.service"
# Where the revert script goes: /usr/local/sbin where it can be written,
# /etc/x8m7 on an image whose /usr is read-only.
REVERT_SCRIPT_DIRS = ("/usr/local/sbin", "/etc/x8m7")

# One read-only pass over the board, printed as key=value lines. Written for
# busybox as well as coreutils, since a stock image may have only busybox.
PROBE = r"""
p() { printf '%s=%s\n' "$1" "$2"; }
if grep -qs ' /data ' /proc/mounts; then p data_mounted 1; else p data_mounted 0; fi
if grep -qsE '^[^#]*[[:space:]]/data[[:space:]]' /etc/fstab; then p data_in_fstab 1; else p data_in_fstab 0; fi
if systemctl cat stm32h7-program.service >/dev/null 2>&1; then p reflash_unit 1; else p reflash_unit 0; fi
p reflash_held "$(systemctl cat stm32h7-program.service 2>/dev/null | grep -c 'automatic reflash held')"
p revert_unit "$(systemctl is-enabled x8m7confirm.service 2>/dev/null)"
p python3 "$(command -v python3)"
p openocd "$(command -v openocd)"
if [ -f @CFG@ ]; then p openocd_cfg 1; else p openocd_cfg 0; fi
if [ -f @VENDOR@ ]; then p vendor_image 1; else p vendor_image 0; fi
if [ -c /dev/x8h7_ui ]; then p byte_pipe 1; else p byte_pipe 0; fi
if [ -f @SHIPPED@ ]; then p hold_shipped 1; else p hold_shipped 0; fi
if [ -f @PIN@/update_pubkey.h ] && [ -f @PIN@/imgsign.py ] && \
   [ -f @PIN@/ecdsa_p256.py ]; then p key_pinned 1; else p key_pinned 0; fi
""".replace("@CFG@", OPENOCD_CFG).replace("@VENDOR@", VENDOR_IMAGE) \
   .replace("@SHIPPED@", HOLD_SHIPPED).replace("@PIN@", PIN_DIR)


def parse_probe(text):
    out = {}
    for line in text.splitlines():
        if "=" in line:
            k, _, v = line.partition("=")
            out[k.strip()] = v.strip()
    return out


class Refused(Exception):
    """The board cannot be used as it stands; the message says why."""


def choose_layout(probe):
    """Where the record lives on a board, or Refused. No board needed."""
    if probe.get("data_mounted") == "1":
        return Layout(DATA_STATE_DIR)
    if probe.get("data_in_fstab") == "1":
        raise Refused(
            "/etc/fstab names /data and it is not mounted. This loader's "
            "record of the coprocessor lives there on this image, and "
            "writing a second record in %s would split it. Mount /data "
            "(docs/RECOVERY.md) and run this again." % STOCK_STATE_DIR)
    return Layout(STOCK_STATE_DIR)


def preflight_rows(probe):
    """What a flash needs from the board, as (ok, name, detail) rows.

    Pure, so `selftest` checks every refusal without a board. A flash is
    refused while any row is not ok, because each one is something the
    trial-and-revert cycle depends on after the write has happened.
    """
    rows = []
    try:
        layout = choose_layout(probe)
        rows.append((True, "state record", layout.dir))
    except Refused as exc:
        rows.append((False, "state record", str(exc)))
    if probe.get("reflash_unit") != "1":
        rows.append((True, "vendor reflash held",
                     "no %s on this image, so nothing to hold"
                     % REFLASH_UNIT))
    elif probe.get("reflash_held", "0") not in ("", "0"):
        rows.append((True, "vendor reflash held", "hold in force"))
    else:
        rows.append((False, "vendor reflash held",
                     "NOT held: the next boot rewrites the vendor's image "
                     "over this one. Run `prepare`."))
    if probe.get("revert_unit") == "enabled":
        rows.append((True, "revert at boot", "x8m7confirm.service enabled"))
    else:
        rows.append((False, "revert at boot",
                     "x8m7confirm.service is %s, so an image that fails "
                     "its gate is not undone at the next boot. Run "
                     "`prepare`." % (probe.get("revert_unit") or "absent")))
    rows.append((bool(probe.get("openocd")), "openocd",
                 probe.get("openocd") or
                 "absent: nothing on the board can write the coprocessor"))
    rows.append((probe.get("openocd_cfg") == "1", "openocd config",
                 OPENOCD_CFG if probe.get("openocd_cfg") == "1"
                 else "%s is absent" % OPENOCD_CFG))
    rows.append((bool(probe.get("python3")), "python3, for the gate",
                 probe.get("python3") or
                 "absent: `gate` runs a relay on the board in python3, so "
                 "no image could be confirmed"))
    rows.append((probe.get("byte_pipe") == "1", "byte pipe /dev/x8h7_ui",
                 "present" if probe.get("byte_pipe") == "1" else
                 "absent: the bridge modules are not loaded, and `gate` "
                 "asks over this pipe"))
    rows.append((probe.get("key_pinned") == "1", "signing key pinned",
                 PIN_KEY if probe.get("key_pinned") == "1" else
                 "absent: the board has no key of its own to check an image "
                 "against before writing it. Run `prepare`."))
    return rows

# ======================================================================
# THE JOURNAL: WHAT WAS DONE TO THIS BOARD, ON THIS BOARD
# ======================================================================
#
# The files above are STATE - what is true now. None of them is HISTORY, and
# the difference cost a day and a half on this bench: a session was torn
# down partway through work on the coprocessor, and because the record of
# what it had been doing lived only in that session, the cause could not be
# established afterwards. The recovery was to go back a step in the plan and
# start again from a vendor-loaded system.
#
# So every step that can change what the board runs appends one line here,
# BEFORE it acts as well as after. The before-line is the point: an entry
# that says a flash began and is followed by nothing tells the next session
# exactly what was in flight, which is the question that could not be
# answered. A line written only on success records only the runs that did
# not need recording.
#
# ON THE BOARD, not on the host, for three reasons: it outlives the host
# session, it outlives the host machine, and it sits beside the images it
# describes. A journal on the machine that was torn down would have been
# lost with it.
#
# Append-only, and never read back by this tool to make a decision - a
# record that something acts on becomes state, and then someone is tempted
# to repair it. It is `Layout.journal`, beside the state it describes.


def journal(board, action, detail=""):
    """Append one line to the board's journal. Never fails the caller.

    A journal write that refused the operation it was recording would make
    the record more important than the work, and on a board whose root
    filesystem can be read-only that is the wrong trade. A failure to
    journal is reported and carried on from.
    """
    stamp = time.strftime("%Y-%m-%dT%H:%M:%S")
    line = "%s %s %s" % (stamp, action, detail)
    # Single-quoted on the remote side with any quote in the detail removed,
    # so a hash or a label can never close the quoting and run something.
    safe = line.replace("'", "").replace("\n", " ")
    try:
        lay = board.layout()
        out, rc = board.sudo("mkdir -p %s && printf '%%s\\n' '%s' >> %s"
                             % (lay.dir, safe, lay.journal))
        if rc != 0:
            print("  (the journal could not be written: %s)" % out.strip())
    except Exception as exc:                            # noqa: BLE001
        print("  (the journal could not be written: %s)" % exc)


def need_password():
    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("REFUSED: set X8_PASSWORD", file=sys.stderr)
        raise SystemExit(1)
    return pw


def _mkdir_if_absent(path):
    """A shell step creating `path` only when it does not exist.

    `install -d -m 755` also sets the mode of a directory that is already
    there, so a file put into /tmp left /tmp at 755 and the next unprivileged
    upload there was refused. Measured 2026-12-08: the length gate pushes its
    board script into /tmp and then the relay's upload failed with EACCES.
    """
    return "{ [ -d %s ] || install -d -m 755 %s; }" % (path, path)


class Board(object):
    def __init__(self, host, password):
        import paramiko
        import sshtrust
        self.host = host
        self.password = password
        client = paramiko.SSHClient()
        sshtrust.configure(client, paramiko)
        try:
            client.connect(host, username=USER, password=password, timeout=30,
                           allow_agent=False, look_for_keys=False)
        except paramiko.BadHostKeyException as exc:
            print("REFUSED: %s" % exc, file=sys.stderr)
            print(sshtrust.changed_key_help(host), file=sys.stderr)
            raise SystemExit(2)
        self.client = client
        self._probe = None

    def probe(self, fresh=False):
        """The board's facts the loader depends on, read once and kept."""
        if self._probe is None or fresh:
            out, _ = self.sudo(PROBE, timeout=60)
            self._probe = parse_probe(out)
        return self._probe

    def layout(self):
        """Where this board keeps the loader's record. Raises Refused."""
        return choose_layout(self.probe())

    def sudo(self, cmd, timeout=300):
        """Run a command as root and return what IT printed, nothing else.

        `-p ''` IS LOAD-BEARING. `sudo -S` writes its own password prompt to
        stderr, and this runs with `2>&1` because the command's real stderr is
        wanted - so without an emptied prompt, every single remote read came
        back beginning `Password: `.

        That is not cosmetic. `sha256()` takes the first whitespace-separated
        field, so it returned the string `Password:` as the board's hash of
        the staged image; `stage` compared it against the real digest, found
        them different, reported the transfer incomplete and deleted the file
        it had just copied correctly. `read_json()` failed to parse for the
        same reason. An empty prompt leaves sudo printing nothing, so the
        output is the command's alone.
        """
        quoted = "'" + cmd.replace("'", "'\\''") + "'"
        stdin, stdout, _ = self.client.exec_command(
            "sudo -S -p '' sh -c %s 2>&1" % quoted, timeout=timeout)
        stdin.write(self.password + "\n")
        stdin.flush()
        out = stdout.read().decode("utf-8", "replace")
        return out, stdout.channel.recv_exit_status()

    def read_json(self, path):
        out, rc = self.sudo("cat %s 2>/dev/null" % path)
        if rc != 0 or not out.strip():
            return None
        try:
            return json.loads(out)
        except ValueError:
            return {"unparsable": out.strip()[:200]}

    def write_json(self, path, obj):
        blob = json.dumps(obj, indent=2, sort_keys=True)
        sftp = self.client.open_sftp()
        tmp = "/tmp/x8m7-write.json"
        import io
        sftp.putfo(io.BytesIO(blob.encode("utf-8")), tmp)
        sftp.close()
        return self.sudo("%s && install -m 644 %s %s && "
                         "rm -f %s" % (_mkdir_if_absent(posixpath.dirname(path)),
                                       tmp, path, tmp))

    def put(self, local_bytes, remote_path, mode=0o644):
        import io
        sftp = self.client.open_sftp()
        tmp = "/tmp/x8m7-put.bin"
        sftp.putfo(io.BytesIO(local_bytes), tmp)
        sftp.close()
        return self.sudo("%s && install -m %o %s %s && "
                         "rm -f %s" % (_mkdir_if_absent(
                             posixpath.dirname(remote_path)), mode,
                             tmp, remote_path, tmp))

    def sha256(self, path):
        out, rc = self.sudo("sha256sum %s 2>/dev/null" % path)
        if rc != 0 or not out.split():
            return None
        return out.split()[0]

    def close(self):
        self.client.close()


def local_verify(image_path, pub_path, core="m7"):
    """Decide, on the host, before anything is copied anywhere.

    Returns (bare_image_bytes, digest, note) or raises SystemExit with the
    reason printed. The bare image is what gets written to flash: the trailer
    is this tool's, not the coprocessor's, and flashing it would put bytes
    after the image that the core would never read but that a later read-back
    comparison would have to account for.
    """
    with open(image_path, "rb") as fh:
        blob = fh.read()
    try:
        image, sig, magic = imgsign.split_signed(blob, core)
    except imgsign.ImageError as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        raise SystemExit(2)
    try:
        point = imgsign.load_public(pub_path)
    except (ecdsa_p256.SignatureError, OSError) as exc:
        print("REFUSED: could not read the public key: %s" % exc,
              file=sys.stderr)
        raise SystemExit(2)
    try:
        ok = ecdsa_p256.verify(point, imgsign.signed_message(image, magic),
                               sig)
    except ecdsa_p256.SignatureError as exc:
        print("REFUSED: the signature is malformed: %s" % exc, file=sys.stderr)
        raise SystemExit(2)
    if not ok:
        print("REFUSED: the signature is not valid for this key. Nothing was "
              "copied and nothing was flashed.", file=sys.stderr)
        raise SystemExit(2)
    return image, hashlib.sha256(image).hexdigest()


# ======================================================================
# THE BOARD CHECKS THE SIGNATURE TOO, AGAINST A KEY IT HOLDS ITSELF
# ======================================================================
#
# `stage` checks on the host, against whatever `--pub` names. That check can
# be skipped by a host that never runs it, or pointed at any key. So `prepare`
# pins one public key on the board, root-owned, beside a copy of the
# standard-library checker, and `flash` runs that checker ON THE BOARD over
# the signed file before OpenOCD writes a byte. An image this board's own key
# does not verify is not written, whichever host or tool asked.
#
# WHAT IT DOES NOT STOP: root on the board. Root can replace the pinned key
# or run OpenOCD directly, and nothing on the Linux side can prevent that.
# The board's own check binds every flash made through this tool to the key
# pinned at `prepare`; access to the board is still the outer control.


def pinned_point(board):
    """The public point pinned on the board, or None when nothing is."""
    import tempfile
    out, rc = board.sudo("cat %s 2>/dev/null" % PIN_KEY)
    if rc != 0 or not out.strip():
        return None
    fd, path = tempfile.mkstemp(suffix=".h")
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fh:
            fh.write(out)
        return ecdsa_p256.point_from_header(path)
    except ecdsa_p256.SignatureError:
        return None
    finally:
        os.remove(path)


def parse_board_check(out, rc):
    """(valid, image sha256 or None) from the board's `checksig` output."""
    sha = None
    valid = False
    for line in out.splitlines():
        bits = line.split()
        if bits[:1] == ["image"] and "sha256" in bits:
            sha = bits[bits.index("sha256") + 1]
        if bits[:1] == ["VERDICT"]:
            valid = bits[1:] == ["valid"]
    return (rc == 0 and valid), sha


def board_check(board, lay):
    """Run the pinned checker on the board over the staged signed file."""
    out, rc = board.sudo("python3 %s/imgsign.py checksig --pub %s --core m7 "
                         "--in %s" % (PIN_DIR, PIN_KEY, lay.staged_signed),
                         timeout=300)
    valid, sha = parse_board_check(out, rc)
    return valid, sha, out


# ------------------------------------------------------------------ verbs
def print_preflight(probe):
    """Print the preflight rows; return True when every one is ok."""
    rows = preflight_rows(probe)
    for ok, name, detail in rows:
        print("  %s %-24s %s" % ("ok  " if ok else "NO  ", name, detail))
    return all(ok for ok, _, _ in rows)


def cmd_preflight(args):
    board = Board(args.host, need_password())
    try:
        print("what a flash needs from this board")
        ok = print_preflight(board.probe())
        print("")
        print("ready to flash" if ok else
              "NOT READY: `flash` refuses until every row is ok")
        return 0 if ok else 1
    finally:
        board.close()


def cmd_status(args):
    board = Board(args.host, need_password())
    try:
        print("what a flash needs from this board")
        print_preflight(board.probe())
        print("")
        try:
            lay = board.layout()
        except Refused as exc:
            print("REFUSED: %s" % exc, file=sys.stderr)
            return 1
        print("recorded state in %s" % lay.dir)
        for name, path in (("current", lay.current), ("pending", lay.pending),
                           ("staged", lay.staged_meta),
                           ("failed", lay.failed)):
            obj = board.read_json(path)
            if obj is None:
                print("  %-8s none" % name)
            else:
                for line in json.dumps(obj, indent=2,
                                       sort_keys=True).splitlines():
                    print("  %-8s %s" % (name, line))
                name = ""

        # THE HISTORY, after the state and separate from it. A `flash-begin`
        # with no `flash-written` under it is a flash that was interrupted,
        # and that pair is the thing nobody could see when a session was
        # torn down mid-operation.
        out, rc = board.sudo("tail -12 %s 2>/dev/null" % lay.journal)
        print("")
        print("the last dozen things done to this board, from %s"
              % lay.journal)
        if rc != 0 or not out.strip():
            print("  (no journal yet; it begins at the next stage or flash)")
        else:
            for line in out.strip().splitlines():
                print("  %s" % line)
        out, _ = board.sudo("ls -la %s 2>/dev/null || echo '(no state "
                            "directory yet)'" % lay.dir)
        print("")
        print("files")
        for line in out.strip().splitlines():
            print("  %s" % line)
        print("")
        print("the link, which is what `gate` asks")
        out, rc = board.sudo("timeout 5 cat /sys/kernel/x8h7_firmware/version "
                             "2>&1")
        print("  /sys/kernel/x8h7_firmware/version -> %s"
              % (out.strip().splitlines()[-1] if out.strip() else "no output"))
        return 0
    finally:
        board.close()


def cmd_stage(args):
    image, digest = local_verify(args.image, args.pub)
    print("signature valid; image %d bytes, sha256 %s" % (len(image), digest))

    board = Board(args.host, need_password())
    try:
        lay = board.layout()
        # The key named here has to be the one the board will check against
        # at `flash`; finding out there would be after the copy.
        pinned = pinned_point(board)
        if pinned is None:
            print("REFUSED: no signing key is pinned on this board, so it "
                  "cannot check the image itself before writing it. Run "
                  "`prepare`.", file=sys.stderr)
            return 1
        if pinned != imgsign.load_public(args.pub):
            print("REFUSED: %s is not the key pinned on this board at %s. "
                  "The board would refuse this image at `flash`. To change "
                  "the board's key, run `prepare --pub <key> --repin`."
                  % (args.pub, PIN_KEY), file=sys.stderr)
            return 1
        failed = board.read_json(lay.failed) or {"digests": []}
        if digest in failed.get("digests", []):
            print("REFUSED: this exact image has already been flashed and "
                  "failed its gate. Flashing it again would repeat a known "
                  "outcome at the cost of an erase cycle.", file=sys.stderr)
            return 1
        pending = board.read_json(lay.pending)
        if pending:
            print("REFUSED: %s is already on trial. Confirm it or revert it "
                  "first." % pending.get("sha256", "an image")[:16],
                  file=sys.stderr)
            return 1
        out, rc = board.put(image, lay.staged, 0o644)
        if rc != 0:
            print("FAILED to copy: %s" % out.strip()[:200], file=sys.stderr)
            return 1
        # The signed file too, which is what the board checks at `flash`.
        with open(args.image, "rb") as fh:
            out, rc = board.put(fh.read(), lay.staged_signed, 0o644)
        if rc != 0:
            print("FAILED to copy the signed file: %s" % out.strip()[:200],
                  file=sys.stderr)
            return 1
        # TRANSFER INTEGRITY, not authenticity: this catches a copy that
        # stopped early. The signature above is what decided the image may
        # run at all.
        remote = board.sha256(lay.staged)
        if remote != digest:
            board.sudo("rm -f %s" % lay.staged)
            print("FAILED: the copy on the board hashes to %s and the image "
                  "hashes to %s, so the transfer was incomplete. The staged "
                  "file was removed." % (remote, digest), file=sys.stderr)
            return 1
        board.write_json(lay.staged_meta, {
            "sha256": digest, "bytes": len(image), "core": "m7",
            "source": os.path.basename(args.image),
            "label": args.label or "",
        })
        print("staged at %s, %d bytes, hash matches after the copy"
              % (lay.staged, len(image)))
        journal(board, "staged", "%s %d bytes %s"
                % (digest[:16], len(image), args.label or ""))
        print("")
        print("Nothing has been flashed. `flash --yes-flash` is the next step")
        print("and it needs that flag, because this is where erase cycles")
        print("start being spent.")
        return 0
    finally:
        board.close()


def linkpair_gate():
    """Refuse to flash while the two ends disagree about the fallback state.

    WHY THIS IS A FLASH GATE AND NOT A BUILD GATE. The failure it prevents is
    not a bad image; it is a correct image paired with a driver that meets it
    somewhere else. Both halves compile, both halves pass their own
    selftests, and the link is dead from the first exchange with nothing in
    either log to say why - measured 2026-12-03, where a coprocessor reset
    brought the far end up at one length while this end held another and the
    result clocked nothing, failed no check and answered no verb.

    Flashing is the moment the two halves become a pair, so it is the moment
    worth checking. The check reads the two trees, so it proves the SOURCES
    agree; it cannot prove the module already loaded on the board was built
    from the half it just read. That is why `gate` exists afterwards and
    reads the running versions over the link.

    There is deliberately no flag to skip it. The whole class of failure this
    catches looks like faulty hardware from the bench, so an operator holding
    a dead link is exactly the person who would skip it.
    """
    checker = pathlib.Path(__file__).resolve().parent / "linkpair.py"
    if not checker.exists():
        print("REFUSED: %s is missing, so the fallback state cannot be "
              "checked. A check that cannot run is not a pass."
              % checker, file=sys.stderr)
        return False
    print("=== the two ends must agree about the fallback state")
    # FLUSHED BEFORE THE CHILD RUNS, or this line lands after the child's
    # output and the refusal reads as having come before the check.
    sys.stdout.flush()
    res = subprocess.run([sys.executable, str(checker)])
    if res.returncode != 0:
        print("", file=sys.stderr)
        print("REFUSED: the coprocessor tree and the driver tree disagree "
              "about the state the link recovers into. Flashing this image "
              "would pair it with a driver that retreats somewhere else, "
              "and the symptom is a link that carries nothing while both "
              "ends report themselves healthy.", file=sys.stderr)
        return False
    return True


def linkcheck_gate():
    """Refuse to flash while the length arithmetic or the check field is wrong.

    WHAT THIS CATCHES THAT `linkpair` DOES NOT. That one compares constants
    across the two trees and reports agreement; this one takes the constants
    it agrees about and exercises the arrangement built from them, at every
    length from the fallback to the ceiling, with an ascending 32-bit word
    counter as the payload.

    The distinction is not academic. On 2026-12-04 `linkpair` reported both
    ends in agreement while the arrangement derived from those same constants
    was wrong in eleven separate places - a slot a quarter of the size a
    maximum exchange needs, an engine reload given a word count where it
    takes bytes, a superframe built three bytes past what the far end
    accepts, a cache invalidate covering a quarter of what was received, a
    byte reversal that undid the order the other end uses, and a check field
    whose offset left TWO values in one buffer. Every one was valid
    arithmetic on a plausible number, and every constant paired cleanly.

    AND THE PAYLOAD MATTERS AS MUCH AS THE CHECKS. Three separate runs that
    day reported a clean link while it was broken, because they drove zeros
    or an idle link - and a check value over all-zero content is invariant
    under any byte permutation, any stale cache and any offset error, so it
    cannot fail. The ascending counter has none of that symmetry.

    No flag skips it, for the reason the gate beside it gives: the failures
    it catches look like faulty hardware from the bench, so the operator
    holding a dead link is the one who would skip it.
    """
    checker = pathlib.Path(__file__).resolve().parent / "linkcheck.py"
    if not checker.exists():
        print("REFUSED: %s is missing, so the length arithmetic cannot be "
              "checked. A check that cannot run is not a pass."
              % checker, file=sys.stderr)
        return False
    print("=== the length arithmetic and the check field, at every length")
    sys.stdout.flush()
    res = subprocess.run([sys.executable, str(checker), "--quiet"])
    if res.returncode != 0:
        print("", file=sys.stderr)
        print("REFUSED: the arrangement these two trees describe is wrong "
              "at some length. Flashing it would pair an image with a "
              "driver that disagrees about where the payload ends or what "
              "the check field covers, and the symptom is a link that "
              "exchanges bytes and carries nothing.", file=sys.stderr)
        return False
    return True


def cmd_flash(args):
    if not linkpair_gate():
        return 1
    if not linkcheck_gate():
        return 1
    board = Board(args.host, need_password())
    try:
        # THE BOARD HAS TO BE ABLE TO FINISH WHAT A FLASH STARTS: hold off
        # the vendor's reflash, revert at boot, and run the gate. Checked
        # before anything is written, because after the write a missing
        # piece costs an erase cycle or strands an unconfirmed image.
        print("=== what a flash needs from this board")
        if not print_preflight(board.probe()):
            print("", file=sys.stderr)
            print("REFUSED: the board is not ready; see the rows marked NO. "
                  "Nothing was written.", file=sys.stderr)
            return 1
        lay = board.layout()
        meta = board.read_json(lay.staged_meta)
        if not meta:
            print("REFUSED: nothing is staged. Run `stage` first, which is "
                  "where the signature is checked.", file=sys.stderr)
            return 1
        if board.sha256(lay.staged) != meta.get("sha256"):
            print("REFUSED: the staged file no longer matches what `stage` "
                  "recorded. Re-stage it.", file=sys.stderr)
            return 1
        # THE BOARD'S OWN CHECK, against the key pinned at `prepare`. The
        # image it verifies has to be the image OpenOCD is about to write.
        print("=== the board checks the signature against its pinned key")
        sys.stdout.flush()
        valid, board_sha, out = board_check(board, lay)
        for line in out.strip().splitlines()[-4:]:
            print("  %s" % line)
        if not valid:
            journal(board, "flash-refused-signature", meta["sha256"][:16])
            print("REFUSED: the board's own check did not verify the staged "
                  "image against %s. Nothing was written." % PIN_KEY,
                  file=sys.stderr)
            return 1
        if board_sha != meta["sha256"]:
            print("REFUSED: the board verified an image hashing to %s, and "
                  "the image staged to be written hashes to %s. Nothing was "
                  "written." % (board_sha, meta["sha256"]), file=sys.stderr)
            return 1
        pending = board.read_json(lay.pending)
        if pending:
            print("REFUSED: %s is already on trial."
                  % pending.get("sha256", "")[:16], file=sys.stderr)
            return 1

        # Choose what a revert would go back to, BEFORE writing anything.
        current = board.read_json(lay.current)
        out, rc = board.sudo("test -f %s && echo yes || echo no"
                             % lay.previous)
        have_previous = out.strip().endswith("yes")
        if current and have_previous:
            fallback, fallback_note = (lay.previous,
                                       "the image this tool last confirmed")
        else:
            out, rc = board.sudo("test -f %s && echo yes || echo no"
                                 % VENDOR_IMAGE)
            if not out.strip().endswith("yes"):
                print("REFUSED: there is no previous image of ours and the "
                      "vendor image is not at %s, so a revert would have "
                      "nothing to write." % VENDOR_IMAGE, file=sys.stderr)
                return 1
            fallback, fallback_note = VENDOR_IMAGE, "the vendor image from the root filesystem"

        print("about to flash   %s  (%d bytes, sha256 %s)"
              % (lay.staged, meta["bytes"], meta["sha256"][:16]))
        print("revert target    %s  (%s)" % (fallback, fallback_note))
        print("")
        print("EVERY INVOCATION OF THIS CONFIGURATION HALTS THE COPROCESSOR.")
        print("Its last three lines are `init / targets / reset halt`, so")
        print("there is no read-only use of this tooling.")
        if not args.yes_flash:
            print("")
            print("REFUSED: pass --yes-flash. This verb writes flash.",
                  file=sys.stderr)
            return 1

        # The pending record is written BEFORE the flash, not after. A power
        # cut between the write and the record would otherwise leave an
        # unconfirmed image with nothing marking it unconfirmed, and the
        # boot-time revert would not know to act.
        board.write_json(lay.pending, {
            "sha256": meta["sha256"], "bytes": meta["bytes"],
            "label": meta.get("label", ""), "revert_to": fallback,
            "stage": "about to write",
        })

        # BEFORE the write, so an interruption leaves a line saying what was
        # in flight. This is the entry that was missing when a torn-down
        # session left a board nobody could account for.
        journal(board, "flash-begin", "%s %d bytes revert_to=%s"
                % (meta["sha256"][:16], meta["bytes"], fallback))

        out, rc = board.sudo(
            "openocd -f %s -c 'program %s verify reset exit %s'"
            % (OPENOCD_CFG, lay.staged, M7_BASE), timeout=900)
        print("")
        print("--- OpenOCD ---")
        for line in out.strip().splitlines()[-25:]:
            print("  %s" % line)
        if rc != 0:
            print("")
            print("FAILED: OpenOCD exited %d. The pending record is left in "
                  "place, so the next Linux boot reverts." % rc,
                  file=sys.stderr)
            return 1

        # An independent read-back. `program ... verify` is OpenOCD checking
        # its own write; this dumps the flash and hashes it here.
        out, rc = board.sudo(
            "openocd -f %s -c 'dump_image /tmp/x8m7-readback.bin %s %d' "
            "-c 'reset run' -c 'exit'"
            % (OPENOCD_CFG, "0x08000000", meta["bytes"]), timeout=900)
        back = board.sha256("/tmp/x8m7-readback.bin")
        board.sudo("rm -f /tmp/x8m7-readback.bin")
        if back != meta["sha256"]:
            journal(board, "flash-readback-mismatch",
                    "wrote=%s read=%s" % (meta["sha256"][:16],
                                          (back or "nothing")[:16]))
            print("FAILED: the flash reads back as %s and the image is %s."
                  % (back, meta["sha256"]), file=sys.stderr)
            print("This is a transfer-integrity failure, not an "
                  "authenticity one. The pending record stands.",
                  file=sys.stderr)
            return 1
        journal(board, "flash-written", meta["sha256"][:16])
        print("")
        print("written, and the flash reads back equal to the image")
        board.write_json(lay.pending, {
            "sha256": meta["sha256"], "bytes": meta["bytes"],
            "label": meta.get("label", ""), "revert_to": fallback,
            "stage": "written, awaiting the gate",
        })
        print("")
        print("STILL ON TRIAL. `gate` asks the firmware to identify itself,")
        print("and `confirm` is the only thing that marks it good.")
        return 0
    finally:
        board.close()


def gate_result(host, expect_appid, expect_version):
    """Ask the firmware to speak for itself over the link.

    The flashing tool's exit status says a write happened. It says nothing
    about whether the image runs, and those are the two claims this whole
    design keeps apart.
    """
    import x8link
    try:
        transport = x8link.RelayOverSsh(host)
    except x8link.LinkError as exc:
        return False, "could not open the link: %s" % exc
    client = x8link.Client(transport)
    try:
        client.whoami()
    except x8link.MajorMismatch as exc:
        return False, "the firmware refused our major: %s" % exc
    except x8link.LinkError as exc:
        return False, ("the coprocessor did not answer whoami: %s" % exc)
    finally:
        transport.close()
    fields = client.fields()
    appid = fields.get("appid", "")
    if expect_appid and expect_appid not in appid:
        return False, ("appid is %r and %r was expected"
                       % (appid, expect_appid))
    if expect_version and expect_version not in appid:
        return False, "the version in %r is not %r" % (appid, expect_version)
    return True, "whoami answered: appid %r" % appid


def cmd_gate(args):
    board = Board(args.host, need_password())
    try:
        pending = board.read_json(board.layout().pending)
        if not pending:
            print("nothing is on trial, so there is nothing for the gate to "
                  "decide")
            return 0
        ok, note = gate_result(args.host, args.expect_appid,
                               args.expect_version)
        print("gate: %s" % ("PASS" if ok else "FAIL"))
        print("  %s" % note)
        if not ok:
            print("")
            print("The image stays on trial. `revert --yes-flash` puts the")
            print("previous one back now; the next Linux boot does it anyway")
            print("if x8m7confirm.service is installed.")
        return 0 if ok else 1
    finally:
        board.close()


def cmd_confirm(args):
    board = Board(args.host, need_password())
    try:
        lay = board.layout()
        pending = board.read_json(lay.pending)
        if not pending:
            print("nothing is on trial.")
            return 0
        ok, note = gate_result(args.host, args.expect_appid,
                               args.expect_version)
        if not ok:
            print("REFUSED, and nothing was marked good: %s" % note,
                  file=sys.stderr)
            print("Confirming without the gate would record an image as "
                  "working on the strength of the flashing tool's exit "
                  "status, which is a claim about the writer and not about "
                  "the firmware.", file=sys.stderr)
            return 1
        # The image just confirmed becomes what a later revert goes back to.
        board.sudo("cp -f %s %s" % (lay.staged, lay.previous))
        board.write_json(lay.current, {
            "sha256": pending["sha256"], "bytes": pending["bytes"],
            "label": pending.get("label", ""), "confirmed": True,
            "gate": note,
        })
        board.sudo("rm -f %s" % lay.pending)
        journal(board, "confirmed", "%s %s"
                % (pending["sha256"][:16], pending.get("label", "")))
        print("confirmed. %s" % note)
        print("This image is now the revert target for the next one.")
        return 0
    finally:
        board.close()


def cmd_revert(args):
    board = Board(args.host, need_password())
    try:
        lay = board.layout()
        pending = board.read_json(lay.pending)
        target = (pending or {}).get("revert_to") or VENDOR_IMAGE
        out, _ = board.sudo("test -f %s && echo yes || echo no" % target)
        if not out.strip().endswith("yes"):
            print("REFUSED: %s is not on the board, so there is nothing to "
                  "write." % target, file=sys.stderr)
            return 1
        print("revert target %s" % target)
        if not args.yes_flash:
            print("REFUSED: pass --yes-flash. This verb writes flash.",
                  file=sys.stderr)
            return 1
        out, rc = board.sudo(
            "openocd -f %s -c 'program %s verify reset exit %s'"
            % (OPENOCD_CFG, target, M7_BASE), timeout=900)
        for line in out.strip().splitlines()[-15:]:
            print("  %s" % line)
        if rc != 0:
            print("FAILED: OpenOCD exited %d" % rc, file=sys.stderr)
            return 1
        if pending:
            failed = board.read_json(lay.failed) or {"digests": []}
            digests = failed.get("digests", [])
            if pending["sha256"] not in digests:
                digests.append(pending["sha256"])
            board.write_json(lay.failed, {"digests": digests})
            board.sudo("rm -f %s" % lay.pending)
            print("")
            print("%s recorded as failed, so `stage` refuses it again."
                  % pending["sha256"][:16])
            journal(board, "revert-failed-image", pending["sha256"][:16])
        journal(board, "reverted", "")
        print("reverted.")
        return 0
    finally:
        board.close()


REVERT_UNIT_TEXT = """\
[Unit]
# Undo a coprocessor flash that was never confirmed.
#
# WHY THIS EXISTS AS A BOOT-TIME UNIT. There is no bootloader on the
# Cortex-M7 to choose between two images, so the revert needs code of ours to
# run. Pending state is on disk rather than in memory, so a power cut during
# the confirmation window still reverts - the reboot is what triggers it.
#
# WHAT IT CANNOT COVER: a Linux side that does not boot. The coprocessor then
# stays on the unconfirmed image. It is still recoverable, because serial wire
# debug answers whether or not that core is running, but the recovery is
# manual. A second slot and a selector on the coprocessor would close that,
# and the flash geometry allows one.
#
# IT WAITS FOR THE FILESYSTEM HOLDING THE PENDING RECORD. If that never
# mounts there is no record to read, the condition below is false and
# nothing runs - a revert with no record would have to guess its target.
Description=Revert an unconfirmed Cortex-M7 image
RequiresMountsFor=@STATE@
After=local-fs.target
ConditionPathExists=@STATE@/pending.json

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=@SCRIPT@

[Install]
WantedBy=multi-user.target
"""


def revert_unit(lay, script_path):
    return (REVERT_UNIT_TEXT.replace("@STATE@", lay.dir)
            .replace("@SCRIPT@", script_path))


def revert_script(lay):
    return REVERT_SCRIPT_TEXT.replace("@STATE@", lay.dir)


REVERT_SCRIPT_TEXT = """\
#!/bin/sh
# Installed by tools/m7load.py prepare. Reverts a coprocessor image
# that was flashed and never confirmed.
#
# The pending record names what to go back to, because the decision about
# the revert target was taken before the flash - when the previous image was
# still known - rather than here, where it would have to be guessed.
set -e
P=@STATE@/pending.json
[ -f "$P" ] || exit 0
TARGET=$(sed -n 's/.*"revert_to"[^"]*"\\([^"]*\\)".*/\\1/p' "$P" | head -1)
if [ -z "$TARGET" ] || [ ! -f "$TARGET" ]; then
  echo "x8m7revert: no usable revert target in $P; leaving the coprocessor"
  echo "x8m7revert: alone rather than writing something unverified"
  exit 1
fi
echo "x8m7revert: an unconfirmed image is on the coprocessor, writing $TARGET"
openocd -f /usr/arduino/extra/openocd_script-imx_gpio.cfg \\
        -c "program $TARGET verify reset exit 0x8000000"
SHA=$(sed -n 's/.*"sha256"[^"]*"\\([^"]*\\)".*/\\1/p' "$P" | head -1)
mkdir -p @STATE@
echo "{\\"digests\\": [\\"$SHA\\"]}" > @STATE@/failed.json
rm -f "$P"
echo "x8m7revert: reverted, and the image was recorded as failed"
"""


def pin_key(board, pub_path, repin):
    """Pin `pub_path` on the board with the checker beside it. 0 on success.

    A different key already pinned is refused without `--repin`: replacing
    it changes which images this board will accept, and that is a decision,
    not a side effect of re-running `prepare`. The checker itself is
    refreshed every time, so the board runs the same code as this host.
    """
    import io
    try:
        want = imgsign.load_public(pub_path)
    except (ecdsa_p256.SignatureError, OSError) as exc:
        print("FAILED: could not read the public key %s: %s"
              % (pub_path, exc), file=sys.stderr)
        return 1
    have = pinned_point(board)
    if have is not None and have != want and not repin:
        print("REFUSED: a different signing key is already pinned at %s. "
              "Pass --repin to replace it; the board will then refuse images "
              "signed with the old one." % PIN_KEY, file=sys.stderr)
        return 1
    sftp = board.client.open_sftp()
    with open(pub_path, "rb") as fh:
        sftp.putfo(io.BytesIO(fh.read()), "/tmp/x8m7-pub.h")
    for name in PIN_TOOLS:
        with open(os.path.join(HERE, name), "rb") as fh:
            sftp.putfo(io.BytesIO(fh.read()), "/tmp/x8m7-%s" % name)
    sftp.close()
    steps = ["install -d -m 755 %s" % PIN_DIR,
             "install -m 644 /tmp/x8m7-pub.h %s" % PIN_KEY]
    steps += ["install -m 644 /tmp/x8m7-%s %s/%s" % (n, PIN_DIR, n)
              for n in PIN_TOOLS]
    steps.append("rm -f /tmp/x8m7-pub.h %s"
                 % " ".join("/tmp/x8m7-%s" % n for n in PIN_TOOLS))
    out, rc = board.sudo(" && ".join(steps))
    if rc != 0:
        print("FAILED to pin the key: %s" % out.strip()[:300],
              file=sys.stderr)
        return 1
    if pinned_point(board) != want:
        print("FAILED: the key read back from %s is not the one written."
              % PIN_KEY, file=sys.stderr)
        return 1
    note = "unchanged" if have == want else ("replaced" if have else "pinned")
    print("signing key: %s at %s, with the checker beside it"
          % (note, PIN_KEY))
    journal(board, "key-" + note, PIN_KEY)
    return 0


def cmd_prepare(args):
    """Make a board ready for the trial-and-revert cycle. Idempotent.

    Three things: the hold on the vendor's boot-time reflash, the boot-time
    revert, and the signing key the board checks images against. On this
    project's image the hold ships inside the image, so nothing is written
    for it; a stock image gets it as an administrator drop-in in /etc.
    """
    import io
    board = Board(args.host, need_password())
    try:
        probe = board.probe()
        lay = board.layout()
        sftp = board.client.open_sftp()

        if probe.get("reflash_unit") != "1":
            print("vendor reflash: no %s on this image, nothing to hold"
                  % REFLASH_UNIT)
        elif probe.get("reflash_held", "0") not in ("", "0"):
            print("vendor reflash: already held")
        else:
            sftp.putfo(io.BytesIO(HOLD_TEXT.encode("utf-8")),
                       "/tmp/x8m7-hold.conf")
            out, rc = board.sudo(
                "install -d -m 755 %s && install -m 644 /tmp/x8m7-hold.conf "
                "%s && rm -f /tmp/x8m7-hold.conf && systemctl daemon-reload"
                % (posixpath.dirname(HOLD_LOCAL), HOLD_LOCAL))
            if rc != 0:
                print("FAILED to write the hold: %s" % out.strip()[:300],
                      file=sys.stderr)
                return 1
            print("vendor reflash: held by %s" % HOLD_LOCAL)
            journal(board, "hold-installed", HOLD_LOCAL)

        # The script goes where the image lets it be written.
        script = None
        for d in REVERT_SCRIPT_DIRS:
            _, rc = board.sudo("install -d -m 755 %s && touch %s/.x8m7w && "
                               "rm -f %s/.x8m7w" % (d, d, d))
            if rc == 0:
                script = posixpath.join(d, "x8m7revert")
                break
        if script is None:
            print("FAILED: none of %s can be written, so the revert has "
                  "nowhere to live." % ", ".join(REVERT_SCRIPT_DIRS),
                  file=sys.stderr)
            return 1
        sftp.putfo(io.BytesIO(revert_script(lay).encode("utf-8")),
                   "/tmp/x8m7revert")
        sftp.putfo(io.BytesIO(revert_unit(lay, script).encode("utf-8")),
                   "/tmp/x8m7confirm.service")
        sftp.close()
        out, rc = board.sudo(
            "install -d -m 755 %s && "
            "install -m 755 /tmp/x8m7revert %s && "
            "install -m 644 /tmp/x8m7confirm.service %s && "
            "rm -f /tmp/x8m7revert /tmp/x8m7confirm.service && "
            "systemctl daemon-reload && "
            "systemctl enable x8m7confirm.service"
            % (lay.dir, script, REVERT_UNIT_PATH))
        if out.strip():
            print(out.strip())
        if rc != 0:
            return 1
        print("revert at boot: %s, enabled; it runs only when %s exists"
              % (script, lay.pending))
        journal(board, "revert-installed", script)

        if pin_key(board, args.pub, args.repin) != 0:
            return 1

        print("")
        print("what a flash needs from this board, read again")
        ok = print_preflight(board.probe(fresh=True))
        if ok and lay.dir == DATA_STATE_DIR:
            print("")
            print("This image keeps its configuration with tools/x8state.py;")
            print("capture it there so a reflash of the board keeps these.")
        return 0 if ok else 1
    finally:
        board.close()


# ------------------------------------------------- rehearsal and selftest
def cmd_rehearse(args):
    """Present bad images and show each one refused. No board, no flash.

    The plan for this project asks for exactly this: an unsigned image, a
    truncated one, and an image built for the other core, each refused by
    name. Running it needs no hardware, so there is no excuse for not having
    run it.
    """
    try:
        from cryptography.hazmat.primitives.asymmetric import ec
        from cryptography.hazmat.primitives import hashes
        from cryptography.hazmat.primitives.serialization import (
            Encoding, PublicFormat)
    except ImportError:
        print("REFUSED: the rehearsal signs test images and needs the "
              "signing library", file=sys.stderr)
        return 2

    import struct
    import tempfile
    key = ec.generate_private_key(ec.SECP256R1())
    point_bytes = key.public_key().public_bytes(Encoding.X962,
                                                PublicFormat.UncompressedPoint)
    other = ec.generate_private_key(ec.SECP256R1())

    def sign(image, core, with_key):
        magic = imgsign.MAGIC[core]
        sig = with_key.sign(imgsign.signed_message(image, magic),
                            ec.ECDSA(hashes.SHA256()))
        return image + sig + struct.pack("<H", len(sig)) + magic

    image = bytes(range(256)) * 16
    tmp = tempfile.mkdtemp(prefix="m7load-rehearse-")
    hdr = os.path.join(tmp, "update_pubkey.h")
    with open(hdr, "w", encoding="utf-8") as fh:
        fh.write("static const unsigned char k[65] = {\n")
        fh.write(", ".join("0x%02x" % b for b in point_bytes))
        fh.write("\n};\n")

    cases = [
        ("a correctly signed image for this core", sign(image, "m7", key),
         True),
        ("an unsigned image", image, False),
        ("an image signed for the other core", sign(image, "m4", key), False),
        ("an image signed by a different key", sign(image, "m7", other),
         False),
        ("a truncated image", sign(image, "m7", key)[:-1], False),
        ("an image with one byte changed",
         bytes(bytearray(sign(image, "m7", key))[:50]
               + bytearray([0xff])
               + bytearray(sign(image, "m7", key))[51:]), False),
    ]
    fails = []
    for name, blob, should_pass in cases:
        path = os.path.join(tmp, "case.bin")
        with open(path, "wb") as fh:
            fh.write(blob)
        try:
            local_verify(path, hdr)
            accepted, why = True, "accepted"
        except SystemExit:
            accepted, why = False, "refused"
        mark = "ok  " if accepted == should_pass else "FAIL"
        if accepted != should_pass:
            fails.append(name)
        print("  %s %-45s %s" % (mark, name, why))
    print("")
    print("# %d case(s), %d failure(s); 5 of them exist to show a refusal"
          % (len(cases), len(fails)))
    print("# RESULT %s" % ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def cmd_selftest(args):
    fails = []
    for p in ecdsa_p256.self_check():
        fails.append("ecdsa_p256: %s" % p)

    # The revert texts, for both layouts. The script has to name the paths
    # this tool writes, or a revert reads a file nobody writes and does
    # nothing while reporting success.
    for state_dir in (DATA_STATE_DIR, STOCK_STATE_DIR):
        lay = Layout(state_dir)
        for sdir in REVERT_SCRIPT_DIRS:
            script_path = posixpath.join(sdir, "x8m7revert")
            unit, script = revert_unit(lay, script_path), revert_script(lay)
            tag = "%s, script in %s" % (state_dir, sdir)
            for needed in ("P=%s" % lay.pending, "revert_to", "sha256",
                           "> %s" % lay.failed):
                if needed not in script:
                    fails.append("%s: the revert script does not mention %s"
                                 % (tag, needed))
            if "ConditionPathExists=%s\n" % lay.pending not in unit:
                fails.append("%s: the unit's condition does not name the "
                             "pending record, so it would run every boot"
                             % tag)
            if "RequiresMountsFor=%s\n" % lay.dir not in unit:
                fails.append("%s: the unit does not wait for the state's "
                             "filesystem" % tag)
            if "ExecStart=%s\n" % script_path not in unit:
                fails.append("%s: the unit does not run the installed "
                             "script" % tag)
            if "@" in unit or "@" in script:
                fails.append("%s: a placeholder survived" % tag)
            if "0x8000000" not in script:
                fails.append("%s: the revert script does not write bank 1"
                             % tag)
    # The flashing address has to be bank 1, or this writes over the other
    # core's image.
    if M7_BASE not in ("0x8000000", "0x08000000"):
        fails.append("the flash base %s is not bank 1" % M7_BASE)

    # The hold empties ExecStart only: the same unit loads the bridge
    # modules in ExecStartPre and ExecStartPost.
    if "\nExecStart=\n" not in HOLD_TEXT or HOLD_MARK not in HOLD_TEXT:
        fails.append("the hold does not empty ExecStart with the marker")
    if "ExecStartPre" in HOLD_TEXT or "ExecStartPost" in HOLD_TEXT:
        fails.append("the hold touches the module-loading steps")

    # The layout choice and the preflight, on each kind of board. Six of
    # these exist to show a refusal.
    ready = {"data_mounted": "1", "data_in_fstab": "1", "reflash_unit": "1",
             "reflash_held": "1", "revert_unit": "enabled",
             "python3": "/usr/bin/python3", "openocd": "/usr/bin/openocd",
             "openocd_cfg": "1", "byte_pipe": "1", "key_pinned": "1"}
    stock = dict(ready, data_mounted="0", data_in_fstab="0")
    cases = [
        ("this project's image, ready", ready, DATA_STATE_DIR, []),
        ("a stock image, prepared", stock, STOCK_STATE_DIR, []),
        ("an image with no reflash unit", dict(stock, reflash_unit="0",
                                               reflash_held="0"),
         STOCK_STATE_DIR, []),
        ("/data in fstab, not mounted", dict(ready, data_mounted="0"),
         None, ["state record"]),
        ("a stock image, not prepared", dict(stock, reflash_held="0",
                                             revert_unit="disabled"),
         STOCK_STATE_DIR, ["vendor reflash held", "revert at boot"]),
        ("no python3", dict(stock, python3=""), STOCK_STATE_DIR,
         ["python3, for the gate"]),
        ("no byte pipe", dict(stock, byte_pipe="0"), STOCK_STATE_DIR,
         ["byte pipe /dev/x8h7_ui"]),
        ("no openocd", dict(stock, openocd="", openocd_cfg="0"),
         STOCK_STATE_DIR, ["openocd", "openocd config"]),
        ("revert unit absent", dict(ready, revert_unit=""), DATA_STATE_DIR,
         ["revert at boot"]),
        ("no signing key pinned", dict(ready, key_pinned="0"),
         DATA_STATE_DIR, ["signing key pinned"]),
    ]
    for name, probe, want_dir, want_bad in cases:
        try:
            got_dir = choose_layout(probe).dir
        except Refused:
            got_dir = None
        bad = [n for ok, n, _ in preflight_rows(probe) if not ok]
        if got_dir != want_dir or bad != want_bad:
            fails.append("preflight, %s: state %s, refused %s; wanted %s, %s"
                         % (name, got_dir, bad, want_dir, want_bad))
    # The probe text is parsed by the same function that reads the board.
    sample = parse_probe("data_mounted=1\npython3=/usr/bin/python3\nnoise\n")
    if sample != {"data_mounted": "1", "python3": "/usr/bin/python3"}:
        fails.append("parse_probe read %r" % sample)
    for marker in ("@CFG@", "@VENDOR@", "@SHIPPED@", "@PIN@"):
        if marker in PROBE:
            fails.append("the probe still holds %s" % marker)

    # The board's verdict, read from the checker's own output. Three of
    # these exist to show a refusal.
    good = ("file x\n  core         m7\n  image        4 bytes, sha256 ab12\n"
            "  signature    71 bytes\n  VERDICT      valid\n")
    for name, out, rc, want in (
            ("a valid check", good, 0, (True, "ab12")),
            ("a signature that does not verify",
             good.replace("VERDICT      valid", "VERDICT      NOT VALID"), 1,
             (False, "ab12")),
            ("valid text with a failing exit", good, 1, (False, "ab12")),
            ("a refusal with no verdict", "REFUSED: no magic\n", 2,
             (False, None))):
        got = parse_board_check(out, rc)
        if got != want:
            fails.append("board check, %s: read %r, wanted %r"
                         % (name, got, want))
    print("")
    print("# %d failure(s)" % len(fails))
    for f in fails:
        print("  FAIL " + f)
    print("# RESULT %s" % ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd")
    for name in ("status", "preflight", "prepare", "flash", "gate",
                 "confirm", "revert", "install-revert"):
        s = sub.add_parser(name)
        s.add_argument("--host", required=True)
        if name in ("flash", "revert"):
            s.add_argument("--yes-flash", action="store_true")
        if name in ("gate", "confirm"):
            s.add_argument("--expect-appid", default="portenta-x8-m7")
            s.add_argument("--expect-version", default="")
        if name in ("prepare", "install-revert"):
            s.add_argument("--pub", default=DEFAULT_PUB,
                           help="the public key the board will check every "
                                "image against (default: %(default)s)")
            s.add_argument("--repin", action="store_true",
                           help="replace a different key already pinned")
    st = sub.add_parser("stage")
    st.add_argument("--host", required=True)
    st.add_argument("--image", required=True)
    st.add_argument("--pub", required=True)
    st.add_argument("--label", default="")
    sub.add_parser("rehearse")
    sub.add_parser("selftest")
    args = ap.parse_args()
    if args.cmd is None:
        ap.print_help()
        return 2
    verbs = {"status": cmd_status, "preflight": cmd_preflight,
             "prepare": cmd_prepare, "stage": cmd_stage, "flash": cmd_flash,
             "gate": cmd_gate, "confirm": cmd_confirm, "revert": cmd_revert,
             # The old name, kept so earlier instructions still work.
             "install-revert": cmd_prepare,
             "rehearse": cmd_rehearse, "selftest": cmd_selftest}
    try:
        return verbs[args.cmd](args)
    except Refused as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
