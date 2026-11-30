#!/usr/bin/env python3
"""Reach the Cortex-M7 over serial wire debug (SWD) with an external probe.

    python tools/m7probe.py identify
    python tools/m7probe.py halt
    python tools/m7probe.py go
    python tools/m7probe.py flash --image backup/<vendor image>.bin

Why this exists alongside `m7load.py`, which already flashes the coprocessor:
`m7load.py` runs OpenOCD *on the i.MX*, so every one of its commands needs
Linux up and the network reachable. When Linux does not boot, that tool cannot
be used at all, and the coprocessor is one of the things that can stop Linux
booting - it holds the request line the bridge driver services. This tool
reaches the same debug port from outside the board, so the coprocessor can be
halted or reflashed with nothing on the application processor running.

On this carrier the debug header is wired to the **coprocessor's** debug port,
not the application processor's, so nothing here is a route into Linux. What it
buys is the ability to stop the coprocessor and to put a known image back.

Three operating notes, each of which has cost bench time somewhere:

- The probe configuration utility holds the probe exclusively. While it is
  open, every command-line probe tool blocks inside its open call and prints
  nothing at all, so this script checks for it first and names it.
- The probe is driven only from a script file ending in `exit`. Driven
  interactively without a terminal it loops on end-of-input and writes an
  output file that grows without bound.
- Connecting halts the target. That is the point of `halt`, and it is a
  side effect of `identify` worth stating, because a halted coprocessor stops
  answering the bridge until `go` or a reset releases it.
"""
from __future__ import print_function

import argparse
import os
import subprocess
import sys
import tempfile

# The X8 carries the 112-pin AI package, 1 MB of flash in each bank. Naming the
# wrong package gives the probe a flash geometry that does not match, and a
# write past the end of the declared bank is reported as a verify failure
# rather than as a bad device name.
DEVICE = "STM32H747AI_M7"

# Bank 1 holds the coprocessor image; the vendor's flashing script writes here.
M7_BASE = 0x08000000
# Bank 2 holds the second core's application, started by the coprocessor only
# if its first word passes a top-byte test.
M4_BASE = 0x08100000
# The factory-programmed unique identifier, three words.
UID_BASE = 0x1FF1E800

SPEED_KHZ = 4000

GUI_TOOLS = ("JLinkConfig", "JMem", "JFlash", "JLink")


def find_commander(explicit):
    """Locate the probe's command-line tool without hard-coding a path."""
    if explicit:
        if not os.path.isfile(explicit):
            sys.exit("no probe tool at %s" % explicit)
        return explicit

    env = os.environ.get("JLINK_EXE")
    if env and os.path.isfile(env):
        return env

    roots = []
    try:
        if sys.platform == "win32":
            import winreg
            for hive in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
                for view in (0, getattr(winreg, "KEY_WOW64_32KEY", 0)):
                    try:
                        key = winreg.OpenKey(
                            hive, r"Software\SEGGER\J-Link", 0,
                            winreg.KEY_READ | view)
                    except OSError:
                        continue
                    try:
                        path, _ = winreg.QueryValueEx(key, "InstallPath")
                        roots.append(path)
                    except OSError:
                        pass
                    finally:
                        key.Close()
    except ImportError:
        pass

    for var in ("ProgramFiles(x86)", "ProgramFiles"):
        base = os.environ.get(var)
        if base:
            roots.append(os.path.join(base, "SEGGER", "JLink"))

    for root in roots:
        for name in ("JLink.exe", "JLinkExe", "JLink"):
            cand = os.path.join(root, name)
            if os.path.isfile(cand):
                return cand

    sys.exit("could not find the probe's command-line tool; pass --jlink")


def refuse_if_gui_running():
    """A held probe makes every command below block with no message at all."""
    if sys.platform != "win32":
        return
    try:
        out = subprocess.check_output(
            ["tasklist", "/FO", "CSV", "/NH"],
            stderr=subprocess.STDOUT).decode("ascii", "replace")
    except Exception:
        return
    running = [t for t in GUI_TOOLS if ('"%s.exe"' % t) in out]
    if running:
        sys.exit("these probe programs are open and hold the probe: %s\n"
                 "close them, or this script would block with no output"
                 % ", ".join(running))


# Profiles the pinned probe software will not connect to. Asking for one of
# these puts up a modal dialog saying so, and a dialog holds the probe: every
# later probe command then blocks inside its open call with no error, no
# timeout and no message, which reads as a dead board rather than as a tool
# that was never going to work.
UNSUPPORTED = ("CORTEX-A", "_A53", "_A35", "_A55", "_A7", "_A9", "_A72")


def refuse_unsupported_core(args):
    name = (args.device or "").upper()
    if any(tag in name for tag in UNSUPPORTED):
        sys.exit(
            "this probe software will not connect to %s.\n"
            "Asking it to raises a modal dialog, and the dialog holds the "
            "probe, so every later probe command blocks with no output.\n"
            "The application processor's core cannot be halted from this "
            "bench. What does work is register and memory access with no "
            "core connect at all:\n"
            "    python tools/imxpeek.py --addr <address> [--ap <n>]\n"
            "which selects no device and so never reaches the device table."
            % args.device)


def run_script(exe, lines, args):
    """Write the command file, run it once, and return what the probe said."""
    device, interface = args.device, args.interface
    speed, timeout = args.speed, args.timeout
    body = list(lines)
    if body[-1] != "exit":
        body.append("exit")

    fd, path = tempfile.mkstemp(suffix=".jlink", prefix="m7probe-")
    with os.fdopen(fd, "w") as fh:
        for line in body:
            fh.write(line + "\n")

    cmd = [exe,
           "-device", device,
           "-if", interface,
           "-speed", str(speed),
           "-autoconnect", "1",
           "-NoGui", "1",
           "-ExitOnError", "1",
           "-CommanderScript", path]
    print("$ " + " ".join(cmd))
    print("--- script ---")
    for line in body:
        print("  " + line)
    print("--------------")
    try:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        out, _ = proc.communicate(timeout=timeout)
        rc = proc.returncode
    except subprocess.TimeoutExpired:
        proc.kill()
        out, _ = proc.communicate()
        print(out.decode("ascii", "replace"))
        sys.exit("the probe tool did not finish within %d s" % timeout)
    finally:
        try:
            os.unlink(path)
        except OSError:
            pass

    text = out.decode("ascii", "replace")
    print(text)
    return text, rc


def verdict(text, rc):
    """Say what happened rather than leaving the caller to read the log."""
    lowered = text.lower()

    # Two different failures read almost alike in the log, and they send a
    # person to two different places. "connect to J-Link" is the probe itself
    # not being on this machine's bus; "connect to target" is the probe being
    # present and the wiring to the chip not working. Test the probe case
    # first, because its text also contains the word connect.
    probe_missing = ("cannot connect to j-link" in lowered
                     or "no j-link" in lowered
                     or "no emulator" in lowered
                     or "via usb...failed" in lowered)
    if probe_missing:
        print("VERDICT: no probe on this machine's bus. The probe's own cable "
              "has to go into this machine, not only onto the board.")
        return 4
    # A third failure sits between those two and is the one that misleads: the
    # debug port answers with its identifier and the CPU still cannot be
    # attached. Reporting that as a wiring fault sends somebody to check five
    # wires that the log has already shown to be good, because an answer from
    # the debug port cannot arrive over wiring that is not working.
    dp_found = "found sw-dp" in lowered
    no_cpu = ("can not attach to cpu" in lowered
              or "cannot attach to cpu" in lowered)
    if dp_found and no_cpu:
        print("VERDICT: the debug port answered and the CPU did not attach.")
        print("  The wiring and the supply are PROVEN GOOD by that answer: a "
              "reference voltage was read and the port returned its "
              "identifier.")
        print("  The debug port sits in a power domain that stays alive, so "
              "it answers while the core is held in reset or its own domain "
              "is unpowered. Those are the two causes to separate next.")
        print("  On this board the application processor drives the "
              "coprocessor's reset line, so a coprocessor held in reset is a "
              "statement about the application processor, and it means the "
              "coprocessor is not executing and cannot be loading the link.")
        return 6
    if "connect to target" in lowered or "could not find core" in lowered:
        print("VERDICT: the probe is here but did not reach the debug port. "
              "Check the wiring, that the board is powered, and that the "
              "reference voltage pin is connected.")
        return 3
    if "cannot connect" in lowered or "could not connect" in lowered:
        print("VERDICT: a connect failed and the log above says which end.")
        return 3
    if rc != 0:
        print("VERDICT: the probe tool exited %d. Read the log above." % rc)
        return rc
    print("VERDICT: the probe tool completed.")
    return 0


def cmd_identify(args, exe):
    lines = ["h",
             "regs",
             "mem32 0x%08X, 8" % M7_BASE,
             "mem32 0x%08X, 2" % M4_BASE,
             "mem32 0x%08X, 3" % UID_BASE]
    text, rc = run_script(exe, lines, args)
    code = verdict(text, rc)
    if code == 0:
        print("The core is now HALTED and stays halted. It will not answer "
              "the bridge until `go` or a board reset releases it.")
    return code


def cmd_halt(args, exe):
    text, rc = run_script(exe, ["h", "regs"], args)
    code = verdict(text, rc)
    if code == 0:
        print("HALTED. Reset the application processor now and watch whether "
              "Linux boots with the coprocessor stopped.")
    return code


def cmd_go(args, exe):
    text, rc = run_script(exe, ["r", "g"], args)
    code = verdict(text, rc)
    if code == 0:
        print("Reset and released. The coprocessor is executing whatever is "
              "in bank 1.")
    return code


def cmd_scan(args, exe):
    """Report the chain. A failed connect still names what answered.

    The probe connects lazily, so a script holding no target command never
    talks to the board and reports success having done nothing. A single byte
    read is enough to force the connect, and the connect log is the output
    being collected here rather than the byte.
    """
    text, rc = run_script(exe, ["mem8 0x00000000, 1"], args)
    return verdict(text, rc)


def cmd_flash(args, exe):
    image = args.image
    if not os.path.isfile(image):
        sys.exit("no image at %s" % image)
    size = os.path.getsize(image)
    if size == 0:
        sys.exit("%s is empty" % image)
    print("image %s, %d bytes, to 0x%08X" % (image, size, args.addr))

    # No chip erase. A chip erase would also take out bank 2, and the second
    # core's application is only restored by a service on the application
    # processor, which is the thing that is not running.
    lines = ["h",
             'loadbin "%s", 0x%08X' % (image, args.addr),
             'verifybin "%s", 0x%08X' % (image, args.addr),
             "r",
             "g"]
    text, rc = run_script(exe, lines, args)
    code = verdict(text, rc)
    if code:
        return code
    lowered = text.lower()
    if "verify" in lowered and ("failed" in lowered or "mismatch" in lowered):
        print("VERDICT: the readback did not match the file. The flash does "
              "NOT hold this image.")
        return 5
    print("Written and verified, then reset and released.")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--jlink", help="path to the probe's command-line tool")
    ap.add_argument("--device", default=DEVICE)
    # Which wires the probe drives. The two-wire mode reaches a microcontroller
    # debug port; the four-wire mode reports the identity code of every test
    # access port in the chain, which is what names the chip on the other end
    # of a header rather than leaving it to be inferred.
    ap.add_argument("--interface", default="SWD", choices=("SWD", "JTAG"))
    ap.add_argument("--speed", type=int, default=SPEED_KHZ)
    ap.add_argument("--timeout", type=int, default=180)
    sub = ap.add_subparsers(dest="cmd")

    sub.add_parser("identify", help="read flash, registers and the unique "
                                    "identifier; leaves the core halted")
    sub.add_parser("halt", help="halt the core and leave it halted")
    sub.add_parser("go", help="reset and release the core")
    sub.add_parser("scan", help="connect and report what is on the header, "
                                "without reading or writing anything")

    fl = sub.add_parser("flash", help="write an image to bank 1 and verify it")
    fl.add_argument("--image", required=True)
    fl.add_argument("--addr", type=lambda s: int(s, 0), default=M7_BASE)

    args = ap.parse_args()
    if not args.cmd:
        ap.print_help()
        return 2

    refuse_if_gui_running()
    refuse_unsupported_core(args)
    exe = find_commander(args.jlink)
    print("probe tool: %s" % exe)

    return {"identify": cmd_identify, "halt": cmd_halt, "go": cmd_go,
            "scan": cmd_scan, "flash": cmd_flash}[args.cmd](args, exe)


if __name__ == "__main__":
    sys.exit(main())
