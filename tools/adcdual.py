#!/usr/bin/env python3
"""Stream ADC1 and ADC2 together to the host, and measure the top rate.

SPDX-License-Identifier: MIT

    python tools/adcdual.py --host H
    python tools/adcdual.py --host H --sizes 65536 --clocks 12500000 --smp 7,0
    python tools/adcdual.py --selftest

WHAT IS STREAMED. The coprocessor runs its two shared analog-to-digital
converters (ADCs) in dual regular simultaneous mode: ADC1 on the board's A0
and ADC2 on A1, one start converting both, continuously, with one DMA channel
copying each pair into a ring. The exchange builder sends the ring on the
byte pipe in chunks, each led by an 8-byte header that carries the index of
its first pair. See m7/src/adcdual.c.

WHAT IS MEASURED, and from which clock:

  pair rate        pairs produced over the run, on the coprocessor's own
                   cycle counter. This is the converters' rate and does not
                   depend on the link.
  transfer rate    sample bytes DELIVERED over the same window: what reached
                   this side, four bytes a pair. Chunk headers are reported
                   separately, so the figure is samples, not wire bytes.
  dropped          pairs the coprocessor skipped because the converters had
                   outrun the link and the ring was about to be overwritten.

A POINT IS LOSSLESS only if all of these hold, each a count, not an
inference: no pairs dropped, no chunk torn, no converter overrun, every index
contiguous as received here, and the pairs received here equal to the pairs
the coprocessor says it delivered. The last one is the link's own check: a
chunk lost between the builder and this reader shows as a shortfall even
when the indices happen to line up.

TOP TRANSFER RATE is the highest delivered rate over the points whose link
was clean (no check-field errors in the driver's own counters during the
window). The highest LOSSLESS pair rate is reported beside it, because the
two answer different questions: how fast the link moves samples, and how
fast a converter can run without losing any.

THE CAPTURE reuses tools/board/linkfill_board.py unchanged: it opens the
byte pipe once, writes the start frame, reads for the window, writes the stop
frame and reads the tail, so both verb replies are inside the captured stream.
The replies carry the coprocessor's counters at each end.
"""
import argparse
import os
import pathlib
import sys

HERE = pathlib.Path(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, str(HERE))

import linkframe as lf                                  # noqa: E402
import linkfill                                         # noqa: E402

V_ADCDUAL = 0x1B
T_REQUEST = 0x83
T_REPLY = 0x04

MAGIC = 0xAD
KIND_CLEAN = 0xC2
KIND_TORN = 0xC3
HDR = 8
PAIR = 4
# The most pairs one subframe can hold: 1020 bytes less the header.
MAX_PAIRS = (1020 - HDR) // PAIR

SMP_CYCLES = [1.5, 2.5, 8.5, 16.5, 32.5, 64.5, 387.5, 810.5]

PARAM = "/sys/module/x8h7_drv/parameters"
REMOTE = "/tmp/x8h7-adcdual-capture.py"


def parse(buf):
    """Walk a captured stream into frames and chunks.

    Returns a dict:
        frames  [(offset, type, payload)]
        chunks  [(offset, first_index, pairs, torn, data_offset)]
        junk    bytes that were neither, counted rather than skipped silently
        tail    bytes at the end cut by the window
    """
    frames = []
    chunks = []
    junk = 0
    i = 0
    n = len(buf)
    while i < n:
        if buf[i] == lf.SYNC0 and i + 1 < n and buf[i + 1] == lf.SYNC1:
            span = linkfill.frame_span(buf, i)
            if span is None or (span and i + span > n):
                break
            got = linkfill.try_frame(buf, i)
            if got is not None:
                size, ftype, payload = got
                frames.append((i, ftype, payload))
                i += size
                continue
        if buf[i] == MAGIC and i + 1 < n and buf[i + 1] in (KIND_CLEAN,
                                                              KIND_TORN):
            if i + HDR > n:
                break
            cnt = buf[i + 2] | (buf[i + 3] << 8)
            if 1 <= cnt <= MAX_PAIRS:
                end = i + HDR + cnt * PAIR
                if end > n:
                    break
                idx = int.from_bytes(buf[i + 4:i + 8], "little")
                chunks.append((i, idx, cnt, buf[i + 1] == KIND_TORN,
                               i + HDR))
                i = end
                continue
        junk += 1
        i += 1
    return {"frames": frames, "chunks": chunks, "junk": junk, "tail": n - i}


def replies(frames):
    """The adcdual replies in stream order, each as a dict of its fields."""
    out = []
    for off, ftype, payload in frames:
        if ftype != T_REPLY or len(payload) < 3 or payload[0] != V_ADCDUAL:
            continue
        fields = {"_offset": off}
        for line in payload[3:].decode("utf-8", "replace").splitlines():
            parts = line.split(None, 1)
            if len(parts) == 2:
                fields[parts[0]] = parts[1].strip()
        out.append(fields)
    return out


def continuity(chunks, first=0):
    """(gaps, backwards, skipped): index jumps forward, jumps backward, and
    pairs the jumps account for, counting from index `first` - 0 at the
    start of a run."""
    gaps = 0
    backwards = 0
    skipped = 0
    expect = first
    for _off, idx, cnt, _torn, _d in chunks:
        jump = (idx - expect) & 0xFFFFFFFF
        if jump != 0:
            if jump >= 0x80000000:
                backwards += 1
            else:
                gaps += 1
                skipped += jump
        expect = (idx + cnt) & 0xFFFFFFFF
    return gaps, backwards, skipped


def account(blob, host_dropped):
    """Everything one run can say, from its captured bytes and the bytes the
    host's queue dropped during the capture.

    `host_dropped` is required, not defaulted: None means the count could not
    be read, and a verdict then fails, because a run whose host-side losses
    are unknown cannot be called lossless."""
    res = parse(blob)
    reps = replies(res["frames"])
    # BY POSITION, NOT BY CONTENT. The capture writes exactly two requests,
    # start then stop, so the first reply is the start's and the last is the
    # stop's. Picking the start by `active 1` hid a refused start - whose
    # reply says `active 0` - behind "no start reply found", when the reply
    # was there and named the reason.
    start = reps[0] if len(reps) >= 2 else None
    stop = reps[-1] if len(reps) >= 2 else None
    a = {"parse": res, "start": start, "stop": stop, "why": None,
         "host_dropped": host_dropped}
    if start is None:
        a["why"] = ("the capture did not hold both a start and a stop reply "
                    "(%d adcdual replies found)" % len(reps))
        return a
    if start.get("cmd_rc") != "0" or start.get("active") != "1":
        a["why"] = "the start was refused: rc %s, last_rc %s, %s" % (
            start.get("cmd_rc"), start.get("last_rc"), start.get("state"))
        return a
    if stop.get("active") != "0":
        a["why"] = "the stop did not stop it: rc %s, %s" % (
            stop.get("cmd_rc"), stop.get("state"))
        return a
    lo, hi = start["_offset"], stop["_offset"]
    inside = [c for c in res["chunks"] if lo < c[0] < hi]
    outside = len(res["chunks"]) - len(inside)
    gaps, backwards, skipped = continuity(inside)

    def num(name):
        try:
            return int(stop.get(name, ""))
        except ValueError:
            return None

    a.update({
        "received": sum(c[2] for c in inside),
        "chunks": len(inside),
        "outside": outside,
        "torn_seen": sum(1 for c in inside if c[3]),
        "gaps": gaps, "backwards": backwards, "skipped": skipped,
        "produced": num("produced"), "delivered": num("delivered"),
        "dropped": num("dropped"), "left": num("left"),
        "torn": num("torn"), "ovr1": num("ovr_adc1"), "ovr2": num("ovr_adc2"),
        "dma_errors": num("dma_errors"),
        "window_s": ((num("window_cycles") or 0) / float(num("cycle_hz"))
                     if num("cycle_hz") else None),
        "smp": num("smp_code"),
    })
    return a


def verdict(a):
    """(lossless, [reasons it is not])."""
    if a.get("why"):
        return False, [a["why"]]
    bad = []
    if a["received"] != a["delivered"]:
        bad.append("received %d pairs, coprocessor delivered %d"
                   % (a["received"], a["delivered"]))
    if a["dropped"]:
        bad.append("%d pairs dropped" % a["dropped"])
    if a["skipped"] != (a["dropped"] or 0):
        bad.append("index jumps account for %d pairs, the coprocessor "
                   "counted %d dropped" % (a["skipped"], a["dropped"] or 0))
    if a["backwards"]:
        bad.append("%d backward index jumps" % a["backwards"])
    if a["torn"] or a["torn_seen"]:
        bad.append("%d torn chunks" % max(a["torn"] or 0, a["torn_seen"]))
    if a["ovr1"] or a["ovr2"]:
        bad.append("converter overruns %d/%d" % (a["ovr1"], a["ovr2"]))
    if a["dma_errors"]:
        bad.append("%d dma errors" % a["dma_errors"])
    if a["parse"]["junk"]:
        bad.append("%d unclassified bytes" % a["parse"]["junk"])
    if a["outside"]:
        bad.append("%d chunks outside the start and stop replies"
                   % a["outside"])
    bad.extend(host_queue_faults(a))
    return (not bad), bad


def host_queue_faults(a):
    """Why the host's own queue spoils the point, if it does. A subframe
    the queue dropped was counted as delivered by the coprocessor and never
    reached this reader."""
    if a["host_dropped"] is None:
        return ["the host queue's drop count was not read"]
    if a["host_dropped"]:
        return ["%d bytes dropped whole by the host queue"
                % a["host_dropped"]]
    return []


def stream_consistent(a):
    """The link-side half of the verdict only: every pair the coprocessor
    sent arrived, in order, with nothing unclassified, and the host queue
    dropped nothing. Drops at the source do not make a transfer-rate point
    untrustworthy; a short delivery does."""
    if a.get("why"):
        return False
    return (a["received"] == a["delivered"] and not a["backwards"]
            and a["skipped"] == (a["dropped"] or 0)
            and not a["parse"]["junk"] and not a["outside"]
            and not host_queue_faults(a))


# ---------------------------------------------------------------- board


def capture(board, code, seconds, hz):
    start = lf.encode(T_REQUEST, bytes([V_ADCDUAL, 0x21])
                      + ("start %d" % code).encode("ascii"))
    stop = lf.encode(T_REQUEST, bytes([V_ADCDUAL, 0x22]) + b"stop")
    out, _rc = board.sudo(
        "sh -c 'echo %d > %s/link_hz' && python3 %s %s %s %.2f 0 0.5"
        % (hz, PARAM, REMOTE, start.hex(), stop.hex(), seconds),
        timeout=int(seconds) + 120)
    hexparts = []
    meta = {}
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("hex "):
            hexparts.append(line[4:])
            continue
        bits = line.split()
        if len(bits) == 3 and bits[0] in ("drv_before", "drv_after",
                                          "ui_before", "ui_after"):
            try:
                meta.setdefault(bits[0], {})[bits[1]] = int(bits[2])
            except ValueError:
                pass
    if not hexparts:
        return None, meta, ("the capture produced no bytes: %s"
                            % " / ".join(out.strip().splitlines()[-4:]))
    return bytes.fromhex("".join(hexparts)), meta, None


def host_drops(meta):
    """Bytes the host's byte-pipe queue dropped across the whole capture, or
    None when either reading is missing. linkfill_board.py takes them after
    the drain and after the tail."""
    b = meta.get("ui_before", {})
    e = meta.get("ui_after", {})
    if "ui_rx_dropped" not in b or "ui_rx_dropped" not in e:
        return None
    return e["ui_rx_dropped"] - b["ui_rx_dropped"]


def drv_errors(meta):
    b = meta.get("drv_before", {})
    e = meta.get("drv_after", {})
    if "crc_errors" not in b or "crc_errors" not in e:
        return None, None
    return (e["crc_errors"] - b["crc_errors"],
            e.get("crc_checked", 0) - b.get("crc_checked", 0))


HEADER = ("  length  link_MHz  smp_cyc  kpairs/s  ksamp/s   produced  "
          "delivered    dropped  sample_MB/s  wire_MB/s  chk_bad  verdict")


def row_text(size, hz, a, bad_chk, ok, why):
    if a.get("why"):
        return "  %6d  %8.2f  %s" % (size, hz / 1e6, a["why"])
    w = a["window_s"] or 0.0
    pr = a["produced"] / w if w else 0.0
    dr = a["delivered"] * PAIR / w if w else 0.0
    wr = (a["delivered"] * PAIR + a["chunks"] * HDR) / w if w else 0.0
    return ("  %6d  %8.2f  %7.1f  %8.1f  %7.1f  %9d  %9d  %9d  %11.3f  "
            "%9.3f  %7s  %s"
            % (size, hz / 1e6, SMP_CYCLES[a["smp"]], pr / 1e3, 2 * pr / 1e3,
               a["produced"], a["delivered"], a["dropped"], dr / 1e6,
               wr / 1e6, "-" if bad_chk is None else str(bad_chk),
               "lossless" if ok else "; ".join(why)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host")
    ap.add_argument("--sizes", default="65536",
                    help="exchange lengths in bytes, comma-separated")
    ap.add_argument("--clocks", default="12500000",
                    help="link clocks in Hz, comma-separated")
    ap.add_argument("--smp", default="7,6,5,4,3,2,1,0",
                    help="sampling-time codes 0..7, slowest (7) first")
    ap.add_argument("--seconds", type=float, default=3.0)
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if args.selftest:
        return selftest()
    if not args.host:
        print("adcdual: --host is required (or --selftest)", file=sys.stderr)
        return 2
    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("adcdual: set X8_PASSWORD; the byte pipe is root-owned",
              file=sys.stderr)
        return 2

    import linktable
    import m7load
    import x8link

    sizes = [int(s) for s in args.sizes.split(",")]
    clocks = [int(c) for c in args.clocks.split(",")]
    codes = [int(c) for c in args.smp.split(",")]

    board = m7load.Board(args.host, pw)
    transport = x8link.RelayOverSsh(args.host, pw)
    client = x8link.Client(transport)
    best = None
    best_lossless = None
    try:
        board.put((HERE / "board" / "linkfill_board.py").read_bytes(),
                  REMOTE, 0o755)
        with open(linktable.BOARD_SCRIPT, "rb") as fh:
            board.put(fh.read(), linktable.REMOTE, 0o755)
        out, _ = board.sudo("cat %s/link_hz" % PARAM, timeout=30)
        park = int(out.strip().splitlines()[-1])
        # A run left armed by a capture that died would hold the converters
        # and skew the first point; a stop that finds nothing running says so
        # and changes nothing.
        client.request(V_ADCDUAL, b"stop")
        ident = linktable.run_identity(board, client, m7load)
        print("=== ADC1 (A0) and ADC2 (A1), dual simultaneous, streamed")
        print("    fw %s, image %s; link clock parked at %d Hz"
              % (ident.get("fw", "?"),
                 (ident.get("image_sha256", "") or "?")[:16], park))
        print("    %.1f s a point; rates on the coprocessor's cycle counter"
              % args.seconds)
        print("")
        print(HEADER)
        for size in sizes:
            why = linktable.establish(board, client, x8link, size, park,
                                      verbose=False)
            if why is not None:
                print("  %6d  could not establish: %s" % (size, why))
                continue
            for hz in clocks:
                for code in codes:
                    blob, meta, cwhy = capture(board, code, args.seconds, hz)
                    if cwhy:
                        print("  %6d  %8.2f  %s" % (size, hz / 1e6, cwhy))
                        continue
                    a = account(blob, host_drops(meta))
                    bad_chk, _checked = drv_errors(meta)
                    ok, why_not = verdict(a)
                    print(row_text(size, hz, a, bad_chk, ok, why_not))
                    sys.stdout.flush()
                    if a.get("why") or not a["window_s"]:
                        continue
                    rate = a["delivered"] * PAIR / a["window_s"]
                    if stream_consistent(a) and not bad_chk:
                        if best is None or rate > best[0]:
                            best = (rate, size, hz, code)
                    if ok and not bad_chk:
                        pr = a["produced"] / a["window_s"]
                        if best_lossless is None or pr > best_lossless[0]:
                            best_lossless = (pr, size, hz, code)
        board.sudo("sh -c 'echo %d > %s/link_hz'" % (park, PARAM), timeout=30)
        back = linktable.establish(board, client, x8link, linktable.FALLBACK,
                                   park, verbose=False)
        print("")
        if back is not None:
            print("    COULD NOT return to the %d-byte fallback: %s"
                  % (linktable.FALLBACK, back))
        if best:
            print("TOP TRANSFER RATE  %.3f MB/s of samples (%.0f pairs/s "
                  "delivered), at %d bytes an exchange, %.2f MHz link, "
                  "sampling %.1f cycles"
                  % (best[0] / 1e6, best[0] / PAIR, best[1], best[2] / 1e6,
                     SMP_CYCLES[best[3]]))
        else:
            print("TOP TRANSFER RATE  none: no point delivered consistently "
                  "on a clean link")
        if best_lossless:
            print("TOP LOSSLESS RATE  %.0f pairs/s = %.0f samples/s, at %d "
                  "bytes, %.2f MHz link, sampling %.1f cycles"
                  % (best_lossless[0], 2 * best_lossless[0], best_lossless[1],
                     best_lossless[2] / 1e6, SMP_CYCLES[best_lossless[3]]))
        else:
            print("TOP LOSSLESS RATE  none: every point lost pairs somewhere")
        return 0 if best else 1
    finally:
        try:
            transport.close()
        finally:
            board.close()


# --------------------------------------------------------------- selftest


def _reply(fields, seq=0x21):
    text = "".join("%s %s\n" % kv for kv in fields)
    return lf.encode(T_REPLY, bytes([V_ADCDUAL, seq, 0]) + text.encode())


def _chunk(idx, n, torn=False):
    body = b"".join(((idx + k) & 0xFFFF).to_bytes(2, "little")
                    + (0x8000).to_bytes(2, "little") for k in range(n))
    return (bytes([MAGIC, KIND_TORN if torn else KIND_CLEAN])
            + n.to_bytes(2, "little") + (idx & 0xFFFFFFFF).to_bytes(4, "little")
            + body)


def _stop_fields(**kw):
    base = {"cmd_rc": "0", "active": "0", "smp_code": "7",
            "produced": "600", "delivered": "600", "dropped": "0",
            "left": "0", "torn": "0", "ovr_adc1": "0", "ovr_adc2": "0",
            "dma_errors": "0", "window_cycles": "64000000",
            "cycle_hz": "64000000"}
    base.update({k: str(v) for k, v in kw.items()})
    return list(base.items())


def selftest():
    checks = []

    def check(cond, what):
        checks.append((what, bool(cond)))

    start = _reply([("cmd_rc", "0"), ("active", "1")])
    clean = (start + _chunk(0, 253) + _chunk(253, 253) + _chunk(506, 94)
             + _reply(_stop_fields(), 0x22))
    a = account(clean, 0)
    ok, why = verdict(a)
    check(ok, "a whole run with three contiguous chunks is lossless: %s"
          % why)
    check(a["received"] == 600 and a["chunks"] == 3, "and counts 600 pairs")
    check(abs(a["window_s"] - 1.0) < 1e-9, "the window is cycles over rate")

    # The host queue's drops. The same clean stream, with the count read as
    # an increase or not read at all, must fail both halves of the verdict.
    a = account(clean, 1020)
    check(not verdict(a)[0] and not stream_consistent(a),
          "bytes dropped by the host queue fail the point")
    a = account(clean, None)
    check(not verdict(a)[0] and not stream_consistent(a),
          "an unread host drop count fails the point")
    check(host_drops({"ui_before": {"ui_rx_dropped": 5},
                      "ui_after": {"ui_rx_dropped": 9}}) == 4
          and host_drops({"ui_before": {"ui_rx_dropped": 5}}) is None,
          "the drop count is after less before, or None when one is missing")

    # A chunk whose first byte sits on a frame preamble value is still a
    # chunk: 0xAD is not 0xA5.
    check(parse(_chunk(0, 1))["chunks"], "a lone chunk parses")

    dropped = (start + _chunk(0, 100) + _chunk(400, 200)
               + _reply(_stop_fields(produced=600, delivered=300,
                                     dropped=300), 0x22))
    a = account(dropped, 0)
    ok, why = verdict(a)
    check(not ok, "a run that dropped at the source is not lossless")
    check(a["skipped"] == 300 and stream_consistent(a),
          "but its jump matches the drop count, so the link was consistent")

    lost = (start + _chunk(0, 100) + _chunk(200, 100)
            + _reply(_stop_fields(produced=300, delivered=300), 0x22))
    a = account(lost, 0)
    check(not stream_consistent(a),
          "a chunk lost on the link is inconsistent: delivered 300, got 200")

    torn = (start + _chunk(0, 10, torn=True)
            + _reply(_stop_fields(produced=10, delivered=10, torn=1), 0x22))
    check(not verdict(account(torn, 0))[0], "a torn chunk is not lossless")

    junk = (start + b"\x00\x01" + _chunk(0, 10)
            + _reply(_stop_fields(produced=10, delivered=10), 0x22))
    a = account(junk, 0)
    check(a["parse"]["junk"] == 2 and not verdict(a)[0],
          "unclassified bytes are counted and fail the point")

    back = (start + _chunk(0, 10) + _chunk(5, 10)
            + _reply(_stop_fields(produced=20, delivered=20), 0x22))
    check(continuity(account(back, 0)["parse"]["chunks"])[1] == 1,
          "a backward jump is counted as one")

    refused = _reply([("cmd_rc", "-16"), ("active", "1"),
                      ("state", "busy")]) + _reply(_stop_fields(), 0x22)
    check(account(refused, 0)["why"], "a refused start names its reason")

    check(account(_chunk(0, 5), 0)["why"], "no replies at all is not a result")

    cut = start + _chunk(0, 10)[:20]
    check(parse(cut)["tail"] == 20, "a chunk cut by the window is the tail")

    # The index is 32 bits on the wire and wraps after 2^32 pairs - about 45
    # minutes at the fastest sampling - so contiguous chunks either side of
    # the wrap must read as contiguous.
    wrap = parse(_chunk(0xFFFFFFE0, 0x10) + _chunk(0xFFFFFFF0, 0x10)
                 + _chunk(0, 5))["chunks"]
    check(continuity(wrap, first=0xFFFFFFE0) == (0, 0, 0),
          "contiguous chunks across the index wrap read as contiguous")
    check(continuity(parse(_chunk(0xFFFFFFF0, 0x10) + _chunk(4, 5))["chunks"],
                     first=0xFFFFFFF0) == (1, 0, 4),
          "and a gap across the wrap is a forward jump of its true size")

    failed = [w for w, ok in checks if not ok]
    for what, ok in checks:
        print("  %s  %s" % ("ok  " if ok else "FAIL", what))
    print("selftest: %d of %d checks passed" % (len(checks) - len(failed),
                                               len(checks)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
