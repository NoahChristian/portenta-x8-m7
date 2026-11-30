#!/usr/bin/env python3
"""Read application-processor registers over the debug port, with no Linux.

    python tools/imxpeek.py
    python tools/imxpeek.py --addr 0x30390058
    python tools/imxpeek.py --addr 0x80410314 --ap 1

The debug probe cannot halt this application processor: its core is a 64-bit
profile the pinned probe software will not drive over the two-wire interface,
and the four-wire interface is not usable because the header leaves the data-in
pin unconnected. What still works is the debug access port itself, which needs
no core control at all - so physical memory and peripheral registers can be
read while the processor keeps running or keeps resetting.

That is the only read path into this board when the network is down, the
console is not wired and the vendor flashing script - which runs on the
application processor itself - cannot be reached.

Two mechanics that this was built around, both of them learned by hitting them:

- **One faulted transaction poisons every later one.** The probe's command
  shell refuses all further access-port commands after a single fault, so a
  run of twenty reads where the third faults reports seventeen failures that
  never happened. Each read therefore gets its own invocation.
- **The access port returns the PREVIOUS read's data.** The value for an
  address comes from the following read of the read-buffer register, not from
  the data-register read that was issued for it. Reading only the data
  register yields the last address's value, labeled with this address.

A control address that must always be readable is read alongside, because a
fault means nothing until it is known that the port was working at the time.
"""
from __future__ import print_function

import argparse
import os
import re
import subprocess
import sys
import tempfile

# Read-only memory at the bottom of the map. Its first word is fixed in
# silicon, so a read that fails here is the port failing, not the address.
CONTROL_ADDR = 0x00000000

# The access port that reaches the system bus. The other one on this device
# faults on every address, so naming the wrong one looks like a dead board.
SYSTEM_AP = 0
# The access port that reaches the debug registers of the processor core.
DEBUG_AP = 1

# 32-bit transfers, no address auto-increment.
CSW_32BIT = 0x23000052

# Clears every sticky error flag in the debug port.
ABORT_CLEAR = 0x0000001E

# Powers up the debug and system domains and leaves them powered.
PWRUP = 0x50000000

DEFAULT_READS = [
    (SYSTEM_AP, 0x30390058, "reset controller, status candidate at 0x58"),
    (SYSTEM_AP, 0x3039005C, "reset controller, status candidate at 0x5C"),
    (SYSTEM_AP, 0x30390000, "reset controller, configuration"),
    (SYSTEM_AP, 0x30280000, "watchdog 1, control"),
    (SYSTEM_AP, 0x30280004, "watchdog 1, reset status"),
    (SYSTEM_AP, 0x30200008, "input/output bank 1, pin levels"),
    (SYSTEM_AP, 0x30200000, "input/output bank 1, data"),
    (SYSTEM_AP, 0x30200004, "input/output bank 1, direction"),
    (DEBUG_AP, 0x80410314, "core debug, power and reset status"),
    (DEBUG_AP, 0x80410088, "core debug, status and control"),
]

GUI_TOOLS = ("JLinkConfig", "JMem", "JFlash", "JLink")


def find_commander(explicit):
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
                        key = winreg.OpenKey(hive, r"Software\SEGGER\J-Link",
                                             0, winreg.KEY_READ | view)
                    except OSError:
                        continue
                    try:
                        roots.append(winreg.QueryValueEx(key, "InstallPath")[0])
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
    if sys.platform != "win32":
        return
    try:
        out = subprocess.check_output(["tasklist", "/FO", "CSV", "/NH"],
                                      stderr=subprocess.STDOUT)
        out = out.decode("ascii", "replace")
    except Exception:
        return
    busy = [t for t in GUI_TOOLS if ('"%s.exe"' % t) in out]
    if busy:
        sys.exit("these probe programs hold the probe: %s; close them, or "
                 "every command here blocks with no output" % ", ".join(busy))


def read_words(exe, ap, addrs, speed, timeout):
    """Read one or more addresses on one access port in a single invocation."""
    lines = ["SWDSelect",
             "SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
             "SWDWriteDP 1, 0x%08X" % PWRUP,
             "SWDReadDP 1"]
    for addr in addrs:
        lines += ["SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
                  "SWDWriteDP 2, 0x%08X" % (ap << 24),
                  "SWDWriteAP 0, 0x%08X" % CSW_32BIT,
                  "SWDWriteAP 1, 0x%08X" % addr,
                  "SWDReadAP 3",
                  "SWDReadDP 3"]
    lines.append("exit")

    fd, path = tempfile.mkstemp(suffix=".jlink", prefix="imxpeek-")
    with os.fdopen(fd, "w") as fh:
        fh.write("\n".join(lines) + "\n")
    cmd = [exe, "-if", "SWD", "-speed", str(speed), "-NoGui", "1",
           "-CommanderScript", path]
    try:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        out, _ = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, _ = proc.communicate()
    finally:
        try:
            os.unlink(path)
        except OSError:
            pass
    text = out.decode("ascii", "replace")

    # The value for each address is the read-buffer read that follows it.
    values = re.findall(r"Read DP register 3 = (ERROR|0x[0-9A-Fa-f]{8})", text)
    powered = re.search(r"Read DP register 1 = (0x[0-9A-Fa-f]{8})", text)
    found_dp = "Found SWD-DP" in text or "Found SW-DP" in text
    return values, (powered.group(1) if powered else None), found_dp, text


def dump_block(exe, args):
    """Read a run of words and print them with their text, if any.

    The text column is the reason this exists. Trained but unwritten memory
    and loaded code both look like arbitrary words one at a time; a block of
    loaded code carries recognizable strings, and a bootloader's banner is the
    cheapest proof that a bootloader is resident.
    """
    base = args.addr[0]
    addrs = [base + 4 * i for i in range(args.count)]
    vals, powered, found_dp, _ = read_words(
        exe, args.ap, [CONTROL_ADDR] + addrs, args.speed, args.timeout)
    if not found_dp:
        print("no debug port answered")
        return 3
    if not vals or vals[0] == "ERROR":
        print("the control read failed, so nothing here is about the address")
        return 3
    if powered and powered != "0xF0000000":
        print("debug port power register reads %s" % powered)

    got = vals[1:]
    printable = 0
    text_total = 0
    for i in range(0, len(got), 4):
        chunk = got[i:i + 4]
        words = []
        text = ""
        for j, v in enumerate(chunk):
            if v == "ERROR":
                words.append("--------")
                text += "...."
                continue
            words.append(v[2:].upper())
            n = int(v, 16)
            for shift in (0, 8, 16, 24):          # little-endian byte order
                b = (n >> shift) & 0xFF
                if 32 <= b < 127:
                    text += chr(b)
                    printable += 1
                else:
                    text += "."
                text_total += 1
        print("  0x%08X  %-36s |%s|"
              % (base + 4 * i, " ".join(words), text))

    if text_total:
        pct = 100.0 * printable / text_total
        print("")
        print("  %.0f%% of bytes fall in the printable range" % pct)
        print("  That share is WEAK evidence either way and no verdict is "
              "drawn from it: instruction encodings put plenty of bytes in "
              "the printable range without being text, which read as 50%% "
              "text for a block of vector code on this board. Read the words "
              "themselves - code shows opcode families repeating with "
              "register fields that march, and unwritten memory does not.")
    return 0


def write_word(exe, apsel, addr, value, speed, timeout):
    """Write one word, then read it back and say whether it took.

    **This path has never been executed against hardware.** It was written to
    hold the coprocessor's reset line low from outside the board and was not
    used, because the boot code was observed rewriting the same registers
    every few seconds and a whole-register write would have re-directed other
    pins in that bank during a boot that cannot be watched. Treat the first
    run of it as untested.

    A write through the access port reports nothing on success, so a write
    whose address is wrong, whose pad is muxed elsewhere, or whose register is
    read-only looks exactly like a write that worked. The read-back is what
    separates those, and it is part of the write rather than a later step
    somebody might not run.
    """
    lines = ["SWDSelect",
             "SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
             "SWDWriteDP 1, 0x%08X" % PWRUP,
             "SWDReadDP 1",
             "SWDWriteDP 2, 0x%08X" % (apsel << 24),
             "SWDWriteAP 0, 0x%08X" % CSW_32BIT,
             "SWDWriteAP 1, 0x%08X" % addr,
             "SWDWriteAP 3, 0x%08X" % value,
             "SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
             "SWDWriteDP 2, 0x%08X" % (apsel << 24),
             "SWDWriteAP 0, 0x%08X" % CSW_32BIT,
             "SWDWriteAP 1, 0x%08X" % addr,
             "SWDReadAP 3",
             "SWDReadDP 3",
             "exit"]

    fd, path = tempfile.mkstemp(suffix=".jlink", prefix="imxpoke-")
    with os.fdopen(fd, "w") as fh:
        fh.write("\n".join(lines) + "\n")
    cmd = [exe, "-if", "SWD", "-speed", str(speed), "-NoGui", "1",
           "-CommanderScript", path]
    try:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        out, _ = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, _ = proc.communicate()
    finally:
        try:
            os.unlink(path)
        except OSError:
            pass
    text = out.decode("ascii", "replace")
    back = re.findall(r"Read DP register 3 = (ERROR|0x[0-9A-Fa-f]{8})", text)
    return (back[-1] if back else "missing"), text


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--jlink")
    ap.add_argument("--speed", type=int, default=1000)
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--addr", type=lambda s: int(s, 0), action="append",
                    help="read this address instead of the default set")
    ap.add_argument("--ap", type=int, default=SYSTEM_AP,
                    help="access port for --addr (default the system bus)")
    ap.add_argument("--count", type=int, default=1,
                    help="consecutive words to read from --addr, in ONE "
                         "invocation. One word per invocation is too slow to "
                         "tell loaded code from unwritten memory, and that "
                         "distinction needs a block rather than a sample.")
    ap.add_argument("--write", type=lambda s: int(s, 0),
                    help="address to write; needs --value")
    ap.add_argument("--value", type=lambda s: int(s, 0),
                    help="word to write at --write")
    args = ap.parse_args()

    refuse_if_gui_running()
    exe = find_commander(args.jlink)

    if args.write is not None:
        if args.value is None:
            sys.exit("--write needs --value")
        print("writing 0x%08X to 0x%08X on access port %d"
              % (args.value, args.write, args.ap))
        back, _ = write_word(exe, args.ap, args.write, args.value,
                             args.speed, args.timeout)
        print("read back: %s" % back)
        if back == "ERROR":
            print("VERDICT: the read-back faulted, so the write is unproven.")
            return 3
        if back == "missing":
            print("VERDICT: no read-back value came out; nothing is proven.")
            return 3
        got = int(back, 16)
        if got == args.value:
            print("VERDICT: the register now holds what was written.")
            return 0
        print("VERDICT: the register holds 0x%08X, not 0x%08X. The write did "
              "not take, or the hardware overrode it." % (got, args.value))
        return 4

    if args.addr and args.count > 1:
        if len(args.addr) != 1:
            sys.exit("--count takes a single --addr")
        return dump_block(exe, args)

    if args.addr:
        reads = [(args.ap, a, "requested") for a in args.addr]
    else:
        reads = list(DEFAULT_READS)

    print("probe tool: %s" % exe)
    print("each read runs on its own, so one fault cannot report as many")
    print("")

    ok = faulted = 0
    for apsel, addr, what in reads:
        vals, powered, found_dp, text = read_words(
            exe, apsel, [CONTROL_ADDR, addr], args.speed, args.timeout)
        if not found_dp:
            print("  0x%08X  ap%d  NO DEBUG PORT -- probe or board not there"
                  % (addr, apsel))
            faulted += 1
            continue
        ctrl = vals[0] if len(vals) > 0 else "missing"
        got = vals[1] if len(vals) > 1 else "missing"
        if apsel == SYSTEM_AP and ctrl == "ERROR":
            note = "control read FAILED, so this fault is the port, not the " \
                   "address"
        elif got == "ERROR":
            note = "faulted while the port was working"
            faulted += 1
        else:
            note = ""
            ok += 1
        print("  0x%08X  ap%d  %-10s  %-28s %s"
              % (addr, apsel, got, what, note))
        if powered and powered != "0xF0000000":
            print("        debug port power register reads %s, not 0xF0000000"
                  % powered)

    print("")
    print("%d read(s) returned a value, %d faulted" % (ok, faulted))
    return 0


if __name__ == "__main__":
    sys.exit(main())
