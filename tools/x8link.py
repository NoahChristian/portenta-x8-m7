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
# The coprocessor's own counters. `wire` is the one that answers whether a
# transfer overstepped its length or clocked a stale buffer again, neither of
# which this end can see: the driver counts what it asked for, not what
# happened. Added 2026-12-01, after those numbers had to be read through a
# throwaway script to settle exactly that question.
V_STATS = 0x11
V_WIRE = 0x12

# Command the exchange length. The argument is decimal text, matching the text
# every other verb here replies in.
#
# THIS IS THE ONE VERB THAT CAN TAKE THE LINK DOWN. The coprocessor arms the
# new length and this end keeps clocking the old one until the module
# parameter is written too, so the two are mismatched in between and a few
# exchanges fail. If the parameter write does not follow, both ends fall back
# to 256 on their own - which recovers the link, at a length neither asked
# for. See "Changing the exchange length" in docs/README.md.
V_EXCH = 0x13
# The coprocessor's own policy for the frame check field: 0 mandatory, 1
# optional, 2 ignored. Unlike `exch` this cannot take the link down - the
# field is written on every frame either end sends whatever the policy is, so
# the two ends' policies are independent and all nine combinations carry
# data. What it changes is only whether the far end checks what arrives.
V_CRCPOL = 0x14
# Hold the back-pressure line asserted for a commanded number of
# milliseconds. It exists so the controller's half of the flow-control
# mechanism can be observed firing: in normal running the line is asserted
# for microseconds between an exchange completing and the coprocessor's
# thread collecting it, so the controller never finds it asserted and its
# wait counter stays at zero. A controller with the pin misrouted or the
# wait optimized out reports that same zero, so reading it as "the line is
# honored and never needed" is a conclusion the counter does not support.
V_FLOWHOLD = 0x15
# What this end of the transport says about itself, and what it has been told
# about the other end: the restart epoch, the measured service rate, the check
# policy and the exchange length, plus the prepared status package line by
# line. Takes no argument and changes nothing.
#
# IT IS NOT THE ONLY WAY TO READ THE PACKAGE, AND THE OTHER WAY SEES LESS.
# The driver publishes what it received in `proto_status`, which is the
# coprocessor's view of itself as it crossed the wire. This verb reads the
# same fields at the source, and it also reports what the coprocessor holds
# about the driver - so a disagreement between the two ends shows up here and
# cannot show up there.
V_PROTO = 0x16
# Arm the coprocessor's return-path generator: so many payload bytes per
# exchange, on the byte pipe, as a continuous counting pattern, until told 0.
#
# IT IS THE ONLY WAY TO FILL THE RETURN DIRECTION. One exchange carries both
# directions at once, and everything the coprocessor sends unprompted is a few
# dozen bytes, so every throughput figure this project has taken loaded one
# direction and left the other nearly empty. A link that is wire-limited and
# one limited by a consumer look identical until both directions carry
# payload.
#
# THE PATTERN IS A COUNTER so that what arrives can be CHECKED rather than
# merely counted: a step of one that never restarts proves the bytes arrived
# once, in order, and without repetition. A duplicate reads as a step
# backwards and a lost exchange as a jump forwards.
V_TXFILL = 0x17
# The arming's cost in core cycles and in load-store stall cycles, which is
# the instrument for the transmit underruns at 512 bytes and a 32 MHz core.
#
# ITS OWN VERB BECAUSE `wire` IS FULL. That reply is built in one frame and
# refused whole when it does not fit, and it measures 883 bytes of a
# 1016-byte cap - six more lines whose counters grow digits would spend most
# of the margin, which has already presented once as a dead link.
#
# READ IT AS DELTAS either side of one length's traffic. The figures are
# lifetime totals and mix every length the link has carried, and the length is
# the axis the defect lives on. Figures from two different IMAGES may not be
# compared at all: the instrument perturbs the layout it measures, and layout
# is the variable under suspicion.
V_DWT = 0x18
# Command the core clock, and report what the part is actually running at.
#
# THE ARGUMENT IS MEGAHERTZ, and the firmware converts to hertz at the one
# call that needs it. Written here as the unit a person types, because that is
# what `verb_exch` got wrong in the other direction - this verb's neighbor
# took a byte count into a call counting words and was found on hardware.
#
# WITH NO LENGTH ARGUMENT IT CHANGES NOTHING and reports. Use that form when
# recording the conditions of a measurement, so reading the rate cannot
# perturb it.
#
# `clk_hz` IS THE PROVENANCE OF EVERY OTHER FIGURE once one image serves every
# rung. The rung a row belongs to stops being a property of the build, so this
# is where it comes from instead - and `tools/rungs.py` already checks the
# clock an image reports against the clock it asked for.
V_CLK = 0x19

# The bridged peripherals' counters, since 0.2.0, in sections because all of
# them are over two kilobytes and a reply is one frame: 0 queues, 1 analog
# inputs and pulse outputs, 2 CAN, 3 serial port, clock and pin expander,
# 4 the Cortex-M4 channel, 5 the watchdog (since the reply tag; older
# firmware refuses 5). See m7/src/periph.h and m7/src/wdog.h.
V_PERIPH = 0x1A
PERIPH_SECTIONS = 6

# ADC1 and ADC2 together, streamed on the byte pipe: `start <code>`, `stop`,
# or nothing for the counters. Driven by tools/adcdual.py; from here only the
# bare, read-only form is sent. See m7/src/adcdual.c.
V_ADCDUAL = 0x1B
# Test hook: 0 stops the bus thread, 1 the peripheral thread, so the
# watchdog must reset the coprocessor. See docs/notes/m7/wdog.md.
V_WDHANG = 0x1C

# The Cortex-M4's verbs, passed across by the M7: shared/m4route.h.
V_M4_WHOAMI = 0x80
V_M4_STATS = 0x91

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


class RelayOverSsh:
    """One request/response cycle per exchange, through the board-side relay.

    IMPLEMENTED 2026-11-28, because `--host` had been declared on the command
    line since this file was written and `main` refused every use of it. A
    declared option that cannot be used sends its reader looking for a
    configuration mistake they will not find, and the health gate in
    tools/m7load.py needs this transport: a gate that can never open the link
    refuses every image regardless of the image, which reads as a careful
    loader and is a broken one.

    WHY A RELAY RATHER THAN A DIRECT READ. `/dev/x8h7_ui` is root-owned and a
    read blocks until a frame arrives, so a host would have to hold the node
    open across a write and a read. tools/board/x8relay_board.py exists for
    exactly that - it writes one frame, waits, and prints what came back - and
    the refusal in the bridge transport above names a board-side relay as the
    right shape. This drives that relay.

    THE RELAY IS PUSHED EVERY TIME. It is about three kilobytes, and a stale
    copy on the board answering with an older protocol would be a result
    nobody could place.

    ONE COPY PER SESSION, named for it, since 2026-12-08. The path was fixed
    and `close` removes it, so a second session that closed - a counter read
    while a gate ran - deleted the file the first had already pushed and
    marked as pushed. The first then failed with "can't open file" at its
    next length, and `linklen` recorded a working length as a failed one.
    """

    RELAY_DIR = "/tmp"

    def __init__(self, host, password=None, timeout=3.0):
        self.RELAY_REMOTE = "%s/x8relay_board.%d.%s.py" % (
            self.RELAY_DIR, os.getpid(), os.urandom(4).hex())
        self.host = host
        self.password = password or os.environ.get("X8_PASSWORD")
        self.timeout = timeout
        self._pending = None
        self._pushed = False
        if not self.password:
            raise LinkError(
                "no password for the elevation the byte pipe needs.\n"
                "  Set X8_PASSWORD. The node is root-owned, so an\n"
                "  unprivileged open fails with a permission error that\n"
                "  reads like a missing device.")
        import paramiko
        import sshtrust
        client = paramiko.SSHClient()
        sshtrust.configure(client, paramiko)
        try:
            client.connect(host, username="fio", password=self.password,
                           timeout=30, allow_agent=False, look_for_keys=False)
        except paramiko.BadHostKeyException as exc:
            raise LinkError("%s\n%s" % (exc, sshtrust.changed_key_help(host)))
        self.ssh = client

    def _push_relay(self):
        if self._pushed:
            return
        local = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                             "board", "x8relay_board.py")
        sftp = self.ssh.open_sftp()
        sftp.put(local, self.RELAY_REMOTE)
        sftp.close()
        self._pushed = True

    def write(self, data):
        """Hold the frame. The relay needs the write and the read together."""
        self._pending = bytes(data)

    def read(self, limit=4096, timeout=1.0):
        del limit
        if self._pending is None:
            return b""
        frame, self._pending = self._pending, None
        self._push_relay()
        # The frame travels as hexadecimal inside the command, which has no
        # shell metacharacters by construction; the password goes on stdin,
        # never into argv, for the reasons the bridge transport records.
        cmd = ("sudo -S python3 %s %s %.1f"
               % (self.RELAY_REMOTE, frame.hex(), max(timeout, self.timeout)))
        stdin, stdout, stderr = self.ssh.exec_command(cmd, timeout=60)
        stdin.write(self.password + "\n")
        stdin.flush()
        try:
            out = stdout.read().decode("utf-8", "replace").strip()
            rc = stdout.channel.recv_exit_status()
        except (TimeoutError, OSError) as exc:
            # THE NODE BLOCKED, and this is named rather than allowed to
            # surface as a socket error from the transport library. Measured
            # 2026-11-28: an open or write on this device does not return
            # while no firmware is answering the bus, so the relay never
            # reaches its own timeout and the channel expires first. A
            # paramiko traceback here would send the next reader to look for
            # a network fault.
            try:
                stdout.channel.close()
            except Exception:                              # noqa: BLE001
                pass
            raise LinkError(
                "the relay did not return within 60s: %s.\n"
                "  %s on the board blocks while nothing answers the bus, so\n"
                "  this is the link being silent rather than the host or the\n"
                "  network failing." % (exc.__class__.__name__, DEVICE))
        if rc == 3:
            # Nothing came back. Returning empty lets Client.request time out
            # and report its own counters, which say more than this layer can.
            return b""
        if rc != 0:
            err = stderr.read().decode("utf-8", "replace").strip()
            raise LinkError("the relay failed on the board (exit %d).\n  %s"
                            % (rc, err or out or "no output"))
        hexed = out.splitlines()[-1] if out else ""
        try:
            return bytes.fromhex(hexed)
        except ValueError:
            raise LinkError("the relay printed something that is not hex: %r"
                            % hexed[:120])

    def close(self):
        try:
            self.ssh.exec_command("rm -f %s" % self.RELAY_REMOTE, timeout=20)
        finally:
            self.ssh.close()


# ------------------------------------------------------------------- client

class Client:
    def __init__(self, transport, timeout=2.0, crc_policy=None):
        self.transport = transport
        self.timeout = timeout
        # MANDATORY unless told otherwise. This end's policy governs only
        # what it does about replies it receives; the field is written on
        # every request it sends regardless, so it cannot make the far end
        # reject anything.
        self.decoder = lf.Decoder(known_types={T_REPLY},
                                  crc_policy=crc_policy)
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
    ap.add_argument("verb", nargs="?", default="whoami",
                    choices=["whoami", "stats", "wire", "exch", "crcpol",
                             "flowhold", "proto", "txfill", "dwt", "clk",
                             "periph", "m4whoami", "m4stats", "adcdual",
                             "wdhang"])
    ap.add_argument("length", nargs="?", type=int,
                    help="for exch: bytes per exchange, a multiple of 128 "
                         "from 256 to 65536. The host's own module parameter "
                         "must be written to match, immediately after. "
                         "For crcpol: 0 mandatory, 1 optional, 2 ignored - "
                         "the policy the COPROCESSOR applies to frames it "
                         "receives. This end's own policy is --crc-policy "
                         "and the two are independent. "
                         "For clk: the core clock in MEGAHERTZ, and OMIT IT "
                         "to report without changing anything - use the bare "
                         "form when recording the conditions of a "
                         "measurement, so reading the rate cannot move it")
    ap.add_argument("--hold", type=int, metavar="SECONDS",
                    help="for clk: apply the rate as a TRIAL and return to "
                         "the booted rate after this many seconds unless "
                         "--keep arrives first, 1 to 300. Use it for any "
                         "rung whose link behavior is unknown: the command "
                         "that would bring the part back is carried by the "
                         "link the change might kill, so without a deadline "
                         "a dead rung costs a debug-port reset to leave")
    ap.add_argument("--keep", action="store_true",
                    help="for clk: hold the rate the running trial reached "
                         "and cancel its return. Reports nothing_to_keep if "
                         "no trial was pending, which is not an error")
    ap.add_argument("--crc-policy", choices=["mandatory", "optional",
                                             "ignored"],
                    default="mandatory",
                    help="what THIS end does about the frame check field on "
                         "what it receives. Independent of the "
                         "coprocessor's, because the field is always written "
                         "when sending, so every combination interoperates")
    ap.add_argument("--host", help="reach the board over secure shell")
    ap.add_argument("--adb", action="store_true", help="reach it over the bridge")
    ap.add_argument("--major", type=int, help="ask for a specific major")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()

    # Checked BEFORE a transport is opened, so a mistyped length costs no
    # connection and no exchanges. The coprocessor refuses it too and counts
    # the refusal; this is only the earlier and cheaper of the two.
    # A MULTIPLE OF 128 FROM 256 TO 65536 SINCE 2026-12-04, where this said
    # a multiple of four from 256 to 65532. Both halves changed:
    #
    #   the ceiling  the check field moved inside the transferred length, so
    #                the length no longer has to leave room outside itself and
    #                65536 is reachable. This refused it HERE, before any
    #                transport opened, so the top of the ladder could not be
    #                asked for at all.
    #   the step     a word is four bytes and the controller's largest burst
    #                is 32 of them, so a length that is not a multiple of 128
    #                gets a smaller burst. The coprocessor's own validator
    #                requires the same thing, so a length this accepted and
    #                it refused would cost a round trip to learn.
    EXCH_MIN = 256
    EXCH_MAX = 65536
    EXCH_STEP = 128
    if args.verb == "exch":
        rule = ("a multiple of %d from %d to %d"
                % (EXCH_STEP, EXCH_MIN, EXCH_MAX))
        if args.length is None:
            print("exch needs a length: " + rule, file=sys.stderr)
            return 2
        if (args.length < EXCH_MIN or args.length > EXCH_MAX
                or args.length % EXCH_STEP != 0):
            print("refusing %d: the length must be %s"
                  % (args.length, rule), file=sys.stderr)
            return 2

    if not (args.host or args.adb):
        print("name a transport: --host <address> or --adb", file=sys.stderr)
        return 2

    if args.adb:
        print("THE BRIDGE PATH CANNOT READ. Its transport refuses rather than\n"
              "  pretending: the byte pipe blocks on read and the bridge gives\n"
              "  no persistent session. Use --host, which drives the\n"
              "  board-side relay.", file=sys.stderr)
        return 2

    # The attempt is made rather than pre-refused. It used to print "NOT YET
    # POSSIBLE AGAINST HARDWARE" and stop, which was true while no transport
    # existed and became a false statement the moment one did - and a tool
    # that refuses by hard-coded verdict cannot ever report that the far end
    # started answering.
    try:
        transport = RelayOverSsh(args.host)
    except LinkError as exc:
        print("could not reach the board: %s" % exc, file=sys.stderr)
        return 2
    policy = {"mandatory": lf.CRC_MANDATORY, "optional": lf.CRC_OPTIONAL,
              "ignored": lf.CRC_IGNORED}[args.crc_policy]
    client = Client(transport, crc_policy=policy)
    if policy != lf.CRC_MANDATORY:
        # Said out loud, because a relaxed policy on this end makes a clean
        # run mean less than it looks: under `ignored` nothing was checked,
        # and a reader of the output would otherwise assume it was.
        print("this end's frame check field policy: %s"
              % lf.CRC_POLICY_NAMES[policy], file=sys.stderr)

    # The counter verbs emit text, so they are printed as they come rather
    # than parsed. Parsing them here would put a second definition of their
    # field names on this side, and the firmware already owns that list.
    if args.verb in ("stats", "wire", "exch", "crcpol", "flowhold", "proto",
                     "txfill", "dwt", "clk", "periph", "m4whoami", "m4stats",
                     "adcdual", "wdhang"):
        verb = {"stats": V_STATS, "wire": V_WIRE, "exch": V_EXCH,
                "crcpol": V_CRCPOL, "flowhold": V_FLOWHOLD,
                "proto": V_PROTO, "txfill": V_TXFILL,
                "dwt": V_DWT, "clk": V_CLK, "periph": V_PERIPH,
                "m4whoami": V_M4_WHOAMI, "m4stats": V_M4_STATS,
                "adcdual": V_ADCDUAL, "wdhang": V_WDHANG}[args.verb]
        payload = b""

        # `periph` takes its section as ONE BYTE, not text: the firmware
        # reads args[0] as a number. Omitted, it asks for section 0.
        if args.verb == "periph" and args.length is not None:
            if not 0 <= args.length < PERIPH_SECTIONS:
                print("periph sections are 0 to %d" % (PERIPH_SECTIONS - 1),
                      file=sys.stderr)
                return 2
            payload = bytes([args.length])

        if args.verb in ("exch", "crcpol", "flowhold", "txfill", "wdhang"):
            payload = str(args.length).encode("ascii")

        # `clk` IS THE ONE VERB WHOSE ARGUMENT IS OPTIONAL, and the empty
        # payload is what makes the bare form read-only rather than a
        # commanded change to whatever `args.length` happened to be. Sending
        # "None" would reach the firmware as an unparsable rate; sending 0
        # would reach it as a rate, and the planner would refuse it, which
        # looks the same from here as a part that cannot do it.
        if args.verb == "clk" and args.length is not None:
            payload = str(args.length).encode("ascii")
            # A SECOND NUMBER ARMS THE RETURN, and it is sent only when asked
            # for, so the bare two-argument form keeps meaning "change it and
            # leave it changed".
            if args.hold is not None:
                payload += b" " + str(args.hold).encode("ascii")

        # `clk keep` IS WHY THIS IS A SEPARATE FLAG RATHER THAN A VALUE OF
        # `length`. The argument is parsed as an int, so the word cannot be
        # passed through it, and overloading a sentinel number would make a
        # typo in a rate into a canceled deadline.
        if args.verb == "clk" and args.keep:
            payload = b"keep"

        try:
            status, data = client.request(verb, payload)
        except LinkError as exc:
            print("no answer from the coprocessor: %s" % exc, file=sys.stderr)
            return 1
        finally:
            transport.close()
        if status != 0:
            print("the coprocessor refused the verb, status %d" % status,
                  file=sys.stderr)
            return 1
        sys.stdout.write(data.decode("utf-8", "replace"))

        if args.verb == "exch":
            # Said on every success, because the half that is easy to forget
            # is the half that leaves the link mismatched.
            print("\nNOW WRITE THE HOST TO MATCH, immediately:\n"
                  "  echo %d | sudo tee "
                  "/sys/module/x8h7_drv/parameters/exchange_bytes"
                  % args.length)
        return 0

    try:
        report = client.whoami(requested_major=args.major)
    except MajorMismatch as exc:
        print("REFUSED: %s" % exc, file=sys.stderr)
        return 1
    except LinkError as exc:
        print("no answer from the coprocessor: %s" % exc, file=sys.stderr)
        # CORRECTED 2026-12-01. This used to name a cause that has since been
        # fixed: that the kernel's driver did one 256-byte transfer while
        # every vendor firmware did two, so no vendor firmware could answer.
        # Both sides now run at 1024 with our own firmware resident and the
        # link answers, so printing that would send a reader to repair
        # something that is already right.
        print("\n  WHAT TO CHECK, in the order that costs least:\n"
              "    /sys/kernel/x8h7_firmware/version  - our firmware answers\n"
              "      `portenta-x8-m7`; a vendor version means ours is gone\n"
              "    /sys/module/x8h7_drv/parameters/crc_errors - a count equal\n"
              "      to crc_checked is the two sides disagreeing about the\n"
              "      check field rather than a dead link\n"
              "    `x8h7-resync` - the coprocessor keeps its state across a\n"
              "      reboot of this processor, so a link left out of step\n"
              "      stays that way until its reset line is pulsed",
              file=sys.stderr)
        return 1
    finally:
        transport.close()
    for name, value in report.fields:
        print("%-11s%s" % (name, value))
    return 0


if __name__ == "__main__":
    sys.exit(main())
