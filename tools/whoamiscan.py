#!/usr/bin/env python3
"""Ask every serial port on this host who it is, using the identity report.

SPDX-License-Identifier: MIT

    python tools/whoamiscan.py                 every port, major 1
    python tools/whoamiscan.py --major 2
    python tools/whoamiscan.py --port COM24
    python tools/whoamiscan.py --list          enumerate only, open nothing

WHY THIS EXISTS. Finding a board by its hardware address means reading a
bench identifier out of a build tree and matching it against a neighbor
cache, which identifies a board by something a reader cannot verify and this
repository will not record. The identity report answers the same question
from the device itself: the caller declares the major it speaks, the device
answers in that major, and the first two lines are frozen so they can be
read before anything else is known.

THE HANDSHAKE LINES ARE WITHHELD BY DEFAULT, AND THAT COSTS SOMETHING.
Where a board sits behind a serial bridge chip, the data-terminal-ready line
is commonly wired to reset, so merely opening the port restarts the device.
Boards on this bench drive real loads, and a scan that resets one to ask its
name costs more than the answer. So `dtr`/`rts` are set on a closed port
here, before `open()`, which is the only ordering that avoids asserting them
at all on Windows.

**On a native USB device that line means something else entirely**, and the
first run of this script proved it: all three ports were silent. For a
composite device presenting a communications class port, data-terminal-ready
is the host saying it is listening, and both Arduino's core and Zephyr's
stack gate output on it. Withholding it guarantees silence from exactly the
devices that have no bridge chip to reset. Those two cases want opposite
treatment and nothing in the enumeration states which is which, so `--dtr`
asserts it and the choice is the caller's.

Silence therefore means no report arrived within the timeout. It is not an
empty report and not an absent board, and the output says so in those words.
`--listen` sends nothing at all, which separates a device that talks
unprompted from one that answers a request.

READING IS BOUNDED BY THIS SIDE. Everything that arrives is input from
something not yet identified, so the read stops on the first blank line
after the preamble, at a byte cap, or at a deadline, whichever comes first.
`shared/whoami.py` enforces the report's own bounds on top of that.

EXIT CODES

    0   at least one port answered with a readable report
    1   ports were opened and none answered
    2   no ports, or a requested port does not exist
"""
import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(os.path.dirname(HERE), "shared"))

import whoami                                              # noqa: E402

# Bounds this side chooses, independent of anything the far end says.
READ_BYTES = 8192
SETTLE = 0.15           # after open, before the request goes out
DEFAULT_TIMEOUT = 2.0


def ports():
    try:
        from serial.tools import list_ports
    except ImportError:
        raise SystemExit("pyserial is not installed: python -m pip install "
                         "pyserial")
    return sorted(list_ports.comports(), key=lambda p: p.device)


def describe(p):
    """One line about a port, from the host's own enumeration."""
    vid = "%04X" % p.vid if p.vid is not None else "----"
    pid = "%04X" % p.pid if p.pid is not None else "----"
    return "%-8s %s:%s  %s" % (p.device, vid, pid, p.description or "")


def ask(device, major, timeout, dtr=False, listen=False):
    """Send one request and read what comes back. Returns (text, note)."""
    import serial

    ser = serial.Serial()
    ser.port = device
    ser.baudrate = 115200
    ser.timeout = 0.2
    # Set on the CLOSED port, so opening never asserts them unasked. Where a
    # bridge chip ties this line to reset, asserting it restarts the board;
    # where the port is native to the device, withholding it silences the
    # board. Both happen on this bench, so the caller decides.
    ser.dtr = bool(dtr)
    ser.rts = bool(dtr)

    try:
        ser.open()
    except Exception as exc:                      # pyserial raises several
        return None, "could not open: %s" % exc

    try:
        time.sleep(SETTLE)
        ser.reset_input_buffer()
        if not listen:
            ser.write(("whoami %d\n" % major).encode("ascii"))
            ser.flush()

        chunks = []
        total = 0
        deadline = time.time() + timeout
        saw_body = False
        while time.time() < deadline and total < READ_BYTES:
            data = ser.read(256)
            if not data:
                continue
            chunks.append(data)
            total += len(data)
            joined = b"".join(chunks)
            # A blank line ends a report, but only once something that looks
            # like the preamble has arrived - otherwise leftover newlines in
            # the buffer would end the read before the device had spoken.
            if b"schema" in joined:
                saw_body = True
            if saw_body and (b"\n\n" in joined or b"\r\n\r\n" in joined):
                break
        text = strip_echo(b"".join(chunks), major, listen)
        return cut_console(text), None
    finally:
        ser.close()


def cut_console(raw):
    """End the report at the first escape byte.

    A console that offers a shell prints a decorated prompt after the report
    and then whatever else it logs. Those lines came back through the reader
    as FIELDS - a repeating device fault on one board was printed here under
    the identity of that board, as though the board had reported it. A report
    is plain text by its grammar, so an escape byte is the console talking
    rather than the report continuing, and that is where this stops reading.
    """
    if not raw:
        return raw
    cut = raw.find(b"\x1b")
    return raw if cut < 0 else raw[:cut]


def strip_echo(raw, major, listen):
    """Drop the device's echo of the request, if it echoed one.

    A console that echoes puts `whoami 1` on the first line, so the frozen
    preamble is no longer first and the reader refuses the whole report -
    which is what it should do, because a reader that hunts for `schema`
    anywhere in a stream will find one in a field value too. The echo is
    removed here instead, by matching THE EXACT BYTES THIS SIDE SENT and
    nothing else, so a report that is genuinely missing its preamble still
    fails. A real board on this bench echoes; that is what found this.
    """
    if listen or not raw:
        return raw
    sent = ("whoami %d" % major).encode("ascii")
    for ending in (b"\r\n", b"\n"):
        if raw.startswith(sent + ending):
            return raw[len(sent) + len(ending):]
    return raw


def report_lines(rep):
    out = ["    schema %s   speaks %s%s"
           % (rep.schema,
              " ".join(str(m) for m in rep.speaks) or "(none)",
              "  (truncated)" if rep.speaks_truncated else "")]
    if rep.refusal:
        out.append("    REFUSAL - it cannot speak the major that was asked")
        out.append("    for, and answered with the preamble alone. That is a")
        out.append("    correct answer, not a failure.")
        return out
    for label, value in rep.fields:
        out.append("    %-11s %s" % (label, value))
    if rep.fields_seen > len(rep.fields):
        out.append("    (%d more field(s) past the reader's cap)"
                   % (rep.fields_seen - len(rep.fields)))
    if rep.special_blocks:
        out.append("    special blocks: %d" % rep.special_blocks)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--major", type=int, default=1,
                    help="the major this caller declares (default 1)")
    ap.add_argument("--port", action="append",
                    help="just this port; repeatable")
    ap.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT,
                    help="seconds to wait for a report (default 2)")
    ap.add_argument("--list", action="store_true",
                    help="enumerate ports and open none of them")
    ap.add_argument("--dtr", action="store_true",
                    help="assert the handshake lines; needed by a native USB "
                         "port, and a reset on a board behind a bridge chip")
    ap.add_argument("--listen", action="store_true",
                    help="send nothing, just read, to see unprompted output")
    args = ap.parse_args()

    found = ports()
    if not found:
        print("no serial ports on this host", file=sys.stderr)
        return 2

    print("=== %d port(s) enumerated" % len(found))
    for p in found:
        print("  " + describe(p))

    if args.list:
        return 0

    wanted = found
    if args.port:
        names = set(n.upper() for n in args.port)
        wanted = [p for p in found if p.device.upper() in names]
        missing = names - set(p.device.upper() for p in wanted)
        if missing:
            print("no such port: %s" % ", ".join(sorted(missing)),
                  file=sys.stderr)
            return 2

    answered = 0
    for p in wanted:
        print()
        print("=== %s" % describe(p))
        raw, note = ask(p.device, args.major, args.timeout,
                        dtr=args.dtr, listen=args.listen)
        if note:
            print("    %s" % note)
            continue
        if not raw:
            # SILENCE IS NOT ABSENCE. Said in these words because a scan that
            # prints nothing here reads as "no board", and the likeliest
            # cause is a board that needs the reset this scan withholds.
            print("    no bytes within %.1fs. That is silence, not an empty"
                  % args.timeout)
            print("    report and not an absent board - this scan holds the")
            print("    reset line low, so a device that only talks after a")
            print("    reset will not answer it.")
            continue
        try:
            rep = whoami.parse(raw)
        except whoami.WhoamiError as exc:
            print("    %d byte(s) arrived and are not a report: %s"
                  % (len(raw), exc.status))
            shown = raw[:160].decode("latin-1").replace("\r", "\\r")
            shown = shown.replace("\n", "\\n")
            print("    first bytes: %s" % shown)
            continue
        answered += 1
        for line in report_lines(rep):
            print(line)

    print()
    print("=== %d of %d port(s) answered with a readable report"
          % (answered, len(wanted)))
    return 0 if answered else 1


if __name__ == "__main__":
    sys.exit(main())
