#!/usr/bin/env python3
"""Capture this board's configuration, and put it back on a fresh image.

    python tools/x8state.py list                        what is managed, and why
    python tools/x8state.py capture --host H --out DIR  pull it into a bundle
    python tools/x8state.py verify DIR                  the copy is intact; no board
    python tools/x8state.py plan DIR                    what restore would do; no board
    python tools/x8state.py restore --host H DIR        write it back
    python tools/x8state.py selftest                    bundle logic, no board

WHY THIS EXISTS. This board has a single read-write root and no user-data
partition, measured: `/dev/mmcblk2p2` is 14.5 GB of 14.6 GB and there is no
second partition to keep anything in. So **everything that makes this board
what it is would be destroyed by a reflash**, and a reflash is also the only
documented way to change the kernel. The configuration currently lives in
seven places under `/etc` and `/usr/local` and nowhere else.

The vendor's newer boards solve this with a user-data partition preserved
across a flash. This board has none, and one cannot be added while the root
filesystem is mounted - shrinking a mounted ext4 filesystem is not possible,
so the partition has to be carved during a reflash rather than before one.
That is written up in docs/OTA.md. Until then, this bundle is the thing that
makes a reflash survivable, and after then it is what populates the new
partition.

NO KEY IS EVER CAPTURED. The wireless profile under
/etc/NetworkManager/system-connections/ contains a pre-shared key. Capture
writes the profile with that line REMOVED and records that it did so; restore
reads the key from the X8_WIFI_PSK environment variable and refuses without
it. A bundle is a file that gets copied to other machines and into archives,
and a credential inside one is a credential in all of those places.

RESTORE HAS NOT BEEN EXERCISED AGAINST A FRESH IMAGE. It has been exercised
against this board, where most items already match, which tests the transport
and the file writing and does NOT test the case it exists for. `plan` is
therefore the verb to trust so far, and the gap is stated here rather than
discovered during a recovery.

EVERY BUNDLE CAPTURED BEFORE 2026-12-01 IS CORRUPT. Discard them. The
elevation prompt was being merged into captured content, so every file in
them begins with the ten bytes `Password: ` and every recorded board fact
reads `Password: <value>`. `verify` reports those bundles intact, because the
hash was computed over the corrupted bytes - so the check cannot be used to
tell a good bundle from a bad one here, and the date is the only test. Fixed
in `sudo_run`, which now silences the prompt, and `capture` refuses outright
if it ever sees content starting that way again.
"""

import argparse
import hashlib
import io
import json
import os
import posixpath
import re
import shutil
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
if HERE not in sys.path:
    sys.path.insert(0, HERE)

USER = "fio"

# Each item carries the reason it is here. An item with no stated consequence
# is an item nobody can decide to drop later.
#
#   path     : where it lives on the board
#   mode     : the mode restore sets, because a profile readable by everyone
#              is a different thing from one readable by root
#   secret   : a regular expression whose matching LINES are stripped on
#              capture and must be supplied again on restore
#   from_repo: restore pushes the repository's copy rather than the captured
#              one, because the repository is the source of truth for code
#   after    : commands to run once this item is in place
ITEMS = [
    {
        "key": "arp",
        "path": "/etc/sysctl.d/10-arp-dualhome.conf",
        "mode": 0o644,
        "why": "both interfaces sit on one subnet; without this each one "
               "answers address resolution for the other's address and the "
               "router caches the board at the wrong hardware address, "
               "dropping sessions with nothing in any log",
        "repo": "tools/10-arp-dualhome.conf",
        "from_repo": True,
        "after": ["sysctl -p /etc/sysctl.d/10-arp-dualhome.conf"],
    },
    {
        "key": "mdns",
        "path": "/etc/systemd/resolved.conf.d/10-mdns-to-avahi.conf",
        "mode": 0o644,
        "why": "two multicast responders claimed this board's name and "
               "disagreed; resolution from a host took 10.8 s and failed 1 "
               "in 5 until one owner was chosen",
        "repo": "tools/10-mdns-to-avahi.conf",
        "from_repo": True,
        "after": ["systemctl restart systemd-resolved",
                  "systemctl restart avahi-daemon"],
    },
    {
        "key": "ifpin",
        "path": "/etc/avahi/avahi-daemon.conf",
        "mode": 0o644,
        "why": "with both interfaces holding an address on one subnet, the "
               "responder published one name with two addresses, saw its own "
               "announcement arrive on the other interface, read it as a "
               "foreign claim and renamed the board to portenta-x8-2 - after "
               "which the name resolved 7 times in 10 and took 6.8 s, "
               "through the router's unicast answer rather than multicast",
        "after": ["grep -E '^allow-interfaces' /etc/avahi/avahi-daemon.conf",
                  "systemctl restart avahi-daemon"],
    },
    {
        "key": "ifswitch",
        "path": "/etc/NetworkManager/dispatcher.d/50-avahi-iface",
        "mode": 0o755,
        "why": "pinning the responder to the wired interface alone would "
               "leave no name at all when the wired carrier drops, which is "
               "the one condition the wireless path exists for; this moves "
               "the allowed interface to whichever one holds an address, "
               "preferring the wired path",
        "repo": "tools/50-avahi-iface",
        "from_repo": True,
    },
    {
        "key": "ifboot",
        "path": "/etc/systemd/system/avahi-iface.service",
        "mode": 0o644,
        "why": "the dispatcher only fires on NetworkManager events, so a "
               "board that boots with no wired address never ran it and kept "
               "publishing on an interface that had none - reachable by "
               "address and unreachable by name; this evaluates the state the "
               "board boots into",
        "repo": "tools/avahi-iface.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable avahi-iface.service",
                  "systemctl start avahi-iface.service"],
    },
    {
        "key": "usbser",
        "path": "/usr/local/sbin/x8-usb-serial",
        "mode": 0o755,
        "why": "this image has no debug-bridge daemon, which is the vendor's "
               "route to a shell over the device port, so a workstation "
               "plugged into it saw nothing at all; the kernel carries the "
               "serial gadget function, so an ordinary port costs no extra "
               "software on either side and works when the network does not",
        "repo": "tools/x8-usb-serial",
        "from_repo": True,
    },
    {
        "key": "usbserunit",
        "path": "/etc/systemd/system/x8-usb-serial.service",
        "mode": 0o644,
        "why": "presents the port at boot, which is most of its value: the "
               "cases it covers are a board that has not finished booting and "
               "one whose network configuration is being changed",
        "repo": "tools/x8-usb-serial.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8-usb-serial.service",
                  "systemctl start x8-usb-serial.service"],
    },
    {
        "key": "drvopt",
        "path": "/etc/systemd/system/stm32h7-program.service.d/x8h7-params.conf",
        "mode": 0o644,
        "why": "the exchange check field is a load-time module argument, "
               "because it selects a wire format and writing it under a "
               "running link would change the length this end clocks without "
               "changing the length the coprocessor arms for. The vendor's "
               "loader uses insmod, which ignores modprobe.d, so this drop-in "
               "is the only place the argument can be set - and it resets the "
               "command list so it runs before the vendor's script rather "
               "than after it, which a reflash would silently undo. It also "
               "carries the link clock, which is writable while running but "
               "needs a boot default",
        "repo": "tools/x8h7-params.conf",
        "from_repo": True,
        "after": ["systemctl daemon-reload"],
    },
    {
        "key": "m7revert",
        "path": "/usr/local/sbin/x8m7revert",
        "mode": 0o755,
        "why": "undoes a coprocessor image that was flashed and never "
               "confirmed. There is no bootloader on that core to choose "
               "between two images, so this script on the next boot of this "
               "processor is the whole rollback - and it is needed exactly "
               "when a flash has gone wrong, which is the worst time to find "
               "it missing. `tools/m7load.py install-revert` writes it, so "
               "that is the faster way back than a restore",
    },
    {
        "key": "m7revertunit",
        "path": "/etc/systemd/system/x8m7confirm.service",
        "mode": 0o644,
        "why": "runs the revert above, and only when a pending record exists "
               "- its ConditionPathExists means an ordinary boot does "
               "nothing. Installed by `tools/m7load.py install-revert`, which "
               "generates both from strings it holds rather than from files "
               "in the repository, so a capture is the only copy here. "
               "ENABLED BY THE RESTORE, which until 2026-12-07 only copied "
               "it: the new image carried the unit with no enable link, so "
               "a failed flash would not have been reverted. The record it "
               "reads is on /data, outside every bank, so no bundle carries "
               "it",
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8m7confirm.service"],
    },
    {
        "key": "resync",
        "path": "/usr/local/sbin/x8h7-resync",
        "mode": 0o755,
        "why": "the coprocessor has its own reset line, so rebooting this "
               "processor leaves a desynchronized link desynchronized - it "
               "stayed dead across two root filesystems and several reboots "
               "until the coprocessor was reset",
        "repo": "tools/x8h7-resync",
        "from_repo": True,
    },
    {
        "key": "resyncunit",
        "path": "/etc/systemd/system/x8h7-resync.service",
        "mode": 0o644,
        "why": "runs the reset at boot, where the condition it repairs is "
               "invisible: testing whether the coprocessor is in step means "
               "using the link that is broken",
        "repo": "tools/x8h7-resync.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8h7-resync.service"],
    },
    {
        "key": "wifi",
        "path": "/etc/NetworkManager/system-connections/x8-wifi.nmconnection",
        "mode": 0o600,
        "secret": r"^\s*psk\s*=",
        "why": "the fallback path. If the Ethernet carrier drops and nothing "
               "reboots, this profile associating by itself is the only way "
               "the board stays reachable",
        "after": ["nmcli connection reload"],
    },
    {
        "key": "avahi",
        "path": "/etc/avahi/services/x8status.service",
        "mode": 0o644,
        "why": "advertises the status page, so the board is found by name "
               "rather than by an address its lease can change",
        "repo": "tools/x8status.avahi.service",
        "from_repo": True,
    },
    {
        "key": "unit",
        "path": "/etc/systemd/system/x8status.service",
        "mode": 0o644,
        "why": "without it nothing serves the board's identity, addresses, "
               "leases and service list, which is the only way to read this "
               "board's state without already knowing which of its two "
               "addresses is answering",
        "repo": "tools/x8status.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8status.service",
                  "systemctl restart x8status.service"],
    },
    {
        "key": "statusd",
        "path": "/usr/local/lib/x8status/statusd.py",
        "mode": 0o644,
        "why": "the page's program. Restored from the repository rather than "
               "from the capture, so an old bundle can never reinstate a "
               "copy of code the repository has since corrected - and this "
               "file has already carried three defects that each reported "
               "something false about the board",
        "repo": "tools/statusd.py",
        "from_repo": True,
    },
    {
        "key": "whoami",
        "path": "/usr/local/lib/x8status/whoami.py",
        "mode": 0o644,
        "why": "the vendored report grammar the page emits and checks itself "
               "against",
        "repo": "shared/whoami.py",
        "from_repo": True,
    },
    {
        "key": "fstab",
        "path": "/etc/fstab",
        "mode": 0o644,
        "why": "mounts the data partition shared by both banks at /data. A "
               "bank written from an image carries the image's own table "
               "without that line, so the partition, and the persistent "
               "store kept on it, would silently stop being mounted. The "
               "line is by label, so the repository copy names no one "
               "unit's filesystem, and nofail keeps a missing partition "
               "from stopping the boot",
        "repo": "tools/fstab",
        "from_repo": True,
        "after": ["mkdir -p /data",
                  "systemctl daemon-reload",
                  "findmnt /data || mount /data"],
    },
    {
        "key": "pstore",
        "path": "/usr/local/sbin/x8-pstore",
        "mode": 0o755,
        "why": "attaches the persistent store file on /data and loads "
               "pstore_blk against it. Without it a reset leaves no record "
               "of its own lead-up, and the reset seen during a driver swap "
               "on 2026-12-07 could not be diagnosed for exactly that reason",
        "repo": "tools/x8-pstore",
        "from_repo": True,
    },
    {
        "key": "pstoreunit",
        "path": "/etc/systemd/system/x8-pstore.service",
        "mode": 0o644,
        "why": "runs the store setup after /data mounts and archives the "
               "previous boot's records there; the system's own archiver "
               "runs before that mount and always finds the store empty",
        "repo": "tools/x8-pstore.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8-pstore.service",
                  "systemctl start x8-pstore.service"],
    },
    {
        "key": "precrash",
        "path": "/usr/local/sbin/x8-precrash",
        "mode": 0o755,
        "why": "copies kernel messages and link counters to /data with "
               "every write synchronous, so the lead-up to a reset is on "
               "the partition afterwards. The persistent store cannot "
               "record a panic, and an application-processor restart on a "
               "rise to 65536 bytes left nothing for that reason",
        "repo": "tools/x8-precrash",
        "from_repo": True,
    },
    {
        "key": "precrashunit",
        "path": "/etc/systemd/system/x8-precrash.service",
        "mode": 0o644,
        "why": "starts the pre-crash log at every boot, after /data mounts. "
               "Started from a login session instead, it is killed when "
               "that session closes",
        "repo": "tools/x8-precrash.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8-precrash.service",
                  "systemctl restart x8-precrash.service"],
    },
    {
        "key": "cpufrequnit",
        "path": "/etc/systemd/system/x8-cpufreq.service",
        "mode": 0o644,
        "why": "hands the application processor's speed to the schedutil "
               "governor at every boot, so it idles at 100 MHz and rises "
               "to 1.6 GHz under load. Without it the kernel's default "
               "governor holds 1.2 GHz forever",
        "repo": "tools/x8-cpufreq.service",
        "from_repo": True,
        "after": ["systemctl daemon-reload",
                  "systemctl enable x8-cpufreq.service",
                  "systemctl start x8-cpufreq.service"],
    },
]

# State that is an ABSENCE, which a file-copying tool would otherwise lose.
#
# The coprocessor reflash hold ships inside the image at
# /usr/lib/systemd/system/stm32h7-program.service.d/hold-m7.conf. It is in
# force precisely because nothing in /etc shadows it. Restoring "the files
# that were present" would never notice, and a fresh image with a stray
# shadow would reflash the coprocessor on every boot and overwrite our image
# within one restart.
ABSENCES = [
    {
        "key": "no-hold-shadow",
        "path": "/etc/systemd/system/stm32h7-program.service.d/hold-m7.conf",
        "why": "the image's own hold must stay in force. A file here shadows "
               "it, and the vendor path then reflashes the coprocessor every "
               "boot because it reads the version over a link this kernel "
               "cannot speak and compares against an empty string",
    },
]

REPO = os.path.dirname(HERE)


def flat(path):
    return path.lstrip("/").replace("/", "__")


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def connect(host, password):
    import paramiko
    import sshtrust
    client = paramiko.SSHClient()
    sshtrust.configure(client, paramiko)
    try:
        client.connect(host, username=USER, password=password, timeout=30,
                       allow_agent=False, look_for_keys=False)
    except paramiko.BadHostKeyException as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        print(sshtrust.changed_key_help(host), file=sys.stderr)
        raise SystemExit(2)
    return client


def sudo_run(client, password, cmd, timeout=120):
    """Run one command with privilege. Returns (stdout+stderr, exit status).

    `-p ''` SILENCES THE PROMPT, AND IT IS LOAD-BEARING. Error text is wanted
    here, so stderr is merged into stdout - and sudo writes its password
    prompt to stderr, so without this every captured file began with the ten
    bytes `Password: `. A unit file starting `Password: [Unit]` does not
    parse and a script starting `Password: #!/bin/sh` does not execute, so
    restoring such a bundle wrote files that could not work. `verify` could
    not catch it either: the hash was computed over the corrupted bytes, so it
    faithfully reported the bundle intact. Measured 2026-12-01 on a fresh
    capture - every file was exactly 10 bytes longer than its source, and the
    board facts read `Password: portenta-x8`.
    """
    quoted = "'" + cmd.replace("'", "'\\''") + "'"
    stdin, stdout, stderr = client.exec_command("sudo -S -p '' sh -c %s 2>&1"
                                                % quoted, timeout=timeout)
    stdin.write(password + "\n")
    stdin.flush()
    out = stdout.read().decode("utf-8", "replace")
    rc = stdout.channel.recv_exit_status()
    return out, rc


# ---------------------------------------------------------------- the verbs

def restorable(rec):
    """Whether restore can write this record, and the reason it can.

    Returns "board" for bytes held in the bundle, "repo" for bytes taken from
    the repository, or None when there is nothing to write.

    ONE PREDICATE FOR THREE CALLERS. `plan`, `restore` and the follow-up
    command list each decided this for themselves, and they disagreed: a
    record marked `from_repo` was reported by `plan` as skippable and would
    have been written by `restore`, so the plan a person read was not the
    restore they got. The file already shares one reporting function between
    its two scan modes for the same reason.
    """
    if rec.get("restore_from_repo"):
        return "repo"
    if rec.get("present"):
        return "board"
    return None


def cmd_list(args):
    print("Files this manages, and the consequence of each being lost:")
    print("")
    for it in ITEMS:
        src = "from the repository (%s)" % it["repo"] if it.get("from_repo") \
            else ("captured; repository copy at %s" % it["repo"]
                  if it.get("repo") else "captured from the board")
        print("  %-9s %s" % (it["key"], it["path"]))
        print("            mode %04o, %s" % (it["mode"], src))
        if it.get("secret"):
            print("            CONTAINS A KEY: matching lines are stripped "
                  "on capture and")
            print("            must be supplied in X8_WIFI_PSK on restore")
        print("            why: %s" % it["why"])
        print("")
    print("State that is an absence rather than a file:")
    print("")
    for ab in ABSENCES:
        print("  %-9s %s MUST NOT EXIST" % (ab["key"], ab["path"]))
        print("            why: %s" % ab["why"])
        print("")
    print("Not managed here, and deliberately:")
    print("  - the coprocessor image itself. It is flashed over serial wire")
    print("    debug by a separate path and is not a file in this tree.")
    print("  - the hostname, which the image sets.")
    print("  - container images, which carry their own identity and store.")
    return 0


def cmd_capture(args):
    password = os.environ.get("X8_PASSWORD")
    if not password:
        print("REFUSED: set X8_PASSWORD", file=sys.stderr)
        return 1
    out = os.path.abspath(args.out)
    # REFUSED RATHER THAN DOCUMENTED. A bundle holds the wireless network's
    # name and the board's own identifiers. The key is stripped and that is
    # verified, but a network name identifies a specific place, and this
    # repository is swept for exactly that class of value before anything is
    # published. A convention that bundles live elsewhere would be one
    # `git add -A` away from failing, and this repository is edited with
    # `git add -A`.
    if os.path.commonpath([out, REPO]) == REPO:
        print("REFUSED: %s is inside the repository at %s.\n"
              "  A bundle carries the wireless network's name and the "
              "board's identifiers,\n  and would be committed by the next "
              "`git add -A`. Capture it elsewhere."
              % (out, REPO), file=sys.stderr)
        return 1
    files_dir = os.path.join(out, "files")
    os.makedirs(files_dir, exist_ok=True)
    client = connect(args.host, password)
    bundle = {"captured_at": time.strftime("%Y-%m-%dT%H:%M:%S"),
              "items": [], "absences": [], "board": {}}
    try:
        for probe, key in (("hostname", "hostname"),
                           ("uname -r", "kernel"),
                           ("grep -m1 PRETTY_NAME /etc/os-release", "image")):
            text, _ = sudo_run(client, password, probe, timeout=30)
            bundle["board"][key] = text.strip()

        for it in ITEMS:
            rec = {"key": it["key"], "path": it["path"], "mode": it["mode"],
                   "why": it["why"]}
            text, rc = sudo_run(client, password,
                                "cat -- %s" % it["path"], timeout=60)
            if rc != 0:
                rec["present"] = False
                rec["note"] = "not present on the board: %s" % text.strip()[:120]
                # THE REPOSITORY POINTER IS KEPT EVEN THOUGH THE FILE WAS NOT
                # THERE. For an item the repository is the source of truth
                # for, absence on the captured board says nothing about
                # whether it can be restored - the bytes come from the
                # repository either way. Dropping the pointer here is what
                # made a bundle captured on 2026-11-30 restore nothing: it was
                # taken from a board that had just been written from an image,
                # so twelve of fourteen items recorded absent and the ten with
                # repository copies were skipped along with them.
                if it.get("from_repo"):
                    rec["restore_from_repo"] = it["repo"]
                    print("  %-9s absent on the board; will come from %s"
                          % (it["key"], it["repo"]))
                else:
                    print("  %-9s ABSENT on the board" % it["key"])
                bundle["items"].append(rec)
                continue
            rec["present"] = True
            # REFUSED RATHER THAN STORED. The elevation prompt once leaked
            # into captured content and the hash was then taken over the
            # corrupted bytes, so `verify` called the bundle intact and the
            # corruption only showed up as every file being ten bytes longer
            # than its source. A bundle stored in that state is the one a
            # later recovery reaches for, so it would write unit files
            # beginning `Password: [Unit]` onto a board whose own copies had
            # just been destroyed, and report each one as written.
            if text.startswith("Password:"):
                print("REFUSED, and no bundle was written: the content of %s "
                      "begins with the elevation prompt, so the command "
                      "channel is mixing it into captured data. Nothing here "
                      "is usable until that is fixed." % it["path"],
                      file=sys.stderr)
                return 1
            stripped = 0
            if it.get("secret"):
                keep = []
                for line in text.splitlines():
                    if re.search(it["secret"], line):
                        stripped += 1
                        keep.append("# a key was removed when this bundle was "
                                    "captured; restore supplies it again")
                    else:
                        keep.append(line)
                text = "\n".join(keep) + "\n"
            rec["secret_lines_stripped"] = stripped
            data = text.encode("utf-8")
            rec["sha256"] = sha256_bytes(data)
            rec["bytes"] = len(data)
            name = flat(it["path"])
            with open(os.path.join(files_dir, name), "wb") as fh:
                fh.write(data)
            rec["file"] = "files/%s" % name
            if it.get("from_repo"):
                rec["restore_from_repo"] = it["repo"]
            print("  %-9s captured %5d bytes%s" % (it["key"], len(data),
                  "  (%d key line(s) removed)" % stripped if stripped else ""))
            bundle["items"].append(rec)

        for ab in ABSENCES:
            text, rc = sudo_run(client, password,
                                "test -e %s && echo PRESENT || echo ABSENT"
                                % ab["path"], timeout=30)
            state = text.strip().splitlines()[-1] if text.strip() else "?"
            bundle["absences"].append({"key": ab["key"], "path": ab["path"],
                                       "why": ab["why"],
                                       "observed": state,
                                       "required": "ABSENT"})
            print("  %-9s %s (required ABSENT)" % (ab["key"], state))
            if state == "PRESENT":
                print("             NOTE: it is present now, so the hold is "
                      "shadowed on this board")
    finally:
        client.close()

    with open(os.path.join(out, "state.json"), "w", encoding="utf-8") as fh:
        json.dump(bundle, fh, indent=2, sort_keys=True)
        fh.write("\n")
    print("")
    print("bundle written to %s" % out)
    print("  no key is in it; restore needs X8_WIFI_PSK")
    return 0


def load_bundle(d):
    try:
        with open(os.path.join(d, "state.json"), "r", encoding="utf-8") as fh:
            return json.load(fh), None
    except FileNotFoundError:
        return None, "no state.json in %s" % d
    except (OSError, ValueError) as exc:
        return None, "could not read the bundle: %s" % exc


def cmd_verify(args):
    """Check a stored bundle against its own manifest. Nothing is contacted.

    THIS CHECKS THE COPY, NOT THE BOARD. A pass means the bundle still holds
    the bytes it recorded holding; it says nothing about whether the board has
    been reconfigured since. Re-capture for that.

    A bundle is written once and read during a recovery, which is the worst
    moment to discover a truncated file or a manifest that no longer matches.
    """
    b, err = load_bundle(args.dir)
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1
    patterns = [it["secret"] for it in ITEMS if it.get("secret")]
    problems = []
    claimed = set()
    checked = 0

    print("bundle captured %s" % b.get("captured_at"))
    print("  from: %s" % (b.get("board") or {}).get("hostname", "unrecorded"))
    print("")
    for rec in b.get("items", []):
        key = rec.get("key", "?")
        if not rec.get("present"):
            print("  SKIP   %-9s recorded absent on the board" % key)
            continue
        name = rec.get("file")
        if not name:
            problems.append("%s is recorded present and names no file" % key)
            print("  FAIL   %-9s present in the manifest, no file named" % key)
            continue
        claimed.add(name.replace("\\", "/"))
        path = os.path.join(args.dir, name)
        try:
            with open(path, "rb") as fh:
                data = fh.read()
        except OSError as exc:
            problems.append("%s: %s" % (key, exc))
            print("  FAIL   %-9s unreadable: %s" % (key, exc))
            continue
        digest = sha256_bytes(data)
        if rec.get("bytes") is not None and len(data) != rec["bytes"]:
            problems.append("%s is %d bytes, the manifest records %d"
                            % (key, len(data), rec["bytes"]))
            print("  FAIL   %-9s %d bytes, manifest says %d"
                  % (key, len(data), rec["bytes"]))
            continue
        if rec.get("sha256") and digest != rec["sha256"]:
            problems.append("%s does not match its recorded hash" % key)
            print("  FAIL   %-9s hash mismatch" % key)
            print("         recorded %s" % rec["sha256"])
            print("         on disk  %s" % digest)
            continue
        # A key put back by hand turns the bundle into a credential, and it
        # would then be copied wherever the bundle is copied. Every stored
        # file is checked against every key pattern, not only its own.
        leaked = [n for n, line in enumerate(
            data.decode("utf-8", "replace").splitlines(), 1)
            if any(re.search(p, line) for p in patterns)]
        if leaked:
            problems.append("%s carries a key line at line %d"
                            % (key, leaked[0]))
            print("  FAIL   %-9s A KEY IS IN THIS BUNDLE, line %d"
                  % (key, leaked[0]))
            continue
        checked += 1
        src = rec.get("restore_from_repo")
        print("  ok     %-9s %6d bytes  %s" % (key, len(data), digest[:16]))
        if src:
            local = os.path.join(REPO, src)
            if os.path.isfile(local):
                with open(local, "rb") as fh:
                    repo_digest = sha256_bytes(fh.read())
                same = ("is identical to" if repo_digest == digest
                        else "DIFFERS from")
                print("         restore writes the repository's %s, which %s "
                      "the captured copy" % (src, same))
            else:
                problems.append("%s restores from %s, which is missing"
                                % (key, src))
                print("         FAIL restore reads %s, which is not in the "
                      "repository" % src)

    files_dir = os.path.join(args.dir, "files")
    if os.path.isdir(files_dir):
        for name in sorted(os.listdir(files_dir)):
            if ("files/%s" % name) not in claimed:
                problems.append("files/%s is in the bundle and in no manifest "
                                "entry" % name)
                print("  FAIL   unclaimed file: files/%s" % name)

    print("")
    print("# %d file(s) matched, %d problem(s)" % (checked, len(problems)))
    print("# RESULT %s" % ("pass" if not problems else "FAIL"))
    return 1 if problems else 0


def cmd_plan(args):
    b, err = load_bundle(args.dir)
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1
    print("bundle captured %s" % b.get("captured_at"))
    for k, v in sorted((b.get("board") or {}).items()):
        print("  from: %-9s %s" % (k, v))
    print("")
    print("restore would write:")
    need_psk = False
    for rec in b.get("items", []):
        how = restorable(rec)
        if how is None:
            print("  SKIP   %-9s %s" % (rec["key"], rec["path"]))
            print("         it was not on the board when captured, and no "
                  "repository copy is declared for it")
            continue
        print("  WRITE  %-9s %s  mode %04o" % (rec["key"], rec["path"],
                                               rec.get("mode", 0o644)))
        if how == "repo":
            print("         source: the repository, %s%s"
                  % (rec["restore_from_repo"],
                     "" if rec.get("present")
                     else "   (absent on the captured board, which does not "
                          "matter for this one)"))
        else:
            print("         source: %s" % rec.get("file"))
        if rec.get("secret_lines_stripped"):
            need_psk = True
            print("         %d key line(s) to be supplied from X8_WIFI_PSK"
                  % rec["secret_lines_stripped"])
    print("")
    print("restore would ensure these do NOT exist:")
    for ab in b.get("absences", []):
        print("  REMOVE %-9s %s" % (ab["key"], ab["path"]))
    print("")
    print("then run, in order:")
    for cmd in restore_commands(b):
        print("  %s" % cmd)
    print("")
    if need_psk:
        print("X8_WIFI_PSK is REQUIRED; restore refuses without it.")
    print("Nothing was contacted to produce this plan.")
    return 0


def restore_commands(b):
    seen, out = set(), []
    for rec in b.get("items", []):
        if restorable(rec) is None:
            continue
        for it in ITEMS:
            if it["key"] != rec["key"]:
                continue
            for cmd in it.get("after", []):
                if cmd not in seen:
                    seen.add(cmd)
                    out.append(cmd)
    return out


def cmd_restore(args):
    password = os.environ.get("X8_PASSWORD")
    if not password:
        print("REFUSED: set X8_PASSWORD", file=sys.stderr)
        return 1
    b, err = load_bundle(args.dir)
    if err:
        print("REFUSED: %s" % err, file=sys.stderr)
        return 1

    psk = os.environ.get("X8_WIFI_PSK")
    needs = [r for r in b.get("items", [])
             if r.get("present") and r.get("secret_lines_stripped")]
    if needs and not psk:
        print("REFUSED, and nothing was written: this bundle has %d key "
              "line(s) removed and X8_WIFI_PSK is not set. Writing the "
              "profile without the key would leave a wireless connection "
              "that cannot associate, and the board's only fallback path "
              "would be silently gone." % len(needs), file=sys.stderr)
        return 1

    byrec = {it["key"]: it for it in ITEMS}
    client = connect(args.host, password)
    try:
        sftp = client.open_sftp()
        for rec in b.get("items", []):
            if restorable(rec) is None:
                print("  SKIP   %s" % rec["key"])
                continue
            it = byrec.get(rec["key"], {})
            if rec.get("restore_from_repo"):
                local = os.path.join(REPO, rec["restore_from_repo"])
                if not os.path.isfile(local):
                    print("REFUSED: %s is missing" % local, file=sys.stderr)
                    return 1
                with open(local, "rb") as fh:
                    data = fh.read()
            else:
                with open(os.path.join(args.dir, rec["file"]), "rb") as fh:
                    data = fh.read()
            if rec.get("secret_lines_stripped") and it.get("secret"):
                lines = []
                for line in data.decode("utf-8", "replace").splitlines():
                    if line.startswith("# a key was removed"):
                        lines.append("psk=%s" % psk)
                    else:
                        lines.append(line)
                data = ("\n".join(lines) + "\n").encode("utf-8")

            stage = "/tmp/x8state_%s" % flat(rec["path"])
            sftp.putfo(io.BytesIO(data), stage)
            sftp.chmod(stage, 0o600)
            target = rec["path"]
            out, rc = sudo_run(client, password,
                               "install -d -m 755 %s && install -m %o %s %s"
                               % (posixpath.dirname(target),
                                  rec.get("mode", 0o644), stage, target))
            client.exec_command("rm -f -- %s" % stage, timeout=30)
            print("  %-9s %s  %s" % (rec["key"], target,
                                     "written" if rc == 0
                                     else "FAILED: " + out.strip()[:100]))
            if rc != 0:
                return 1
        sftp.close()

        for ab in b.get("absences", []):
            out, rc = sudo_run(client, password,
                               "rm -f -- %s; test -e %s && echo STILL_THERE "
                               "|| echo GONE" % (ab["path"], ab["path"]))
            print("  %-9s %s" % (ab["key"], out.strip().splitlines()[-1]
                                 if out.strip() else "?"))

        print("")
        print("running the follow-up commands")
        for cmd in restore_commands(b):
            out, rc = sudo_run(client, password, cmd, timeout=120)
            print("  %-60s %s" % (cmd, "ok" if rc == 0
                                  else "FAILED: " + out.strip()[:80]))
    finally:
        client.close()
    print("")
    print("restored. Verify with the status page and a reboot, because an")
    print("item that needs a boot to take effect looks identical to one that")
    print("worked until the board is restarted.")
    return 0


def cmd_selftest(args):
    """Bundle logic, with no board and no network."""
    fails = []
    tmp = tempfile.mkdtemp(prefix="x8state-selftest-")
    try:
        # A key line is replaced on capture and restored from the environment,
        # and the placeholder is what carries it across. If the marker text
        # ever drifts between the two halves the key is silently dropped and
        # the fallback path disappears, so both halves are exercised here.
        marker = ("# a key was removed when this bundle was captured; "
                  "restore supplies it again")
        secret_re = r"^\s*psk\s*="
        original = "[wifi-security]\nkey-mgmt=wpa-psk\npsk=notarealkey\n"
        keep = []
        stripped = 0
        for line in original.splitlines():
            if re.search(secret_re, line):
                stripped += 1
                keep.append(marker)
            else:
                keep.append(line)
        captured = "\n".join(keep) + "\n"
        if stripped != 1:
            fails.append("the key line was not stripped")
        if "notarealkey" in captured:
            fails.append("THE KEY SURVIVED CAPTURE")
        rebuilt = []
        for line in captured.splitlines():
            rebuilt.append("psk=%s" % "suppliedlater"
                           if line.startswith("# a key was removed")
                           else line)
        if "psk=suppliedlater" not in "\n".join(rebuilt):
            fails.append("restore did not put a key back")

        # plan must refuse a directory with no bundle rather than printing an
        # empty plan, which would read as "nothing to do".
        rc = cmd_plan(argparse.Namespace(dir=tmp))
        if rc == 0:
            fails.append("plan succeeded on a directory with no bundle")

        # A bundle recording an item as absent must be skipped, not written.
        b = {"captured_at": "x", "board": {},
             "items": [{"key": "arp", "path": "/etc/sysctl.d/x.conf",
                        "present": False}],
             "absences": []}
        with open(os.path.join(tmp, "state.json"), "w", encoding="utf-8") as fh:
            json.dump(b, fh)
        if restore_commands(b):
            fails.append("an absent item still produced follow-up commands")

        # restorable(), in every direction, because this predicate decided
        # whether a reflash could be recovered from and it got it wrong once.
        # The case that matters is the second: absent on the captured board
        # but declared as coming from the repository.
        cases = [
            ({"present": False}, None, "absent with no repository copy"),
            ({"present": False, "restore_from_repo": "tools/x.py"}, "repo",
             "absent, but the repository is the source of truth"),
            ({"present": True}, "board", "captured from the board"),
            ({"present": True, "restore_from_repo": "tools/x.py"}, "repo",
             "captured, and the repository copy wins"),
            ({}, None, "neither flag set"),
        ]
        for rec, want, label in cases:
            got = restorable(rec)
            if got != want:
                fails.append("restorable(%s) gave %r, wanted %r"
                             % (label, got, want))

        # And the follow-up commands must now run for a repository-sourced
        # item that was absent. Writing the file and skipping its `after`
        # would leave the address-resolution setting on disk and not applied,
        # which looks identical to a working board until it is rebooted.
        b_repo = {"captured_at": "x", "board": {},
                  "items": [{"key": "arp", "path": "/etc/sysctl.d/x.conf",
                             "present": False,
                             "restore_from_repo": "tools/10-arp-dualhome.conf"}],
                  "absences": []}
        if not restore_commands(b_repo):
            fails.append("a repository-sourced absent item produced no "
                         "follow-up commands")

        # Every declared repository copy must actually be in the repository.
        # A pointer to a file nobody committed turns restore into a refusal
        # at the moment it is needed, which is the worst time to find out.
        for it in ITEMS:
            if not it.get("from_repo"):
                continue
            rel = it.get("repo")
            if not rel:
                fails.append("%s is from_repo with no repo path" % it["key"])
                continue
            if not os.path.isfile(os.path.join(REPO, rel)):
                fails.append("%s points at %s, which is not in the repository"
                             % (it["key"], rel))

        # verify, in both directions. A checker that only ever passes is
        # evidence about nothing, so each of the four failures it exists to
        # catch is planted here and the pass case is run last.
        vdir = os.path.join(tmp, "vbundle")
        vfiles = os.path.join(vdir, "files")
        os.makedirs(vfiles, exist_ok=True)
        body = b"net.ipv4.conf.all.arp_ignore = 1\n"

        def write_vbundle(payload, manifest_bytes=None, extra=None):
            with open(os.path.join(vfiles, "etc__sysctl.d__x.conf"), "wb") as f:
                f.write(payload)
            rec = {"key": "arp", "path": "/etc/sysctl.d/x.conf", "mode": 0o644,
                   "present": True, "file": "files/etc__sysctl.d__x.conf",
                   "bytes": len(body) if manifest_bytes is None
                   else manifest_bytes,
                   "sha256": sha256_bytes(body), "why": "x" * 40}
            doc = {"captured_at": "x", "board": {"hostname": "h"},
                   "items": [rec], "absences": []}
            with open(os.path.join(vdir, "state.json"), "w",
                      encoding="utf-8") as f:
                json.dump(doc, f)
            stray = os.path.join(vfiles, "unclaimed")
            if extra:
                with open(stray, "wb") as f:
                    f.write(b"x")
            elif os.path.exists(stray):
                os.remove(stray)

        # One flipped byte. This is the failure a durable copy actually has.
        write_vbundle(b"net.ipv4.conf.all.arp_ignore = 0\n")
        if cmd_verify(argparse.Namespace(dir=vdir)) == 0:
            fails.append("verify passed on a file that does not match its hash")

        # A short file whose manifest length was edited to agree with it. The
        # hash is what catches this; a length check alone would pass it.
        write_vbundle(b"net.ipv4", manifest_bytes=8)
        if cmd_verify(argparse.Namespace(dir=vdir)) == 0:
            fails.append("verify passed on a truncated file")

        # A key written back into the bundle by hand. The bundle is then a
        # credential, and it is copied wherever the bundle is copied.
        planted = body + b"psk=notarealkey\n"
        write_vbundle(planted)
        with open(os.path.join(vdir, "state.json"), "r+",
                  encoding="utf-8") as f:
            doc = json.load(f)
            doc["items"][0]["sha256"] = sha256_bytes(planted)
            doc["items"][0]["bytes"] = len(planted)
            f.seek(0)
            f.truncate()
            json.dump(doc, f)
        if cmd_verify(argparse.Namespace(dir=vdir)) == 0:
            fails.append("VERIFY PASSED ON A BUNDLE CARRYING A KEY")

        # A file in the bundle that no manifest entry claims. Restore ignores
        # it, so it is content nobody reads and nobody can account for.
        write_vbundle(body, extra=True)
        if cmd_verify(argparse.Namespace(dir=vdir)) == 0:
            fails.append("verify passed with an unclaimed file in the bundle")

        write_vbundle(body)
        if cmd_verify(argparse.Namespace(dir=vdir)) != 0:
            fails.append("verify failed on an intact bundle")

        # Every managed item must state a consequence, or a later reader
        # cannot judge whether dropping it is safe.
        for it in ITEMS + ABSENCES:
            if len(it.get("why", "")) < 30:
                fails.append("%s has no stated consequence" % it["key"])
            if it.get("secret") and not it.get("mode", 0) == 0o600:
                fails.append("%s holds a key and is not mode 600" % it["key"])
        for it in ITEMS:
            if it.get("from_repo") and not it.get("repo"):
                fails.append("%s restores from the repository with no path"
                             % it["key"])
            if it.get("repo") and not os.path.isfile(
                    os.path.join(REPO, it["repo"])):
                fails.append("%s names a repository file that is missing: %s"
                             % (it["key"], it["repo"]))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print("")
    print("# %d item(s) and %d absence(s) checked, %d failure(s)"
          % (len(ITEMS), len(ABSENCES), len(fails)))
    for f in fails:
        print("  FAIL " + f)
    print("# RESULT %s" % ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd")
    sub.add_parser("list")
    c = sub.add_parser("capture")
    c.add_argument("--host", required=True)
    c.add_argument("--out", required=True)
    v = sub.add_parser("verify")
    v.add_argument("dir")
    p = sub.add_parser("plan")
    p.add_argument("dir")
    r = sub.add_parser("restore")
    r.add_argument("--host", required=True)
    r.add_argument("dir")
    sub.add_parser("selftest")
    args = ap.parse_args()
    if args.cmd in (None, "list"):
        return cmd_list(args)
    return {"capture": cmd_capture, "verify": cmd_verify, "plan": cmd_plan,
            "restore": cmd_restore,
            "selftest": cmd_selftest}[args.cmd](args)


if __name__ == "__main__":
    raise SystemExit(main())
