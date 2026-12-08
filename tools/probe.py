#!/usr/bin/env python3
"""Capture a Portenta X8's stock state, from the host, over whichever route works.

    python tools/probe.py                        over the Android Debug Bridge
    python tools/probe.py --host <address>       over secure shell instead
    python tools/probe.py --host <address> --stdout-only
    python tools/probe.py --selftest             no board needed

TWO TRANSPORTS, BECAUSE ONE OF THEM MAY NOT EXIST ON A GIVEN BOARD.

The vendor's documented route is the Android Debug Bridge over universal
serial bus (USB). That is the default here. But a board can boot its operating
system perfectly and still present no USB device at all - measured on this
bench, across every cable, connector and role combination - in which case that
route does not exist and no amount of retrying creates it.

Secure shell over the network is the fallback, and on this board family it is
often the more dependable of the two. Note the bridge daemon is usually NOT
listening on the network (port 5555 closed), so `adb connect` is not a
substitute; secure shell is a different service and answers when the bridge
does not.

If the board has no network either, check the carrier's Ethernet switch before
anything else. On this carrier ALL POSITIONS OFF is what ENABLES Ethernet for
this board, and the carrier's other supported modules have Ethernet
unconditionally - so a carrier left at a default silently leaves this board
with no network, and nothing about that failure points at a switch.

A FAILED CAPTURE MUST NOT LOOK LIKE AN EMPTY ONE. That rule shapes the whole
file, because the failure that costs real time is a probe that exits 0 having
learned nothing and gets filed as a result.

  * output is streamed as it arrives rather than buffered, so a slow probe
    looks slow instead of looking dead.
  * stderr from the board is captured and shown, never swallowed.
  * every reachability failure is reported BY NAME and exits non-zero.
  * when the capture fails, NO FILE IS WRITTEN. A partial capture sitting in
    captures/ gets curated into docs/MEASURED.md and cited as a measurement,
    and whoever reads it there has no way to know the run did not finish.

NO PASSWORD LIVES IN THIS FILE. The stock image for this board family uses a
well-known default account, which is public and not a secret, but a credential
written into a tracked file is a habit that eventually writes down one that
is. Supply it with --password, or in the X8_PASSWORD environment variable, or
let the prompt ask.

THOSE THREE CHANNELS ARE NOT EQUIVALENT, AND ONLY THE PROMPT IS CLEAN.
--password puts the value in this process's argument list, where every local
user can read it out of the process table and where the shell's history file
keeps it afterwards. X8_PASSWORD is readable through /proc for the life of
the process and is inherited by every child, which here includes the debug
bridge. The prompt is the only one of the three that leaks neither way, so
it is the default for a reason; the other two exist for scripted runs, and
on a shared machine that is a trade rather than a convenience.
"""

import argparse
import datetime
import getpass
import os
import pathlib
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sshtrust  # noqa: E402  - same directory, deliberate

# Both transports stage the script in /tmp. The debug-bridge one used the
# login account's home by name, which is one image's account.
REMOTE_DIR_ADB = "/tmp"
REMOTE_DIR_SSH = "/tmp"
SCRIPT_NAME = "bringup.sh"
DEFAULT_USER = "fio"

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
LOCAL_SCRIPT = HERE / SCRIPT_NAME
CAPTURE_DIR = REPO / "captures"


class ProbeError(Exception):
    """Anything that means the capture did not happen. Always fatal."""


# --------------------------------------------------------------------------
# The script being pushed
# --------------------------------------------------------------------------

def read_script():
    if not LOCAL_SCRIPT.is_file():
        raise ProbeError(
            "the probe script is missing: tools/%s\n"
            "  Nothing was captured. A missing script is a failure, not a pass."
            % SCRIPT_NAME
        )
    return LOCAL_SCRIPT.read_bytes()


# --------------------------------------------------------------------------
# Transport 1: the Android Debug Bridge, over USB
# --------------------------------------------------------------------------

def arduino15_dir():
    """Where the Arduino tooling keeps its packages, per platform.

    Derived from the environment rather than written down, so that no account
    name ends up in a tracked file.
    """
    if sys.platform.startswith("win"):
        base = os.environ.get("LOCALAPPDATA")
        return pathlib.Path(base) / "Arduino15" if base else None
    if sys.platform == "darwin":
        return pathlib.Path.home() / "Library" / "Arduino15"
    return pathlib.Path.home() / ".arduino15"


def bundled_adbs():
    """Every bridge binary the vendor's core has installed, newest version last."""
    root = arduino15_dir()
    if not root:
        return []
    suffix = ".exe" if sys.platform.startswith("win") else ""
    return sorted(root.glob("packages/arduino/tools/adb/*/adb" + suffix))


def adb_path():
    """Locate the bridge binary, or say plainly that it is missing.

    PATH first, so a deliberately installed one wins. Otherwise the copy the
    vendor's core ships, which is the one matched to this board.

    ONE OF THEM, NOT TWO. The bridge runs a background server on a fixed port
    and two different builds fighting over it produce a confusing version
    mismatch that reads like a board fault.
    """
    found = shutil.which("adb")
    if found:
        return found
    bundled = bundled_adbs()
    if bundled:
        return str(bundled[-1])
    raise ProbeError(
        "the Android Debug Bridge ('adb') was not found.\n"
        "  Not on PATH, and not under the Arduino packages directory.\n"
        "  Install the vendor core, which bundles one:\n"
        "    arduino-cli core install arduino:mbed_portenta\n"
        "  Or use the network instead: --host <address>"
    )


def adb_base(serial):
    base = [adb_path()]
    if serial:
        base += ["-s", serial]
    return base


def attached_devices():
    out = subprocess.run([adb_path(), "devices"], capture_output=True,
                         text=True, check=False)
    if out.returncode != 0:
        raise ProbeError("'adb devices' failed with exit %d:\n%s"
                         % (out.returncode, out.stderr.strip()))
    devices = []
    for line in out.stdout.splitlines()[1:]:
        parts = line.strip().split()
        if len(parts) >= 2 and parts[1] == "device":
            devices.append(parts[0])
        elif len(parts) >= 2:
            # 'unauthorized' and 'offline' are NOT usable, and saying so beats
            # reporting "no board" when one is sitting right there.
            print("note: %s is in state '%s', not usable" % (parts[0], parts[1]),
                  file=sys.stderr)
    return devices


def pick_device(serial):
    devices = attached_devices()
    if serial:
        if serial not in devices:
            raise ProbeError("no board with serial '%s' is attached and ready.\n"
                             "  Ready now: %s"
                             % (serial, ", ".join(devices) or "(none)"))
        return serial
    if not devices:
        raise ProbeError(
            "no Portenta X8 is attached and ready over USB.\n"
            "\n"
            "  THIS BOARD ENUMERATES AS USB 2341:0061, and nothing else.\n"
            "  Worth knowing because the vendor's development environment does\n"
            "  not filter its port list by the selected board, so a port\n"
            "  belonging to a different board can be chosen for this one\n"
            "  without complaint - and an upload then goes to the wrong chip.\n"
            "  Seeing the board selected in a menu is not evidence that it is\n"
            "  attached.\n"
            "\n"
            "  If it shows a solid red light and a blue double-blink, the\n"
            "  operating system booted: power and image are fine and the fault\n"
            "  is on the USB path.\n"
            "\n"
            "  Checks, in order: a charge-only cable; a type-C-to-type-C cable\n"
            "  resolving the board to host role, where type-C-to-type-A forces\n"
            "  it to be the device; the connector on the module itself rather\n"
            "  than one on a carrier; and 30 to 60 seconds after power.\n"
            "\n"
            "  IF IT BOOTS AND NEVER ENUMERATES ON ANY CABLE, STOP CHANGING\n"
            "  CABLES. Use the network instead:\n"
            "    python tools/probe.py --host <address>\n"
            "  and if it has no address either, check the carrier's Ethernet\n"
            "  switch - all positions OFF is what enables Ethernet here."
        )
    if len(devices) > 1:
        raise ProbeError(
            "several boards are attached: %s\n"
            "  Name one with --serial <id>. Guessing which board to probe is\n"
            "  how a capture ends up filed against the wrong unit."
            % ", ".join(devices))
    return devices[0]


def run_over_adb(serial):
    remote = "%s/%s" % (REMOTE_DIR_ADB, SCRIPT_NAME)
    out = subprocess.run(adb_base(serial) + ["push", str(LOCAL_SCRIPT), remote],
                         capture_output=True, text=True, check=False)
    if out.returncode != 0:
        raise ProbeError("pushing tools/%s to %s failed with exit %d:\n%s%s"
                         % (SCRIPT_NAME, remote, out.returncode,
                            out.stdout, out.stderr))

    lines = []
    proc = subprocess.Popen(
        adb_base(serial) + ["shell", "sh %s 2>&1" % remote],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        text=True, bufsize=1)
    for line in proc.stdout:
        line = line.rstrip("\r\n")
        print(line, flush=True)
        lines.append(line)
    code = proc.wait()
    if code != 0:
        raise ProbeError("the probe exited %d on the board. Output above is\n"
                         "  incomplete and no capture file was written." % code)
    return lines


# --------------------------------------------------------------------------
# Transport 2: secure shell, over the network
# --------------------------------------------------------------------------

def run_over_ssh(host, user, password):
    try:
        import paramiko
    except ImportError:
        raise ProbeError(
            "the secure shell route needs 'paramiko', which is not installed.\n"
            "    python -m pip install paramiko\n"
            "  The system 'ssh' client cannot take a password without an\n"
            "  external helper, which is why a library is used instead."
        )

    port = 22
    if ":" in host:
        host, _, p = host.rpartition(":")
        port = int(p)

    client = paramiko.SSHClient()
    # First contact with a board is accepted and RECORDED; a later change of
    # key then fails rather than being accepted silently. sshtrust.py explains
    # what the previous policy did instead, which was no verification at all
    # on every run. The limits of this are documented there too - it is a
    # trusted-segment measure, not authentication.
    sshtrust.configure(client, paramiko)

    try:
        client.connect(hostname=host, port=port, username=user,
                       password=password, timeout=15,
                       allow_agent=False, look_for_keys=False)
    except paramiko.BadHostKeyException as exc:
        # Deliberately a separate branch: this is the case where the password
        # must NOT be retried against whatever answered.
        raise ProbeError("the host key for %s changed - refusing to send the\n"
                         "  password.\n  %s"
                         % (host, sshtrust.changed_key_help(host)))
    except Exception as exc:
        raise ProbeError("could not open a secure shell to %s@%s:%d\n  %s: %s"
                         % (user, host, port, type(exc).__name__, exc))

    try:
        # A PRIVATE DIRECTORY, NOT A FIXED PATH IN A SHARED ONE.
        #
        # This used to write /tmp/bringup.sh and then run it. On this board
        # that is close to harmless - it has one account - but the shape is
        # a local privilege-escalation recipe wherever it is copied to: a
        # world-writable directory, a predictable name, and the file then
        # executed with privilege. sftp's "wb" follows a symlink, so anyone
        # able to create that path first chooses what runs.
        #
        # mktemp -d makes the directory 0700 and unpredictable, so neither
        # half of that works.
        stdin, stdout, stderr = client.exec_command(
            "mktemp -d /tmp/bringup.XXXXXXXX", timeout=30)
        stdin.close()
        tmpdir = stdout.read().decode("utf-8", "replace").strip()
        if stdout.channel.recv_exit_status() != 0 or not tmpdir:
            err = stderr.read().decode("utf-8", "replace").strip()
            raise ProbeError("could not make a private directory on the board\n"
                             "  %s" % (err or "mktemp produced no path"))

        remote = "%s/%s" % (tmpdir, SCRIPT_NAME)
        try:
            sftp = client.open_sftp()
            try:
                with sftp.open(remote, "wb") as fh:
                    fh.write(read_script())
            finally:
                sftp.close()
        except Exception as exc:
            raise ProbeError("could not copy tools/%s to %s on the board\n  %s: %s"
                             % (SCRIPT_NAME, remote, type(exc).__name__, exc))

        stdin, stdout, stderr = client.exec_command("sh %s 2>&1" % remote,
                                                    timeout=180)
        stdin.close()
        lines = []
        for raw in stdout:
            line = raw.rstrip("\r\n")
            print(line, flush=True)
            lines.append(line)
        code = stdout.channel.recv_exit_status()
        # Tidy up before deciding the outcome, so a failing probe does not
        # leave the directory behind. Best effort: a board that would not
        # delete it is not a reason to fail a run that otherwise worked.
        try:
            client.exec_command("rm -rf -- %s" % tmpdir, timeout=30)
        except Exception:
            pass
        if code != 0:
            raise ProbeError("the probe exited %d on the board. Output above is\n"
                             "  incomplete and no capture file was written." % code)
        return lines
    finally:
        client.close()


# --------------------------------------------------------------------------

def write_capture(lines, where):
    CAPTURE_DIR.mkdir(exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = CAPTURE_DIR / ("bringup-%s.capture.txt" % stamp)
    header = [
        "# captured by tools/probe.py",
        "# reached over: %s" % where,
        "# This is a RAW CAPTURE. Curate it into docs/MEASURED.md; do not cite",
        "# it from there by path, because captures/ is not tracked.",
        "",
    ]
    path.write_text("\n".join(header + lines) + "\n", encoding="utf-8")
    return path


def selftest():
    failures = []
    if not LOCAL_SCRIPT.is_file():
        failures.append("tools/%s is missing" % SCRIPT_NAME)
    else:
        text = LOCAL_SCRIPT.read_text(encoding="utf-8")
        if "READ-ONLY" not in text:
            failures.append("tools/%s no longer states that it is read-only"
                            % SCRIPT_NAME)
        # Opening the byte pipe blocks forever on an idle board. If an edit
        # adds that, the probe hangs and nobody runs it again.
        for bad in ("cat /dev/x8h7_ui", "> /dev/x8h7_ui", "cat /dev/ttyX0"):
            if bad in text:
                failures.append("tools/%s contains '%s', which blocks on an "
                                "idle board" % (SCRIPT_NAME, bad))

    # No credential may be written into this file, however harmless.
    #
    # THE NEEDLE IS ASSEMBLED RATHER THAN WRITTEN, because the first version
    # of this check contained the very text it searched for and so reported a
    # failure against itself. A gate that fires on its own source is the
    # purest form of the gate that cries wolf, and those get switched off.
    own = pathlib.Path(__file__).read_text(encoding="utf-8")
    for quote in ('"', "'"):
        needle = "password" + "=" + quote
        if needle in own:
            failures.append("a literal password appears in probe.py")

    args = build_parser().parse_args(["--stdout-only"])
    if not args.stdout_only:
        failures.append("--stdout-only did not take effect")
    args = build_parser().parse_args(["--host", "example:2222"])
    if args.host != "example:2222":
        failures.append("--host did not parse")

    if failures:
        for f in failures:
            print("selftest FAIL: %s" % f, file=sys.stderr)
        return 1
    print("selftest: ok")
    return 0


def build_parser():
    p = argparse.ArgumentParser(
        description="Capture a Portenta X8's stock state.")
    p.add_argument("--host", help="reach the board over secure shell at this "
                                  "address (host or host:port) instead of USB")
    p.add_argument("--user", default=DEFAULT_USER,
                   help="secure shell account (default: %s)" % DEFAULT_USER)
    p.add_argument("--password", help="secure shell password; otherwise taken "
                                      "from X8_PASSWORD, otherwise prompted")
    p.add_argument("--serial", help="board serial, when several are attached")
    p.add_argument("--stdout-only", action="store_true",
                   help="print the capture but do not write a file")
    p.add_argument("--selftest", action="store_true",
                   help="check arguments and the probe script, no board needed")
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)

    if args.selftest:
        return selftest()

    try:
        read_script()
        if args.host:
            password = (args.password or os.environ.get("X8_PASSWORD")
                        or getpass.getpass("password for %s@%s: "
                                           % (args.user, args.host)))
            print("probing %s@%s over secure shell" % (args.user, args.host),
                  file=sys.stderr)
            lines = run_over_ssh(args.host, args.user, password)
            where = "secure shell to %s" % args.host
        else:
            serial = pick_device(args.serial)
            print("probing board %s over the Android Debug Bridge" % serial,
                  file=sys.stderr)
            lines = run_over_adb(serial)
            where = "Android Debug Bridge, board %s" % serial

        if not lines:
            raise ProbeError("the probe produced no output at all. That is a\n"
                             "  failure, not an empty result, and no capture\n"
                             "  file was written.")
    except ProbeError as exc:
        print("probe FAILED: %s" % exc, file=sys.stderr)
        return 1

    if not args.stdout_only:
        path = write_capture(lines, where)
        print("", file=sys.stderr)
        print("capture written: %s" % path, file=sys.stderr)
        print("Curate it into docs/MEASURED.md - captures/ is not tracked.",
              file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
