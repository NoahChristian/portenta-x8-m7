#!/usr/bin/env python3
"""Stream the analog inputs off the board and say whether the stream is whole.

SPDX-License-Identifier: MIT

    python tools/adcstream.py --host H [--seconds 10] [--csv out.csv]
    python tools/adcstream.py --selftest

WHAT IT MEASURES. The Cortex-M7 converts all eight analog inputs once a
millisecond and closes a block of 24 sets every 24 ms; the `block` verb
(0x10) hands out the latest. tools/board/adcstream_board.py asks for it every
8 ms for the whole window, on the board, and this decodes every reply.

WHAT "WHOLE" MEANS, AND WHY IT IS DECIDED FROM THE DATA. A block carries its
own start time and interval, and the firmware starts each block on the tick
that closed the one before. So two blocks are CONTIGUOUS when the second
starts where the first ended, and a block that was overwritten before
anyone asked for it shows up as a start time a whole block late. Counting
replies cannot tell those apart; the timestamps can, so the verdict is
taken from them:

    contiguous   consecutive blocks whose join is within JOIN_TOLERANCE_US
    lost         whole blocks missing at a join, by the width of the hole
    filled       sets the firmware flagged as not converted (it was late)
    clipped      sets where an input read full scale

THE UNITS. Samples are raw converter counts, 0 to 65535 across the
converter's reference span. Volts are printed at NOMINAL_VREF_V and are
nominal: no known voltage has been put on an input yet, which is
`analog-scale` in tools/linkgaps.py.
"""

import argparse
import math
import os
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import acq                                                  # noqa: E402
import linkframe as lf                                      # noqa: E402

T_REQUEST = 0x83
T_REPLY = 0x04
V_BLOCK = 0x10
S_OK = 0x00
SEQ = 0x5A

FULL_SCALE = 65535
NOMINAL_VREF_V = 3.3

# A join is the next block's start against this one's start plus interval.
# Both are read from the same microsecond counter a few instructions apart,
# so a real join is off by a few microseconds; a lost block is off by 24000.
JOIN_TOLERANCE_US = 200


def blocks_from_bytes(blob):
    """Every block in a capture, in arrival order, duplicates included.

    Returns (blocks, counts) where counts says what else arrived: refusals
    (no new block yet, which is expected at three requests a block) and
    replies that would not decode, which are not.
    """
    dec = lf.Decoder(known_types={T_REPLY})
    blocks = []
    counts = {"replies": 0, "refused": 0, "undecodable": 0}
    for ftype, payload in dec.feed(blob):
        if ftype != T_REPLY or len(payload) < 3 or payload[0] != V_BLOCK:
            continue
        counts["replies"] += 1
        if payload[2] != S_OK:
            counts["refused"] += 1
            continue
        try:
            blocks.append(acq.decode(bytes(payload[3:])))
        except acq.BlockError:
            counts["undecodable"] += 1
    counts["crc_errors"] = dec.stats.crc_errors
    counts["resyncs"] = dec.stats.resyncs
    return blocks, counts


def analyze(blocks):
    """The stream's verdict, from the blocks' own timestamps."""
    uniq = {}
    for b in blocks:
        uniq.setdefault(b.t_start_us, b)
    seq = [uniq[k] for k in sorted(uniq)]
    res = {
        "blocks": len(seq), "duplicates": len(blocks) - len(seq),
        "contiguous": 0, "lost": 0, "bad_joins": 0, "worst_join_us": 0,
        "sets": 0, "filled": 0, "clipped": 0, "span_us": 0,
        "channels": seq[0].channels if seq else 0, "per_channel": [],
    }
    if not seq:
        return res
    mean_iv = sum(b.interval_us for b in seq) / float(len(seq))
    for a, b in zip(seq, seq[1:]):
        join = b.t_start_us - (a.t_start_us + a.interval_us)
        if abs(join) <= JOIN_TOLERANCE_US:
            res["contiguous"] += 1
            res["worst_join_us"] = max(res["worst_join_us"], abs(join))
        elif join > 0 and mean_iv > 0:
            res["lost"] += int(round(join / mean_iv))
        else:
            res["bad_joins"] += 1
    for b in seq:
        res["sets"] += b.sets
        res["filled"] += sum(1 for f in b.flag if f & acq.F_FILLED)
        res["clipped"] += sum(1 for f in b.flag if f & acq.F_CLIPPED)
    res["span_us"] = (seq[-1].t_start_us + seq[-1].interval_us
                      - seq[0].t_start_us)
    for ch in range(res["channels"]):
        vals = [v for b in seq for v in b.channel(ch)]
        mean = sum(vals) / float(len(vals))
        var = sum((v - mean) ** 2 for v in vals) / float(len(vals))
        res["per_channel"].append({"min": min(vals), "max": max(vals),
                                   "mean": mean, "rms_noise": math.sqrt(var)})
    res["seq"] = seq
    return res


def report(res, counts, meta):
    print("window       %.2f s, %d requests, %d bytes back"
          % (meta.get("elapsed_s", 0.0), meta.get("requests", 0),
             meta.get("bytes", 0)))
    print("replies      %d: %d blocks, %d refused (no new block yet), "
          "%d undecodable; frame check errors %d, resyncs %d"
          % (counts["replies"], counts["replies"] - counts["refused"]
             - counts["undecodable"], counts["refused"],
             counts["undecodable"], counts["crc_errors"], counts["resyncs"]))
    print("blocks       %d distinct (%d repeats), %d channels"
          % (res["blocks"], res["duplicates"], res["channels"]))
    print("continuity   %d of %d joins contiguous (worst %d us), %d blocks "
          "lost, %d joins out of order"
          % (res["contiguous"], max(res["blocks"] - 1, 0),
             res["worst_join_us"], res["lost"], res["bad_joins"]))
    if res["span_us"]:
        rate = res["sets"] / (res["span_us"] / 1e6)
        print("sets         %d over %.3f s of board time = %.1f sets/s, "
              "%.0f samples/s; %d filled, %d clipped"
              % (res["sets"], res["span_us"] / 1e6, rate,
                 rate * res["channels"], res["filled"], res["clipped"]))
    print("")
    print("  input      min      max       mean   rms noise   mean at %.1f V"
          " nominal" % NOMINAL_VREF_V)
    for ch, p in enumerate(res["per_channel"]):
        print("  A%d     %6d   %6d   %8.1f   %9.1f   %8.4f V"
              % (ch, p["min"], p["max"], p["mean"], p["rms_noise"],
                 p["mean"] * NOMINAL_VREF_V / FULL_SCALE))
    print("  (counts, 0..%d; rms noise is the standard deviation over the "
          "window, in counts)" % FULL_SCALE)


def whole(res):
    return (res["blocks"] >= 2 and res["lost"] == 0 and res["bad_joins"] == 0
            and res["contiguous"] == res["blocks"] - 1)


def write_csv(path, res):
    with open(path, "w", newline="\n") as f:
        f.write("t_us,flag," + ",".join("a%d" % c
                                        for c in range(res["channels"])) + "\n")
        for b in res.get("seq", []):
            step = b.interval_us / float(b.sets) if b.sets else 0.0
            for i in range(b.sets):
                f.write("%d,%d,%s\n" % (b.t_start_us + int(round(i * step)),
                                        b.flag[i],
                                        ",".join(str(v)
                                                 for v in b.set_values(i))))


def capture(host, seconds, period):
    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        raise SystemExit("adcstream: set X8_PASSWORD. The byte pipe is "
                         "root-owned.")
    import m7load
    board = m7load.Board(host, pw)
    try:
        req = lf.encode(T_REQUEST, bytes([V_BLOCK, SEQ]))
        remote = "/tmp/x8h7-adcstream.py"
        board.put((HERE / "board" / "adcstream_board.py").read_bytes(),
                  remote, 0o755)
        out, rc = board.sudo("python3 %s %s %.2f %.4f"
                             % (remote, req.hex(), seconds, period),
                             timeout=int(seconds) + 60)
    finally:
        board.close()
    hexparts, meta = [], {}
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("hex "):
            hexparts.append(line[4:])
        else:
            bits = line.split()
            if len(bits) == 2 and bits[0] in ("requests", "bytes"):
                meta[bits[0]] = int(bits[1])
            elif len(bits) == 2 and bits[0] == "elapsed_s":
                meta[bits[0]] = float(bits[1])
    if not hexparts:
        raise SystemExit("adcstream: the board returned no bytes (exit %d): %s"
                         % (rc, " / ".join(out.strip().splitlines()[-4:])))
    return bytes.fromhex("".join(hexparts)), meta


def _block(t, iv, sets, ch, flags=None, base=1000):
    b = acq.Block()
    b.t_start_us, b.interval_us, b.sets, b.channels = t, iv, sets, ch
    b.sample = [base + i for i in range(sets * ch)]
    b.flag = list(flags) if flags else [0] * sets
    return b


def selftest():
    fails = []

    def check(name, cond):
        print("  %-4s %s" % ("ok" if cond else "FAIL", name))
        if not cond:
            fails.append(name)

    s = acq.sets_for(8)
    tile = [_block(i * 24000 + (i % 3), 24000, s, 8) for i in range(10)]
    r = analyze(tile + tile[2:5])
    check("ten tiling blocks with repeats are whole", whole(r))
    check("repeats are counted, not doubled", r["duplicates"] == 3
          and r["blocks"] == 10)
    check("the rate is the set rate", abs(r["sets"] / (r["span_us"] / 1e6)
                                          - 1000.0) < 1.0)
    holed = tile[:4] + tile[6:]
    r = analyze(holed)
    check("two overwritten blocks are named as two lost",
          r["lost"] == 2 and not whole(r))
    skew = tile[:5] + [_block(tile[5].t_start_us + 5000, 24000, s, 8)]
    check("a join off by 5 ms is not contiguous",
          not whole(analyze(skew)))
    check("one block is not a stream", not whole(analyze(tile[:1])))
    flagged = [_block(0, 24000, s, 8, flags=[acq.F_FILLED] * 2 + [0] * (s - 2)),
               _block(24000, 24000, s, 8,
                      flags=[acq.F_CLIPPED] + [0] * (s - 1))]
    r = analyze(flagged)
    check("filled and clipped sets are counted",
          r["filled"] == 2 and r["clipped"] == 1)

    frames = b""
    for b in tile[:3]:
        frames += lf.encode(T_REPLY, bytes([V_BLOCK, SEQ, S_OK])
                            + acq.encode(b))
    frames += lf.encode(T_REPLY, bytes([V_BLOCK, SEQ, 0x05]))
    frames += lf.encode(T_REPLY, bytes([0x11, SEQ, S_OK]) + b"other verb")
    blocks, counts = blocks_from_bytes(frames)
    check("replies decode back to the blocks that were encoded",
          [b.t_start_us for b in blocks] == [b.t_start_us for b in tile[:3]]
          and blocks[1].sample == tile[1].sample)
    check("a refusal is counted and is not a block",
          counts["refused"] == 1 and len(blocks) == 3)
    check("another verb's reply is ignored", counts["replies"] == 4)

    print("selftest: %d failed" % len(fails))
    return 1 if fails else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--host")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--period", type=float, default=0.008,
                    help="seconds between requests on the board; a third of "
                         "a block by default, so none is overwritten unasked")
    ap.add_argument("--csv", help="write every set as t_us,flag,a0..a7")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args(argv)
    if args.selftest:
        return selftest()
    if not args.host:
        print("adcstream: --host is required (or --selftest)", file=sys.stderr)
        return 2
    blob, meta = capture(args.host, args.seconds, args.period)
    blocks, counts = blocks_from_bytes(blob)
    res = analyze(blocks)
    report(res, counts, meta)
    if args.csv:
        write_csv(args.csv, res)
        print("\nwrote %s" % args.csv)
    if not whole(res):
        print("\nNOT WHOLE: the stream has holes or no blocks at all.")
        return 1
    print("\nwhole: every join contiguous, nothing lost.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
