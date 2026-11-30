#!/usr/bin/env python3
"""Read application-processor registers over the debug port, with no Linux.

    python tools/imxpeek.py
    python tools/imxpeek.py --addr 0x30390058
    python tools/imxpeek.py --addr 0x80410314 --ap 1
    python tools/imxpeek.py --addr 0x30280000 --size 16
    python tools/imxpeek.py --write 0x30280002 --value 0x5555 --size 16

The debug probe cannot halt this application processor: the pinned probe
software carries no entry for this core, and asking it for one raises a modal
dialog that holds the probe until somebody dismisses it, after which every
later probe command blocks with no error and no output.

CORRECTED 2026-11-30. An earlier version of this paragraph blamed the
four-wire interface, saying the header leaves the data-in pin unconnected.
That pin was wired by hand and the chain is now detected - one device,
TotalIRLen 4 - so the four-wire interface works and the refusal is the
software, not the wiring. Anyone reading the old sentence would have gone
looking for a cable fault that is not there.

What still works is the debug access port itself, which needs no core control
at all - so physical memory and peripheral registers can be read, and written,
while the processor keeps running or keeps resetting.

That is the only read path into this board when the network is down, the
console is not wired and the vendor flashing script - which runs on the
application processor itself - cannot be reached.

Three mechanics that this was built around, all of them learned by hitting
them:

- **One faulted transaction poisons every later one.** The probe's command
  shell refuses all further access-port commands after a single fault, so a
  run of twenty reads where the third faults reports seventeen failures that
  never happened. Each read therefore gets its own invocation.
- **The access port returns the PREVIOUS read's data.** The value for an
  address comes from the following read of the read-buffer register, not from
  the data-register read that was issued for it. Reading only the data
  register yields the last address's value, labeled with this address.
- **The data register keeps the value that was written to it**, so reading it
  back inside the same invocation returns what was written whether or not the
  memory took it. Measured 2026-11-30: 0xA5A5A5A5 written to 0x50000000, which
  this board's memory does not back, read back as 0xA5A5A5A5 from inside the
  write and as 0xFFEFFFFF from a later invocation. A write is therefore proved
  only by a read in a FRESH invocation.

A control address that must always be readable is read alongside, because a
fault means nothing until it is known that the port was working at the time.

Sub-word accesses matter on this part: several registers are 16 bits wide and
sit in pairs inside one 32-bit word, so a 32-bit read of one of them returns
its neighbor in the other half. The watchdog's control and service registers
are such a pair, which is why --size exists.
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

# The access-port control word with the transfer width left out, and no
# address auto-increment. The low three bits carry the width, so the three
# sizes differ only in that field.
CSW_NO_SIZE = 0x23000050
CSW_WIDTH_FIELD = {8: 0, 16: 1, 32: 2}

# The program-counter sample registers in the core's debug block. Reading the
# low half takes the sample; the high half completes that SAME sample, so the
# two have to be read in one invocation - read separately, the halves come
# from different moments and splice into an address the core never held.
PCSR_LO = 0x804100A0
PCSR_HI = 0x804100AC

# The core's power and reset status register, and its sticky reset flag. The
# flag is set by a reset and CLEARED BY BEING READ, so each read reports
# whether a reset happened since the previous read rather than at some time
# in the past - which is what makes it usable as a timestamp inside a burst.
EDPRSR = 0x80410314
STICKY_RESET = 0x00000008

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


def csw_for(size):
    """The control word for a transfer this many bits wide."""
    return CSW_NO_SIZE | CSW_WIDTH_FIELD[size]


def lane_shift(size, addr):
    """Where in the data register a sub-word transfer sits.

    A 16-bit register at an address ending in 2 rides the upper half of the
    data register. Taking the lower half as its value returns the register
    NEXT DOOR under this register's name, and the watchdog's control and
    service registers are exactly such a pair at 0x30280000 and 0x30280002.
    """
    if size == 32:
        return 0
    return (addr & 3) * 8


def extract(size, addr, word):
    """Take a sub-word value out of a data-register read."""
    if size == 32:
        return word
    return (word >> lane_shift(size, addr)) & ((1 << size) - 1)


def place(size, addr, value):
    """Put a sub-word value where the data register expects to find it."""
    if size == 32:
        return value & 0xFFFFFFFF
    return (value & ((1 << size) - 1)) << lane_shift(size, addr)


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


def read_words(exe, ap, addrs, speed, timeout, size=32):
    """Read one or more addresses on one access port in a single invocation."""
    lines = ["SWDSelect",
             "SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
             "SWDWriteDP 1, 0x%08X" % PWRUP,
             "SWDReadDP 1"]
    for addr in addrs:
        lines += ["SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
                  "SWDWriteDP 2, 0x%08X" % (ap << 24),
                  "SWDWriteAP 0, 0x%08X" % csw_for(size),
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

    # The value for each address is the read-buffer read that follows it, and
    # each read is tied to its address by the target-address write PRECEDING
    # it in the transcript rather than by its position in the output. Counting
    # positions breaks on a dropped line: seven missing out of 2600 shifted
    # every later value onto the wrong address and reported 1297 samples in a
    # region the core had never entered.
    seen = []
    pending = None
    for m in re.finditer(r"Write AP register 1 = (0x[0-9A-Fa-f]{8})"
                         r"|Read DP register 3 = (ERROR|0x[0-9A-Fa-f]{8})",
                         text):
        if m.group(1) is not None:
            pending = int(m.group(1), 16)
        elif pending is not None:
            seen.append((pending, m.group(2)))
            pending = None

    values = []
    j = 0
    for addr in addrs:
        if j < len(seen) and seen[j][0] == addr:
            values.append(seen[j][1])
            j += 1
        else:
            values.append("MISSING")

    # A sub-word read arrives in the byte lanes its address selects, so the
    # value has to be taken out of the word rather than used whole.
    if size != 32:
        digits = size // 4
        narrowed = []
        for addr, v in zip(addrs, values):
            if not v.startswith("0x"):
                narrowed.append(v)
            else:
                narrowed.append("0x%0*X"
                                % (digits, extract(size, addr, int(v, 16))))
        values = narrowed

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
    if args.size != 32:
        print("--count walks 32-bit words; --size is for single reads, and "
              "mixing them would label each value with the wrong address")
        return 2
    base = args.addr[0]
    addrs = [base + 4 * i for i in range(args.count)]
    vals, powered, found_dp, _ = read_words(
        exe, args.ap, [CONTROL_ADDR] + addrs, args.speed, args.timeout)
    if not found_dp:
        print("no debug port answered")
        return 3
    if not vals or not vals[0].startswith("0x"):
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
            if not v.startswith("0x"):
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


def region_of(pc):
    """Name the address space a sampled program counter falls in.

    The regions are what make a reset visible without any extra reads: the
    counter cannot walk from kernel space down to boot read-only memory, so
    seeing it there means the core started over.
    """
    if pc is None:
        return "faulted"
    if pc == 0:
        # Not the core running at address zero: the sample register reads
        # zero while there is no valid sample to give, which is what a core
        # held in reset or powered down looks like. Calling this boot
        # read-only memory put 721 samples in a region the core never
        # entered, and the reset window is exactly what the trace is for.
        return "no sample"
    if pc >= 0xFFFFFF8000000000:
        return "kernel"
    if pc >= 0x0000010000000000:
        return "unexpected"
    if pc >= 0x0000004000000000:
        return "user space"
    if pc >= 0x40000000:
        return "main memory"
    if pc >= 0x00900000:
        return "on-chip RAM"
    if pc >= 0x00100000:
        return "low"
    return "boot ROM"


def sample_pc(exe, args):
    """Take a burst of program-counter samples in ONE invocation, as a trace.

    This needs no core halt, which is the only reason it is possible here -
    the probe software refuses to halt this core at all.

    WHY A BURST RATHER THAN A LOOP. One sample per invocation costs a second
    or more, so a loop takes about ten samples across a fifteen-second boot
    and cannot resolve anything inside it. Batching the reads into a single
    invocation runs them back to back at wire speed instead.

    HOW THE RESET IS FOUND, AND TWO WAYS THAT DID NOT WORK. Taking the first
    faulted read as the reset assumed a reset kills the port; **it does not
    on this board** - reads succeeded eighteen times in twenty while it was
    resetting every fifteen seconds, and whole bursts came back across resets
    that were certainly happening. Reading the sticky reset flag alongside
    each sample was worse: it cost a third read per sample, four reads went
    missing out of 4500, and because the values are matched to addresses by
    position, that gap shifted every sample after it and reported most of the
    burst as zero.

    So nothing is added. The boot cycle itself crosses address spaces - boot
    read-only memory, then the loader relocated to the top of memory, then
    kernel addresses - and a reset shows up as the counter dropping out of
    kernel space back down to the low addresses. The run boundaries ARE the
    cycle, and the samples before the drop are the last thing the kernel ran.
    """
    pairs = [PCSR_LO, PCSR_HI] * args.sample
    vals, _powered, found_dp, _text = read_words(
        exe, DEBUG_AP, pairs, args.speed, args.timeout)
    if not found_dp:
        print("no debug port answered")
        return 3

    pcs = []
    for i in range(0, len(vals) - 1, 2):
        lo, hi = vals[i], vals[i + 1]
        if not lo.startswith("0x") or not hi.startswith("0x"):
            pcs.append(None)
        else:
            pcs.append((int(hi, 16) << 32) | int(lo, 16))

    good = [p for p in pcs if p is not None]
    print("%d sample(s) asked for, %d returned a program counter"
          % (args.sample, len(good)))
    if len(good) < args.sample:
        print("%d sample(s) were dropped by the probe and are counted as "
              "gaps rather than folded into neighbors"
              % (args.sample - len(good)))
    if not good:
        return 3

    counts = {}
    for p in good:
        counts[p] = counts.get(p, 0) + 1
    print("")
    print("  where the core spent the burst")
    for p, n in sorted(counts.items(), key=lambda kv: -kv[1])[:6]:
        print("    0x%016X  %-22s %d sample(s)" % (p, region_of(p), n))

    # Samples with no valid value are dropped rather than kept as a region.
    # They arrive interleaved with running code - 1385 of them in runs of
    # four or fewer during a normal boot - so keeping them splits every run
    # into fragments and hides the one transition the trace exists to show.
    seq = [p for p in pcs if p not in (None, 0)]
    print("  %d sample(s) carried no valid value and are left out of the "
          "sequence below" % (len(pcs) - len(seq)))

    runs = []
    for p in seq:
        r = region_of(p)
        if runs and runs[-1][0] == r:
            runs[-1][1] += 1
        else:
            runs.append([r, 1, p])
    print("")
    print("  the burst as runs, in order (region, samples)")
    for r, n, _first in runs[:40]:
        print("    %-22s %d" % (r, n))
    if len(runs) > 40:
        print("    ... %d more run(s)" % (len(runs) - 40))

    ran = ("kernel", "user space")
    died = ("boot ROM", "low")
    for i in range(1, len(runs)):
        if runs[i - 1][0] in ran and runs[i][0] in died:
            at = sum(n for _r, n, _f in runs[:i])
            print("")
            print("  RESET: left %s for '%s' at sample %d. The counter cannot "
                  "walk there, so the core started over. The last twelve "
                  "addresses it ran, oldest first:"
                  % (runs[i - 1][0], runs[i][0], at))
            for p in seq[max(0, at - 12):at]:
                print("    0x%016X  %s" % (p, region_of(p)))
    return 0


def write_word(exe, apsel, addr, value, speed, timeout, size=32):
    """Write one value. It does NOT check itself; the caller does that.

    RAN AGAINST HARDWARE 2026-11-30, having been written and left untested.
    What the first run taught is why there is no read-back in here any more.

    This function used to write and then read the same address back inside
    one invocation, and report the comparison as a verdict. It said a write
    had succeeded when the value had landed nowhere at all: the data register
    holds what was written to it, so reading it afterwards returns that value
    whatever the memory behind the address did. 0xA5A5A5A5 written to
    0x50000000 - an address this board's memory does not back - was reported
    as written, and a separate read of it returned 0xFFEFFFFF.

    So verification is a read in a FRESH invocation, which also re-reads the
    control address and so reports whether the port was working at the time.
    Writes were confirmed this way on this board at 0x00187FF0.
    """
    lines = ["SWDSelect",
             "SWDWriteDP 0, 0x%08X" % ABORT_CLEAR,
             "SWDWriteDP 1, 0x%08X" % PWRUP,
             "SWDReadDP 1",
             "SWDWriteDP 2, 0x%08X" % (apsel << 24),
             "SWDWriteAP 0, 0x%08X" % csw_for(size),
             "SWDWriteAP 1, 0x%08X" % addr,
             "SWDWriteAP 3, 0x%08X" % place(size, addr, value),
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
    return out.decode("ascii", "replace")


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
    ap.add_argument("--sample", type=int,
                    help="take this many program-counter samples in ONE "
                         "invocation, as a trace. A reset truncates the "
                         "burst, so the first fault in it marks the instant "
                         "the core died and the samples before it are what "
                         "it ran last.")
    ap.add_argument("--size", type=int, default=32, choices=(8, 16, 32),
                    help="transfer width in bits, for --addr and for --write. "
                         "Several registers on this part are 16 bits wide and "
                         "sit in pairs inside one word, so a 32-bit access to "
                         "one of them returns or overwrites its neighbor.")
    ap.add_argument("--write", type=lambda s: int(s, 0),
                    help="address to write; needs --value")
    ap.add_argument("--value", type=lambda s: int(s, 0),
                    help="value to write at --write")
    args = ap.parse_args()

    refuse_if_gui_running()
    exe = find_commander(args.jlink)

    if args.sample:
        return sample_pc(exe, args)

    if args.write is not None:
        if args.value is None:
            sys.exit("--write needs --value")
        stride = args.size // 8
        if args.write % stride:
            sys.exit("0x%08X is not aligned for a %d-bit access"
                     % (args.write, args.size))
        digits = args.size // 4
        wanted = args.value & ((1 << args.size) - 1)
        print("writing 0x%0*X to 0x%08X on access port %d, %d bits wide"
              % (digits, wanted, args.write, args.ap, args.size))
        write_word(exe, args.ap, args.write, wanted,
                   args.speed, args.timeout, args.size)

        # A fresh invocation, because the data register would otherwise hand
        # back the value just written and call a write that landed nowhere a
        # success. That happened on this board before this was separated.
        vals, _powered, found_dp, _text = read_words(
            exe, args.ap, [CONTROL_ADDR, args.write], args.speed,
            args.timeout, args.size)
        if not found_dp:
            print("VERDICT: no debug port answered the check, so the write is "
                  "unproven.")
            return 3
        ctrl = vals[0] if len(vals) > 0 else "missing"
        back = vals[1] if len(vals) > 1 else "missing"
        if not ctrl.startswith("0x"):
            print("VERDICT: the control read failed, so the check says "
                  "nothing about the write.")
            return 3
        if not back.startswith("0x"):
            print("VERDICT: the check read faulted, so the write is unproven.")
            return 3
        print("checked by a separate read: %s" % back)
        if int(back, 16) == wanted:
            print("VERDICT: the location now holds what was written.")
            return 0
        print("VERDICT: the location holds %s, not 0x%0*X. Either the write "
              "did not take, or code on the board has already overwritten it "
              "- some locations here are rewritten every few seconds."
              % (back, digits, wanted))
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
            exe, apsel, [CONTROL_ADDR, addr], args.speed, args.timeout,
            args.size)
        if not found_dp:
            print("  0x%08X  ap%d  NO DEBUG PORT -- probe or board not there"
                  % (addr, apsel))
            faulted += 1
            continue
        ctrl = vals[0] if len(vals) > 0 else "missing"
        got = vals[1] if len(vals) > 1 else "missing"
        if apsel == SYSTEM_AP and not ctrl.startswith("0x"):
            note = "control read FAILED, so this fault is the port, not the " \
                   "address"
        elif not got.startswith("0x"):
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
