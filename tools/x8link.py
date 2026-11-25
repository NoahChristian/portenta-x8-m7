#!/usr/bin/env python3
"""x8link - talk to the coprocessor from the host or the Linux side.

    python tools/x8link.py whoami --host <address>
    python tools/x8link.py whoami --adb
    python tools/x8link.py --selftest

WHAT THIS IS. The host end of the framed link: it builds verb requests, waits
for the matching reply, and - before anything else - asks the far end who it
is and decides whether to keep talking.

THE IDENTITY CHECK IS NOT A PLEASANTRY. It runs first, and a mismatch stops
the conversation rather than logging a warning and carrying on. A host that
talks to firmware speaking a different major is not being robust; it is
guessing at field positions, and it will be confidently wrong rather than
obviously broken. The one thing this board can do that most host-plus-device
pairs cannot is reflash the far end, so a mismatch has a real remedy - but
taking it is a decision, not something to paper over.

READING A REPORT IS PARSING UNTRUSTED INPUT. The report comes from something
not yet identified, so every number in it - including the counts that say how
far to read - is input rather than instruction. That is why the parser is the
vendored upstream one, which bounds all of them, rather than something
written here.

TRANSPORTS ARE PLUGGABLE BECAUSE THE DEVICE NODE IS AWKWARD. The byte pipe on
the board is root-owned, and a container does not see it at all unless it is
passed in explicitly. So the transport is an interface with three
implementations: a loopback for tests, and two that reach a real board. See
docs/MEASURED.md for the permission and container findings behind that.
"""

import argparse
import os
import pathlib
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "shared"))

import linkframe as lf          # noqa: E402
import whoami as whoami_parse   # noqa: E402  - the vendored upstream reader

DEVICE = "/dev/x8h7_ui"

# Mirrors shared/linkverb.h. Kept in step by tools/test_x8link.py, which
# checks these against the header rather than trusting that someone updated
# both.
T_REQUEST = 0x83
T_REPLY = 0x04
V_WHOAMI = 0x01

S_OK = 0x00
S_UNKNOWN = 0x01
S_DENIED = 0x02
S_BAD_ARGS = 0x03
S_TOO_BIG = 0x04
S_FAILED = 0x05

STATUS_NAMES = {
    S_OK: "ok",
    S_UNKNOWN: "no such verb on this build",
    S_DENIED: "not authorized",
    S_BAD_ARGS: "bad arguments",
    S_TOO_BIG: "answer too large to send",
    S_FAILED: "the verb failed",
}


class LinkError(Exception):
    """Anything that means the exchange did not complete."""


class MajorMismatch(LinkError):
    """The far end does not speak our major. Deliberately fatal."""


# --------------------------------------------------------------- transports

class Loopback:
    """Wires this client to a device object in the same process, for tests.

    Not a mock of the protocol - the device on the other side encodes and
    decodes real frames. Only the wire is simulated.
    """

    def __init__(self, device):
        self.device = device
        self._inbox = bytearray()

    def write(self, data):
        self._inbox += self.device.exchange(bytes(data))

    def read(self, limit=4096, timeout=1.0):
        del timeout
        out = bytes(self._inbox[:limit])
        del self._inbox[:len(out)]
        return out


class AdbDevice:
    """Reaches the byte pipe over the debug bridge.

    NOT YET EXERCISED AGAINST FIRMWARE. Nothing is loaded on the coprocessor
    that answers these frames, so this path has been written and not proved.
    It is marked here rather than presented as working.
    """

    def __init__(self, adb, serial=None, password=None):
        self.base = [adb] + (["-s", serial] if serial else [])
        self.password = password or os.environ.get("X8_PASSWORD")

    def _shell(self, cmd, stdin_bytes=None):
        import subprocess
        return subprocess.run(self.base + ["shell", cmd],
                              input=stdin_bytes,
                              capture_output=True, check=False)

    def write(self, data):
        """Hand one frame to the byte pipe, elevating to reach the node.

        THE PASSWORD GOES ON STDIN, NEVER INTO THE COMMAND STRING.

        It used to be interpolated - `"echo %s | sudo -S" % self.password` -
        which was four defects in one line:

          - it put the secret in two process tables, the bridge's argv here
            and the remote shell's argv on the board, readable by any local
            user for the duration and captured by shell history;
          - it was unquoted, so a password containing a space, a semicolon,
            a pipe, a dollar or a quote either broke the command or injected
            a second one INTO A ROOT SHELL, which an ordinary strong
            password is entirely likely to do;
          - a None password became the literal string "None", so a missing
            credential failed as a permission problem instead of as a
            missing credential;
          - and the result was discarded, so every one of the above was
            silent.

        `sudo -S` reads the password from ITS stdin, so handing it to the
        bridge's stdin keeps it out of both argv lists. The frame bytes
        cannot share that channel, so they travel as hex inside the command
        where they are harmless - hex has no shell metacharacters by
        construction.
        """
        import binascii
        if not self.password:
            raise LinkError(
                "no password for the elevation this path needs.\n"
                "  Pass --password, or set X8_PASSWORD. Note that both are\n"
                "  readable by other local users; see the module docstring.")
        hexed = binascii.hexlify(bytes(data)).decode()
        cmd = "echo %s | xxd -r -p | sudo -S tee %s >/dev/null" % (hexed, DEVICE)
        res = self._shell(cmd, stdin_bytes=(self.password + "\n").encode())
        if res.returncode != 0:
            err = (res.stderr or b"").decode("utf-8", "replace").strip()
            raise LinkError(
                "writing a frame to %s on the board failed (exit %d).\n  %s"
                % (DEVICE, res.returncode, err or "no error output"))

    def read(self, limit=4096, timeout=1.0):
        del limit, timeout
        raise LinkError(
            "reading the byte pipe over the debug bridge is not implemented.\n"
            "  The node blocks until a frame arrives and the bridge gives no\n"
            "  persistent session, so a relay on the board is the right shape\n"
            "  for this. Not written yet, and not pretended to be.")


# ------------------------------------------------------------------- client

class Client:
    def __init__(self, transport, timeout=2.0):
        self.transport = transport
        self.timeout = timeout
        self.decoder = lf.Decoder(known_types={T_REPLY})
        self._seq = 0
        self.report = None

    def _next_seq(self):
        self._seq = (self._seq + 1) & 0xFF
        return self._seq

    def request(self, verb, args=b""):
        """Send one verb and return (status, data).

        THE SEQUENCE BYTE IS MATCHED, NOT ASSUMED. A reply carrying someone
        else's sequence is a reply to a question we did not ask, and treating
        it as ours is how a stale answer gets believed.
        """
        seq = self._next_seq()
        frame = lf.encode(T_REQUEST, bytes([verb, seq]) + bytes(args))
        self.transport.write(frame)

        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            chunk = self.transport.read(timeout=0.2)
            if not chunk:
                continue
            for ftype, payload in self.decoder.feed(chunk):
                if ftype != T_REPLY or len(payload) < 3:
                    continue
                r_verb, r_seq, status = payload[0], payload[1], payload[2]
                if r_verb != verb or r_seq != seq:
                    # Not ours. Counted by the caller if it cares; never
                    # mistaken for the answer.
                    continue
                return status, bytes(payload[3:])
        raise LinkError("no reply to verb 0x%02X within %.1fs (crc_errors=%d, "
                        "resyncs=%d)"
                        % (verb, self.timeout, self.decoder.stats.crc_errors,
                           self.decoder.stats.resyncs))

    def whoami(self, requested_major=None):
        """Ask who is there, parse the answer, and decide whether to continue.

        Returns the parsed report. Raises MajorMismatch when the far end
        answered with the conformant refusal - the preamble alone - because
        that is the device saying it cannot speak what we asked for.
        """
        args = b"" if requested_major is None else bytes([requested_major])
        status, data = self.request(V_WHOAMI, args)
        if status != S_OK:
            raise LinkError("whoami refused: %s"
                            % STATUS_NAMES.get(status, "status 0x%02X" % status))

        # The vendored reader RAISES on a malformed report rather than
        # returning a status, and carries the partial report alongside the
        # reason. Pass the reason through: "did not parse" alone sends the
        # next person to read the parser.
        try:
            report = whoami_parse.parse(data)
        except whoami_parse.WhoamiError as exc:
            reason = exc.args[0] if exc.args else "malformed"
            raise LinkError("the report did not parse: %s" % reason)
        self.report = report

        # The refusal is a successful exchange carrying a refusal, not a
        # transport failure. The distinction matters: the preamble it did send
        # is exactly what tells us what to ask for instead.
        if report.refusal:
            raise MajorMismatch(
                "the far end speaks major(s) %s and refused major %s.\n"
                "  Its preamble is the answer: ask for one it speaks, or\n"
                "  reflash it. Not proceeding on a guess."
                % (report.speaks or [report.major],
                   requested_major if requested_major is not None else "(ours)"))

        return report

    def fields(self):
        """The report as a dict, for convenience. Order is kept in .fields."""
        if self.report is None:
            return {}
        return dict(self.report.fields)


# ----------------------------------------------------------------- selftest

def selftest():
    """Checks what can be checked without a board: the constants agree with
    the firmware header they mirror."""
    failures = []
    header = REPO / "shared" / "linkverb.h"
    if not header.is_file():
        failures.append("shared/linkverb.h is missing, so the constants in "
                        "this file were not checked against anything")
    else:
        text = header.read_text(encoding="utf-8")
        for name, value in (("LINKV_T_REQUEST", T_REQUEST),
                            ("LINKV_T_REPLY", T_REPLY),
                            ("LINKV_V_WHOAMI", V_WHOAMI),
                            ("LINKV_S_DENIED", S_DENIED),
                            ("LINKV_S_UNKNOWN", S_UNKNOWN),
                            ("LINKV_S_TOO_BIG", S_TOO_BIG)):
            want = "#define %s " % name
            found = None
            for line in text.splitlines():
                if line.startswith(want):
                    tok = line[len(want):].strip().split()[0]
                    found = int(tok.rstrip("u"), 16 if tok.lower().startswith("0x") else 10)
                    break
            if found is None:
                failures.append("%s not found in shared/linkverb.h" % name)
            elif found != value:
                failures.append("%s is 0x%02X in the header but 0x%02X here"
                                % (name, found, value))

    for f in failures:
        print("selftest FAIL: %s" % f, file=sys.stderr)
    if failures:
        return 1
    print("selftest: ok - constants agree with shared/linkverb.h")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description="Talk to the coprocessor.")
    ap.add_argument("verb", nargs="?", default="whoami", choices=["whoami"])
    ap.add_argument("--host", help="reach the board over secure shell")
    ap.add_argument("--adb", action="store_true", help="reach it over the bridge")
    ap.add_argument("--major", type=int, help="ask for a specific major")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()

    if not (args.host or args.adb):
        print("name a transport: --host <address> or --adb", file=sys.stderr)
        return 2

    print("NOT YET POSSIBLE AGAINST HARDWARE.\n"
          "  Nothing is loaded on the coprocessor that answers these frames,\n"
          "  so there is no far end to ask. The client and its protocol are\n"
          "  tested against the firmware's own captured output by\n"
          "  tools/test_x8link.py; this path waits on Stage 2 firmware.\n"
          "  Saying so beats timing out and blaming the link.", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
