#!/usr/bin/env python3
"""Run the link cadence measurement on the board and capture the result.

    python tools/linkbench.py                     over the debug bridge
    python tools/linkbench.py --host <address>    over secure shell
    python tools/linkbench.py --selftest          no board needed

The measuring is done by tools/board/linkbench_board.py, which runs ON the
board because the numbers are microseconds and a host-side round trip would
swamp them. This script only pushes it, runs it, and keeps the output.

TRANSPORT CODE IS NOT DUPLICATED. Locating the debug bridge, choosing between
several attached boards, and the secure shell path all live in tools/probe.py
and are imported from there. Two copies of that logic would drift, and the
one that mattered would be whichever this file happened to use.
"""

import argparse
import datetime
import getpass
import os
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
BOARD_SCRIPT = HERE / "board" / "linkbench_board.py"
CAPTURE_DIR = REPO / "captures"
REMOTE = "/tmp/linkbench_board.py"

sys.path.insert(0, str(HERE))
import probe  # noqa: E402  - same directory, deliberate
import sshtrust  # noqa: E402  - same directory, deliberate


def run_over_adb(serial):
    out = subprocess.run(probe.adb_base(serial) + ["push", str(BOARD_SCRIPT), REMOTE],
                         capture_output=True, text=True, check=False)
    if out.returncode != 0:
        raise probe.ProbeError("pushing the measurement script failed with exit %d:\n%s%s"
                               % (out.returncode, out.stdout, out.stderr))
    # THE DEBUG BRIDGE DOES NOT PASS THE REMOTE EXIT CODE BACK.
    #
    # `adb shell <cmd>` exits 0 whether the command succeeded or died, so
    # proc.wait() says nothing about what happened on the board. Measured:
    # a run that failed with ModuleNotFoundError still produced exit 0 here,
    # and a capture file was written for it. That is the exact false clean
    # this tool exists to avoid, arriving through the transport rather than
    # through the logic.
    #
    # So the exit status is carried back in the output itself and parsed.
    sentinel = "__LINKBENCH_EXIT:"
    command = "python3 %s 2>&1; echo \"%s$?\"" % (REMOTE, sentinel)

    lines = []
    remote_code = None
    proc = subprocess.Popen(
        probe.adb_base(serial) + ["shell", command],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    for line in proc.stdout:
        line = line.rstrip("\r\n")
        if line.startswith(sentinel):
            remote_code = int(line[len(sentinel):].strip() or "-1")
            continue
        print(line, flush=True)
        lines.append(line)
    proc.wait()

    if remote_code is None:
        raise probe.ProbeError("the board never reported an exit status, so whether "
                               "the measurement finished is unknown. Treating that "
                               "as a failure; nothing was written.")
    if remote_code != 0:
        raise probe.ProbeError("the measurement exited %d on the board; output "
                               "above is incomplete and nothing was written."
                               % remote_code)
    return lines


def run_over_ssh(host, user, password):
    try:
        import paramiko
    except ImportError:
        raise probe.ProbeError("the secure shell route needs 'paramiko':\n"
                               "    python -m pip install paramiko")
    port = 22
    if ":" in host:
        host, _, p = host.rpartition(":")
        port = int(p)

    client = paramiko.SSHClient()
    # Shared with probe.py so the two cannot drift. See sshtrust.py for what
    # this replaced and why the previous version verified nothing at all.
    sshtrust.configure(client, paramiko)
    try:
        client.connect(hostname=host, port=port, username=user, password=password,
                       timeout=15, allow_agent=False, look_for_keys=False)
    except paramiko.BadHostKeyException:
        raise probe.ProbeError("the host key for %s changed - refusing to send\n"
                               "  the password.\n  %s"
                               % (host, sshtrust.changed_key_help(host)))
    except Exception as exc:
        raise probe.ProbeError("could not open a secure shell to %s@%s:%d\n  %s: %s"
                               % (user, host, port, type(exc).__name__, exc))
    try:
        sftp = client.open_sftp()
        try:
            with sftp.open(REMOTE, "wb") as fh:
                fh.write(BOARD_SCRIPT.read_bytes())
        finally:
            sftp.close()
        # THE LIMIT HAS TO EXCEED THE MEASUREMENT, and the first run over this
        # route proved it did not. The board takes one round trip per sample
        # and the link's cadence turned out to be hundreds of milliseconds,
        # not the sub-millisecond this was written for - so 2000 samples needs
        # minutes, and a 300-second limit expired mid-run and raised a pipe
        # timeout deep inside the transport. That reads as a broken board
        # rather than as a limit set too low.
        stdin, stdout, _ = client.exec_command("python3 -u %s 2>&1" % REMOTE,
                                               timeout=2400)
        stdin.close()
        lines = []
        try:
            for raw in stdout:
                line = raw.rstrip("\r\n")
                print(line, flush=True)
                lines.append(line)
        except Exception as exc:
            # Say which side ran out of patience. The board may well still be
            # measuring; what expired is the wait for its next line.
            raise probe.ProbeError(
                "stopped reading from the board after %d line(s): %s: %s\n"
                "  The board was still running when the channel gave up, so "
                "this is a limit\n  on the wait rather than a failure of the "
                "measurement. Raise the timeout\n  in run_over_ssh, or reduce "
                "SAMPLES in linkbench_board.py."
                % (len(lines), type(exc).__name__, exc))
        code = stdout.channel.recv_exit_status()
        if code != 0:
            raise probe.ProbeError("the measurement exited %d on the board; output "
                                   "above is incomplete and nothing was written." % code)
        return lines
    finally:
        client.close()


def write_capture(lines, where):
    """Write a capture. The firmware version is IN `lines`, from the board.

    THE HEADER USED TO NAME ONLY HOW THE BOARD WAS REACHED, which is why the
    2026-11-23 link clock cannot be placed today: the reading exists and the
    image it was taken on does not, so the comparison has to be argued rather
    than read off. `MEASURED.md`'s own preamble asks for the opposite.

    The cure is in `linkbench_board.py`, which prints the coprocessor firmware
    version as its third line - the side that is running the image is the one
    that can read it for free, and a value read there cannot disagree with a
    value formatted here. This function only has to not lose it, and since it
    writes `lines` verbatim, it does not.
    """
    CAPTURE_DIR.mkdir(exist_ok=True)
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    path = CAPTURE_DIR / ("linkbench-%s.capture.txt" % stamp)
    header = ["# captured by tools/linkbench.py",
              "# reached over: %s" % where,
              "# the image this was taken on is named in the capture below",
              "# RAW CAPTURE. Curate into docs/MEASURED.md.",
              ""]
    path.write_text("\n".join(header + lines) + "\n", encoding="utf-8")
    return path


def selftest():
    failures = []
    if not BOARD_SCRIPT.is_file():
        failures.append("tools/board/linkbench_board.py is missing")
    else:
        text = BOARD_SCRIPT.read_text(encoding="utf-8")
        # The whole point of the tool is that temperature is part of the
        # result. If an edit drops it, the measurement becomes misleading
        # rather than merely less complete.
        for needed in ("thermal_zone0", "cooling_device1", "THROTTLED"):
            if needed not in text:
                failures.append("the board script no longer mentions %s, so it "
                                "would report timing without saying whether the "
                                "part was throttled" % needed)
    if failures:
        for f in failures:
            print("selftest FAIL: %s" % f, file=sys.stderr)
        return 1
    print("selftest: ok")
    return 0


def build_parser():
    p = argparse.ArgumentParser(description="Measure the inter-chip link cadence.")
    p.add_argument("--host", help="reach the board over secure shell instead of USB")
    p.add_argument("--user", default=probe.DEFAULT_USER)
    p.add_argument("--password")
    p.add_argument("--serial")
    p.add_argument("--stdout-only", action="store_true")
    p.add_argument("--selftest", action="store_true")
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.selftest:
        return selftest()
    try:
        if not BOARD_SCRIPT.is_file():
            raise probe.ProbeError("tools/board/linkbench_board.py is "
                                   "missing. Nothing was measured; a missing "
                                   "script is a failure.")
        if args.host:
            password = (args.password or os.environ.get("X8_PASSWORD")
                        or getpass.getpass("password for %s@%s: " % (args.user, args.host)))
            lines = run_over_ssh(args.host, args.user, password)
            where = "secure shell to %s" % args.host
        else:
            serial = probe.pick_device(args.serial)
            lines = run_over_adb(serial)
            where = "debug bridge, board %s" % serial
        if not lines:
            raise probe.ProbeError("the measurement produced no output. That is a "
                                   "failure, not an empty result.")
    except probe.ProbeError as exc:
        print("linkbench FAILED: %s" % exc, file=sys.stderr)
        return 1

    if not args.stdout_only:
        path = write_capture(lines, where)
        print("", file=sys.stderr)
        print("capture written: %s" % path, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
