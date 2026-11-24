#!/usr/bin/env python3
"""Capture a Portenta X8's stock state, from the host, over the Android Debug Bridge.

    python tools/probe.py                   capture to captures/, also to stdout
    python tools/probe.py --stdout-only     do not write a file
    python tools/probe.py --serial <id>     pick a board when several are attached
    python tools/probe.py --selftest        argument handling, no board needed

WHAT THIS IS FOR. tools/bringup.sh does the looking; this does the plumbing.
It pushes that script to the board, runs it, and keeps the output somewhere
it can be curated into docs/MEASURED.md.

A FAILED CAPTURE MUST NOT LOOK LIKE AN EMPTY ONE. This is the rule the whole
file is arranged around, because the failure that costs real time is a probe
that exits 0 having learned nothing and gets filed as a result.

  * stderr from the board is captured and shown, never swallowed.
  * output is streamed as it arrives rather than buffered, so a slow probe
    looks slow instead of looking dead.
  * a missing Android Debug Bridge, an absent board, a failed push and a
    non-zero exit on the board are each reported BY NAME and exit non-zero.
  * when the capture fails, no file is written. A truncated capture on disk
    is worse than none, because it reads like evidence.

WHY PUSH TO /home/fio. The board's bridge daemon accepts pushes only to /tmp
and /home/fio. The script is pushed, run, and left there; it is a few
kilobytes and removing it would be one more write to a board this tool is
supposed to leave alone.
"""

import argparse
import datetime
import os
import pathlib
import shutil
import subprocess
import sys

REMOTE_DIR = "/home/fio"
SCRIPT_NAME = "bringup.sh"

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
LOCAL_SCRIPT = HERE / SCRIPT_NAME
CAPTURE_DIR = REPO / "captures"


class ProbeError(Exception):
    """Anything that means the capture did not happen. Always fatal."""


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
    """Every adb the Arduino Portenta core has installed, newest version last."""
    root = arduino15_dir()
    if not root:
        return []
    pattern = "packages/arduino/tools/adb/*/adb" + (".exe" if sys.platform.startswith("win") else "")
    return sorted(root.glob(pattern))


def adb_path():
    """Locate the Android Debug Bridge, or say plainly that it is missing.

    PATH first, so that a deliberately installed adb wins. Otherwise the copy
    the Arduino Portenta core ships, which is the one matched to this board.

    ONE adb, NOT TWO. adb runs a background server on a fixed port and two
    different builds fighting over it produce a confusing 'server version
    mismatch' that looks like a board fault. If a system adb is present it is
    used for everything; the bundled one is a fallback, never a supplement.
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
        "  Install the Portenta core, which bundles one:\n"
        "    arduino-cli core install arduino:mbed_portenta"
    )


def adb_base(serial):
    base = [adb_path()]
    if serial:
        base += ["-s", serial]
    return base


def attached_devices():
    """Return the serial numbers of devices in the 'device' state."""
    out = subprocess.run(
        [adb_path(), "devices"],
        capture_output=True,
        text=True,
        check=False,
    )
    if out.returncode != 0:
        raise ProbeError(
            "'adb devices' failed with exit %d:\n%s" % (out.returncode, out.stderr.strip())
        )
    devices = []
    for line in out.stdout.splitlines()[1:]:
        line = line.strip()
        if not line:
            continue
        parts = line.split()
        # 'unauthorized' and 'offline' are NOT usable, and saying so beats
        # reporting "no board" when one is sitting right there.
        if len(parts) >= 2 and parts[1] == "device":
            devices.append(parts[0])
        elif len(parts) >= 2:
            print("note: %s is in state '%s', not usable" % (parts[0], parts[1]),
                  file=sys.stderr)
    return devices


def pick_device(serial):
    devices = attached_devices()
    if serial:
        if serial not in devices:
            raise ProbeError(
                "no board with serial '%s' is attached and ready.\n"
                "  Ready now: %s" % (serial, ", ".join(devices) or "(none)")
            )
        return serial
    if not devices:
        raise ProbeError(
            "no Portenta X8 is attached and ready.\n"
            "\n"
            "  THIS BOARD ENUMERATES AS USB 2341:0061, and nothing else.\n"
            "  That is worth knowing because the Arduino development\n"
            "  environment does not filter its port list by the selected\n"
            "  board, so a port belonging to a different board can be\n"
            "  chosen for this one without any complaint - and an upload\n"
            "  then goes to the wrong chip. Seeing the board selected in\n"
            "  a menu is not evidence that it is attached.\n"
            "\n"
            "  Ruled out already if the board shows a solid red light and a\n"
            "  blue double-blink: that pattern means Linux booted, so power\n"
            "  and the image are fine and the problem is on the USB path.\n"
            "\n"
            "  Worth checking, in order:\n"
            "    - a charge-only cable, which looks exactly like this\n"
            "    - a USB-C-to-USB-C cable resolving the board to host role;\n"
            "      a C-to-A cable forces it to be the device\n"
            "    - the connector on the module itself, not one on a carrier\n"
            "    - roughly 30 to 60 seconds after power before it appears\n"
            "\n"
            "  If it boots but never enumerates on any cable, suspect the\n"
            "  board's own USB gadget rather than the cable. That cannot be\n"
            "  diagnosed from here: it needs the debug serial console, or\n"
            "  the network.\n"
            "\n"
            "  On the network instead: adb connect <address>:5555, then\n"
            "  re-run with --serial <address>:5555."
        )
    if len(devices) > 1:
        raise ProbeError(
            "several boards are attached: %s\n"
            "  Name one with --serial <id>. Guessing which board to probe is\n"
            "  how a capture ends up filed against the wrong unit."
            % ", ".join(devices)
        )
    return devices[0]


def push_script(serial):
    if not LOCAL_SCRIPT.is_file():
        raise ProbeError(
            "the probe script is missing: tools/%s\n"
            "  Nothing was captured. A missing script is a failure, not a pass."
            % SCRIPT_NAME
        )
    remote = "%s/%s" % (REMOTE_DIR, SCRIPT_NAME)
    out = subprocess.run(
        adb_base(serial) + ["push", str(LOCAL_SCRIPT), remote],
        capture_output=True,
        text=True,
        check=False,
    )
    if out.returncode != 0:
        raise ProbeError(
            "pushing tools/%s to %s failed with exit %d:\n%s%s"
            % (SCRIPT_NAME, remote, out.returncode, out.stdout, out.stderr)
        )
    return remote


def run_probe(serial, remote):
    """Run the probe on the board, streaming its output as it arrives.

    Invoked as `sh <path>` rather than relying on the executable bit, which
    does not survive the push intact on every host filesystem.
    """
    lines = []
    proc = subprocess.Popen(
        adb_base(serial) + ["shell", "sh %s 2>&1" % remote],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    for line in proc.stdout:
        line = line.rstrip("\r\n")
        print(line, flush=True)
        lines.append(line)
    code = proc.wait()
    if code != 0:
        raise ProbeError(
            "the probe exited %d on the board. Output above is incomplete and\n"
            "  no capture file was written." % code
        )
    if not lines:
        raise ProbeError(
            "the probe produced no output at all. That is a failure, not an\n"
            "  empty result, and no capture file was written."
        )
    return lines


def write_capture(lines, serial):
    CAPTURE_DIR.mkdir(exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = CAPTURE_DIR / ("bringup-%s.capture.txt" % stamp)
    header = [
        "# captured by tools/probe.py",
        "# board serial: %s" % serial,
        "# This is a RAW CAPTURE. Curate it into docs/MEASURED.md; do not cite",
        "# it from there by path, because captures/ is not tracked.",
        "",
    ]
    path.write_text("\n".join(header + lines) + "\n", encoding="utf-8")
    return path


def selftest():
    """Check what can be checked without a board attached."""
    failures = []

    if not LOCAL_SCRIPT.is_file():
        failures.append("tools/%s is missing" % SCRIPT_NAME)
    else:
        text = LOCAL_SCRIPT.read_text(encoding="utf-8")
        # The probe's read-only promise is the reason it is safe to run first.
        # Check the claim is at least still written down.
        if "READ-ONLY" not in text:
            failures.append("tools/%s no longer states that it is read-only" % SCRIPT_NAME)
        # Opening the byte pipe blocks forever on an idle board. If a future
        # edit adds that, the probe hangs and nobody runs it again.
        for bad in ("cat /dev/x8h7_ui", "> /dev/x8h7_ui", "cat /dev/ttyX0"):
            if bad in text:
                failures.append(
                    "tools/%s contains '%s', which blocks on an idle board" % (SCRIPT_NAME, bad)
                )

    parser = build_parser()
    args = parser.parse_args(["--stdout-only"])
    if not args.stdout_only:
        failures.append("--stdout-only did not take effect")

    if failures:
        for f in failures:
            print("selftest FAIL: %s" % f, file=sys.stderr)
        return 1
    print("selftest: ok")
    return 0


def build_parser():
    p = argparse.ArgumentParser(
        description="Capture a Portenta X8's stock state over the Android Debug Bridge."
    )
    p.add_argument("--serial", help="board serial, when several are attached")
    p.add_argument("--stdout-only", action="store_true",
                   help="print the capture but do not write a file")
    p.add_argument("--selftest", action="store_true",
                   help="check argument handling and the probe script, no board needed")
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)

    if args.selftest:
        return selftest()

    try:
        serial = pick_device(args.serial)
        print("probing board %s" % serial, file=sys.stderr)
        remote = push_script(serial)
        lines = run_probe(serial, remote)
    except ProbeError as exc:
        print("probe FAILED: %s" % exc, file=sys.stderr)
        return 1

    if not args.stdout_only:
        path = write_capture(lines, serial)
        print("", file=sys.stderr)
        print("capture written: %s" % path, file=sys.stderr)
        print("Curate it into docs/MEASURED.md - captures/ is not tracked.",
              file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
