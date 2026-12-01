#!/usr/bin/env python3
"""Fill in the exchange length by link clock table, with check results.

SPDX-License-Identifier: MIT

    python tools/linktable.py --host H
    python tools/linktable.py --host H --sizes 256,1024 --clocks 25000000
    python tools/linktable.py --selftest

WHAT THIS ANSWERS. Until 2026-12-01 the exchange length was compiled into two
images, so every throughput figure in docs/MEASURED.md was taken at one
length and the size axis could not be swept at all. It is now a verb on the
coprocessor and a module parameter on the host, so both axes move without a
flash. This walks them and reports a rate with a check-error count beside it.

THE ERROR COUNT IS NOT A FOOTNOTE. A clock the link cannot carry produces the
highest rate in the table with every byte corrupt - measured on 2026-12-01 at
50 MHz, where 503 exchanges were checked and 503 refused while the engine rate
read as the best figure of the run. A throughput number without an error count
beside it is not a measurement of a link running faster than its vendor
configured it.

WHO CHANGES WHAT, AND WHY IT IS SPLIT THAT WAY. The length has to be armed
identically on both ends and cannot be handshaked, so it is commanded here:
the coprocessor over the byte pipe, then this end's module parameter, both
inside one session so the window where they disagree is under a second. The
clock needs no agreement, so the board-side script sweeps it. A bad clock
takes the byte pipe away, which is exactly why the length is never changed
while one is in effect.

ORDER MATTERS IN BOTH AXES. Sizes ascend because establishing a larger length
from a working smaller one is the ordinary path. Clocks ascend within a size
because a failing clock drives both ends to the 256-byte fallback, and after
that the group is over - the board-side script notices and says so, and this
side re-establishes the length before the next group.
"""

import argparse
import os
import pathlib
import sys
import time

HERE = pathlib.Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

BOARD_SCRIPT = HERE / "linktable_board.py"
REMOTE = "/tmp/x8h7-linktable.py"
PARAM = "/sys/module/x8h7_drv/parameters"

# Powers of two from the fallback to the ceiling. 65532 rather than 65536
# because a length is a whole number of four-byte words, and rather than
# 65535 because that is not one.
SIZES = [256, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65532]

# The controller divides a 50 MHz root by an integer, so only 50/n exists and
# there is nothing at all between 25 and 50. Each request is a little above
# the target it means, because the controller rounds a request down and
# asking for exactly 16666666 can land on 12.5.
CLOCKS = [6300000, 8400000, 10000000, 12500000, 16700000, 25000000, 50000000]

# What each request should resolve to, for the heading only. The rate that
# actually ran comes out of the fit at the bottom.
NOMINAL = {6300000: "6.25", 8400000: "8.33", 10000000: "10.0",
           12500000: "12.5", 16700000: "16.67", 25000000: "25.0",
           50000000: "50.0"}

SAFE_HZ = 25000000
BOOT_DEFAULT = 1024
FALLBACK = 256


def parse_row(line):
    """One ROW line from the board into a dictionary, or None."""
    if not line.startswith("ROW "):
        return None
    parts = line.split()
    if len(parts) < 4:
        return None
    row = {"size": int(parts[1]), "hz": int(parts[2])}
    if parts[3] == "aborted":
        row["aborted"] = " ".join(parts[4:]) or "unstated"
        return row
    for field in parts[3:]:
        if "=" not in field:
            continue
        key, value = field.split("=", 1)
        try:
            row[key] = float(value) if "." in value else int(value)
        except ValueError:
            row[key] = value
    return row


def derive(row):
    """Add the figures worth reading from the raw deltas.

    Computed here rather than on the board so the board-side script stays a
    reporter of what it saw: every number below is a function of fields that
    were measured, and the arithmetic can be rechecked against the raw line.
    """
    if "aborted" in row or not row.get("transfers"):
        return row
    wall = row["wall_s"]
    row["us_per_xfer"] = wall / row["transfers"] * 1e6 if wall else 0.0
    row["wire_mbs"] = row["wire_bytes"] / wall / 1e6 if wall else 0.0
    row["payload_mbs"] = row["payload_bytes"] / wall / 1e6 if wall else 0.0
    row["bytes_per_xfer"] = row["wire_bytes"] / row["transfers"]
    if row.get("trx_n"):
        row["trx_us"] = row["trx_ns"] / row["trx_n"] / 1000.0
    else:
        row["trx_us"] = 0.0
    chk = row.get("crc_checked", 0)
    row["err_rate"] = (row.get("crc_errors", 0) / chk) if chk else None
    return row


def fit(points):
    """Least squares of microseconds per transfer against bytes per transfer.

    The slope is one over the bit rate and the intercept is the cost charged
    whatever the size. Two points are enough for a line and say nothing about
    whether it is one, so the count is reported with it.
    """
    n = len(points)
    if n < 3:
        return None
    sx = sum(p[0] for p in points)
    sy = sum(p[1] for p in points)
    sxx = sum(p[0] * p[0] for p in points)
    sxy = sum(p[0] * p[1] for p in points)
    denom = n * sxx - sx * sx
    if denom == 0:
        return None
    slope = (n * sxy - sx * sy) / denom
    intercept = (sy - slope * sx) / n
    if slope <= 0:
        return None
    # us per byte -> bytes per second -> bits per second
    return {"n": n, "mbits": 8.0 / slope, "fixed_us": intercept,
            "slope_us_per_byte": slope}


def selftest():
    """Check the parsing and the arithmetic without a board.

    A table generator that has never been run against known input is a tool
    whose first output is also its first test.
    """
    bad = 0
    line = ("ROW 1024 25000000 writes=100 transfers=200 wall_s=0.200000 "
            "wire_bytes=205200 payload_bytes=102000 trx_n=200 "
            "trx_ns=180000000 crc_checked=200 crc_errors=0 reverts=0 "
            "ctl_errors=0 ctl_timeouts=0 size_after=1024")
    row = derive(parse_row(line))
    checks = [
        ("size", row["size"] == 1024),
        ("clock", row["hz"] == 25000000),
        ("bytes per transfer", abs(row["bytes_per_xfer"] - 1026.0) < 1e-9),
        ("microseconds per transfer", abs(row["us_per_xfer"] - 1000.0) < 1e-6),
        ("wire rate", abs(row["wire_mbs"] - 1.026) < 1e-9),
        ("payload rate", abs(row["payload_mbs"] - 0.51) < 1e-9),
        ("driver transfer time", abs(row["trx_us"] - 900.0) < 1e-6),
        ("error rate", row["err_rate"] == 0.0),
    ]
    aborted = parse_row("ROW 65532 50000000 aborted no_transfers")
    checks.append(("an aborted point parses",
                   aborted.get("aborted") == "no_transfers"))
    checks.append(("a comment is not a row", parse_row("# size 256") is None))

    # A line with a known slope: 1 microsecond per byte plus 50 fixed.
    pts = [(256.0, 306.0), (1024.0, 1074.0), (4096.0, 4146.0)]
    f = fit(pts)
    checks.append(("the fit finds the fixed cost",
                   f is not None and abs(f["fixed_us"] - 50.0) < 1e-6))
    checks.append(("the fit finds the rate",
                   f is not None and abs(f["mbits"] - 8.0) < 1e-6))
    checks.append(("two points do not make a fit", fit(pts[:2]) is None))

    for name, ok in checks:
        if not ok:
            print("  FAILED: %s" % name)
            bad += 1
    print("selftest: %d of %d checks passed" % (len(checks) - bad,
                                                len(checks)))
    return 1 if bad else 0


def sudo(board, cmd, timeout=600):
    out, rc = board.sudo(cmd, timeout=timeout)
    return out, rc


def settle(board, client, x8link, tries=4):
    """Get the link answering again, from whatever the last point left.

    WHY THIS HAS TO RUN BEFORE EVERY COMMAND. A clock the link cannot carry
    leaves the two ends mismatched: the coprocessor reaches the 256-byte
    fallback after eight failed checks, and this end is still on the group's
    length until its own run of eight completes. In between, nothing can be
    commanded, because commanding needs the byte pipe.

    256 is the one length that needs no agreement - both builds have always
    known it - so this writes it here, generates a little traffic, and asks
    again. Found necessary on 2026-12-01, when the sweep reached the 50 MHz
    column at 512 bytes and then threw on the next group's first command.
    """
    for attempt in range(tries):
        try:
            client.request(x8link.V_WHOAMI, b"")
            return None
        except Exception:                                   # noqa: BLE001
            pass
        sudo(board, "sh -c 'echo %d > %s/exchange_bytes'" % (FALLBACK, PARAM),
             timeout=60)
        # Traffic at the fallback, so both ends get exchanges to agree on.
        sudo(board, "sh -c 'for i in 1 2 3 4 5 6 7 8 9 10; do "
                    "timeout 2 cat /sys/kernel/x8h7_firmware/version "
                    ">/dev/null 2>&1 || true; done'", timeout=90)
        time.sleep(0.5 * (attempt + 1))
    try:
        client.request(x8link.V_WHOAMI, b"")
        return None
    except Exception as exc:                                # noqa: BLE001
        return ("the link did not answer after %d attempts at the %d-byte "
                "fallback: %s" % (tries, FALLBACK, exc))


def establish(board, client, x8link, size, verbose=True):
    """Put both ends at `size`, coprocessor first, and prove they agree.

    Returns None when it worked, or a sentence saying what stopped it. The
    reply to the verb is not the proof: it says the coprocessor will arm the
    length, and it cannot say this end is clocking the same one. Both are
    read back.
    """
    why = settle(board, client, x8link)
    if why is not None:
        return why
    try:
        status, rep = client.request(x8link.V_EXCH, str(size).encode("ascii"))
    except Exception as exc:                                # noqa: BLE001
        return "the command for %d got no reply: %s" % (size, exc)
    if status != 0:
        return ("the coprocessor refused %d (status 0x%02X), so nothing was "
                "written on this end" % (size, status))
    out, rc = sudo(board, "sh -c 'echo %d > %s/exchange_bytes && echo ok'"
                   % (size, PARAM), timeout=60)
    if "ok" not in out:
        return "the module parameter write failed: %s" % (out.strip()[:120],)

    # Give the link a few exchanges at the new length before believing it.
    for _ in range(3):
        try:
            client.request(x8link.V_WHOAMI, b"")
        except Exception:                                   # noqa: BLE001
            pass

    host, _ = sudo(board, "cat %s/exchange_bytes" % PARAM, timeout=60)
    try:
        host_at = int(host.strip().splitlines()[-1])
    except (ValueError, IndexError):
        return "could not read this end's length back: %r" % host[:80]
    if host_at != size:
        return "this end reads %d after being set to %d" % (host_at, size)

    try:
        status, rep = client.request(x8link.V_WIRE, b"")
    except Exception as exc:                                # noqa: BLE001
        return "the coprocessor stopped answering at %d: %s" % (size, exc)
    co_at = None
    for line in rep.decode("utf-8", "replace").splitlines():
        p = line.split()
        if len(p) == 2 and p[0] == "exchange_bytes":
            co_at = int(p[1])
    if co_at != size:
        return "the coprocessor reads %s after being told %d" % (co_at, size)
    if verbose:
        print("  both ends at %d" % size)
    return None


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host")
    ap.add_argument("--sizes", help="comma-separated exchange lengths")
    ap.add_argument("--clocks", help="comma-separated requested clocks in Hz")
    ap.add_argument("--seconds", type=float, default=1.5,
                    help="roughly how long each point drives traffic")
    ap.add_argument("--raw", help="write every board line to this file")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)

    if args.selftest:
        return selftest()
    if not args.host:
        print("linktable: --host is required unless --selftest",
              file=sys.stderr)
        return 2

    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("linktable: set X8_PASSWORD", file=sys.stderr)
        return 2

    sizes = ([int(s) for s in args.sizes.split(",")] if args.sizes
             else list(SIZES))
    clocks = ([int(c) for c in args.clocks.split(",")] if args.clocks
              else list(CLOCKS))
    sizes.sort()
    clocks.sort()

    import m7load
    import x8link

    board = m7load.Board(args.host, pw)
    transport = x8link.RelayOverSsh(args.host, pw)
    client = x8link.Client(transport)

    rows = []
    # OPENED BEFORE THE FIRST MEASUREMENT AND FLUSHED PER LINE. The first
    # full run of this tool threw on the group after the 50 MHz column and
    # lost every row it had already taken, because the file was written after
    # the loop. A sweep that discards its results when a later step fails is
    # a sweep that has to be run again from the start.
    raw = None
    if args.raw:
        raw = open(args.raw, "w", encoding="utf-8", newline="\n")
    try:
        print("=== pushing the board-side measurement")
        with open(BOARD_SCRIPT, "rb") as fh:
            blob = fh.read()
        # COMPILED HERE, NOT PARSED. `ast.parse` accepts a global declared
        # after the name it governs has been used; `compile` is what rejects
        # it. The difference cost a whole run: the script was pushed, failed
        # on the board, and reported only an exit status.
        try:
            compile(blob.decode("utf-8"), str(BOARD_SCRIPT), "exec")
        except SyntaxError as exc:
            print("linktable: %s will not compile: %s at line %s"
                  % (BOARD_SCRIPT.name, exc.msg, exc.lineno),
                  file=sys.stderr)
            return 2
        board.put(blob, REMOTE, 0o755)
        print("  %s, compiles here before it is sent" % REMOTE)

        print("")
        print("=== the clock is left at %d between groups, because that is "
              "where" % SAFE_HZ)
        print("    the length can still be commanded")

        for size in sizes:
            print("")
            print("=== exchange length %d" % size)
            try:
                why = establish(board, client, x8link, size)
            except Exception as exc:                        # noqa: BLE001
                why = "establishing it raised %s: %s" % (type(exc).__name__,
                                                         exc)
            if why is not None:
                print("  SKIPPED: %s" % why)
                continue

            try:
                out, rc = sudo(board, "python3 %s --size %d --clocks %s "
                                      "--seconds %.2f"
                               % (REMOTE, size,
                                  ",".join(str(c) for c in clocks),
                                  args.seconds),
                               timeout=900)
            except Exception as exc:                        # noqa: BLE001
                print("  the board-side run raised %s: %s"
                      % (type(exc).__name__, exc))
                continue
            for line in out.splitlines():
                if raw is not None:
                    raw.write(line + "\n")
                    raw.flush()
                row = parse_row(line)
                if row is None:
                    # EVERY LINE IS SHOWN, not only the ones this understands.
                    # The first run of this tool dropped a Python traceback
                    # from the board because it matched neither a row nor a
                    # comment, so the only symptom was an exit status and the
                    # reason was sitting in the output being discarded.
                    if line.strip():
                        print("  %s" % line)
                    continue
                row = derive(row)
                rows.append(row)
                if "aborted" in row:
                    print("  %-8s %-6s  aborted: %s"
                          % (row["size"], NOMINAL.get(row["hz"], row["hz"]),
                             row["aborted"]))
                else:
                    print("  %-8s %-6s  %8.1f us  %6.3f MB/s wire  "
                          "%7.1f B/xfer  %5d/%-5d checks bad"
                          % (row["size"], NOMINAL.get(row["hz"], row["hz"]),
                             row["us_per_xfer"], row["wire_mbs"],
                             row["bytes_per_xfer"],
                             row.get("crc_errors", 0),
                             row.get("crc_checked", 0)))
            if rc != 0:
                print("  (the board-side script exited %d)" % rc)

        print("")
        print("=== putting the link back to the boot default")
        why = establish(board, client, x8link, BOOT_DEFAULT)
        if why is not None:
            print("  COULD NOT: %s" % why)
            print("  Write %d to %s/exchange_bytes and command the "
                  "coprocessor with x8link exch %d."
                  % (FALLBACK, PARAM, FALLBACK))
    finally:
        if raw is not None:
            raw.close()
            print("  raw board output in %s" % args.raw)
        try:
            transport.close()
        finally:
            board.close()

    report(rows, sizes, clocks)
    return 0


def grid(rows, sizes, clocks, key, fmt, width):
    """One table: sizes down, clocks across, blanks where nothing ran."""
    by = {(r["size"], r["hz"]): r for r in rows}
    head = "  %-7s" % "size"
    for hz in clocks:
        head += ("%" + str(width) + "s") % NOMINAL.get(hz, hz)
    print(head)
    for size in sizes:
        line = "  %-7d" % size
        for hz in clocks:
            row = by.get((size, hz))
            if row is None:
                cell = "-"
            elif "aborted" in row:
                cell = "x"
            elif row.get(key) is None:
                cell = "-"
            else:
                cell = fmt % row[key]
            line += ("%" + str(width) + "s") % cell
        print(line)


def report(rows, sizes, clocks):
    good = [r for r in rows if "aborted" not in r and r.get("transfers")]
    if not good:
        print("")
        print("no point produced a transfer, so there is no table to print")
        return

    sizes = [s for s in sizes if any(r["size"] == s for r in rows)]

    print("")
    print("=== microseconds per exchange, by requested clock in MHz")
    grid(rows, sizes, clocks, "us_per_xfer", "%.1f", 11)

    print("")
    print("=== wire megabytes a second, every byte the controller clocked")
    grid(rows, sizes, clocks, "wire_mbs", "%.3f", 11)

    print("")
    print("=== payload megabytes a second through the byte pipe, which")
    print("    clamps a write to 1024 bytes however long the exchange is")
    grid(rows, sizes, clocks, "payload_mbs", "%.3f", 11)

    print("")
    print("=== check errors, as a count of the exchanges checked")
    by = {(r["size"], r["hz"]): r for r in rows}
    head = "  %-7s" % "size"
    for hz in clocks:
        head += "%14s" % NOMINAL.get(hz, hz)
    print(head)
    for size in sizes:
        line = "  %-7d" % size
        for hz in clocks:
            row = by.get((size, hz))
            if row is None:
                cell = "-"
            elif "aborted" in row:
                cell = "aborted"
            else:
                cell = "%d/%d" % (row.get("crc_errors", 0),
                                  row.get("crc_checked", 0))
            line += "%14s" % cell
        print(line)

    print("")
    print("=== separating the wire from the cost this side charges per byte")
    print("    At one length, time against one-over-clock is a straight line:")
    print("    the slope is the bits actually clocked and the intercept is")
    print("    everything that does not depend on the clock. That intercept")
    print("    is the per-byte cost docs/NEXT.md calls the largest open item")
    print("    on the link, and one axis alone cannot reach it.")
    print("")
    print("  %-8s %-7s %-16s %-16s %s"
          % ("size", "points", "bits clocked", "expected", "clock-free us"))
    intercepts = []
    for size in sizes:
        pts = []
        for r in good:
            if r["size"] != size or r.get("crc_errors"):
                continue
            mhz = r["hz"] / 1e6
            if mhz <= 0:
                continue
            pts.append((1.0 / mhz, r["us_per_xfer"]))
        f = fit(pts)
        if f is None:
            print("  %-8d %-7d %-16s %-16s %s"
                  % (size, len(pts), "-", "%d" % ((size + 2) * 8), "-"))
            continue
        bits = f["slope_us_per_byte"]
        print("  %-8d %-7d %-16.0f %-16d %-.1f"
              % (size, f["n"], bits, (size + 2) * 8, f["fixed_us"]))
        intercepts.append((float(size), f["fixed_us"]))

    if len(intercepts) >= 3:
        g = fit(intercepts)
        if g is not None:
            print("")
            print("  Across lengths, that clock-free cost is %.3f us a byte"
                  % g["slope_us_per_byte"])
            print("  plus %.1f us charged whatever the length, from %d "
                  "length(s)." % (g["fixed_us"], g["n"]))
            print("  The per-byte part is work on this side, not time on the")
            print("  wire: it is already counted out of the wire term above.")

    print("")
    print("=== the rate that actually ran, fitted across sizes at each clock")
    print("    slope is one over the bit rate; intercept is the cost charged")
    print("    whatever the length. Only points with no check error are used,")
    print("    because a corrupt exchange still takes time and would pull the")
    print("    line it is fitted into.")
    print("")
    print("  %-10s %-7s %-14s %-14s %s"
          % ("requested", "points", "measured Mbit/s", "fixed us", "note"))
    for hz in clocks:
        pts = [(r["bytes_per_xfer"], r["us_per_xfer"]) for r in good
               if r["hz"] == hz and not r.get("crc_errors")]
        f = fit(pts)
        if f is None:
            clean = len(pts)
            note = ("%d clean point(s), too few to fit" % clean) if clean \
                else "no clean point"
            print("  %-10s %-7d %-14s %-14s %s"
                  % (NOMINAL.get(hz, hz), clean, "-", "-", note))
            continue
        asked = hz / 1e6
        print("  %-10s %-7d %-14.2f %-14.1f %s"
              % (NOMINAL.get(hz, hz), f["n"], f["mbits"], f["fixed_us"],
                 "requested %.2f MHz" % asked))


if __name__ == "__main__":
    sys.exit(main())
