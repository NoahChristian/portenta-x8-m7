#!/usr/bin/env python3
"""Fit the coprocessor's wire-timing report, and say what it means.

SPDX-License-Identifier: MIT

WHAT IT READS. The `wire` verb's reply, which is raw on purpose: counts, bytes
and cycles per size bucket, plus the cycle counter's frequency.

    cycles_per_sec 64000000
    idle_skipped 12
    b2 4010 16040 2560390
    b9 4010 2052120 131238400
      ^  ^    ^       ^
      |  |    |       `- total cycles spent in those transfers
      |  |    `--------- total bytes moved
      |  `-------------- how many transfers
      `----------------- log2 size bucket: 2^n .. 2^(n+1)-1 bytes

WHAT IT COMPUTES. One straight line through the buckets:

    cycles_per_transfer = fixed + bytes_per_transfer * slope

The slope is the per-byte cost on the wire and the intercept is the fixed cost
of starting a transfer. A SINGLE BUCKET CANNOT GIVE EITHER - that was the
mistake the first Linux-side sweep made, and it is why the firmware reports
buckets rather than an average.

WHY THE ANSWER MATTERS. A sweep run from Linux measured about 1.79 us per byte,
but it timed a `write()` call and therefore included the driver, the bridge
daemon and the scheduler. The coprocessor sees only the bus. Eight bits at
10 MHz is 0.8 us, so:

  ~0.8 us/byte here   the wire runs near-continuously at 10 MHz, and the rest
                      of that 1.79 was host software. The link has roughly
                      twice the headroom this project assumed, and the
                      saturation figure in docs/MEASURED.md is pessimistic.

  ~1.8 us/byte here   the cost really is on the wire, and the choice is
                      between a slower clock than the device tree claims and a
                      10 MHz clock idling between bytes. Either way the
                      saturation figure stands.

WEIGHTED BY TRANSFER COUNT, because a bucket holding four transfers should not
pull the line as hard as one holding forty thousand.
"""

import re
import sys

NS_PER_US = 1000.0


class WireError(Exception):
    pass


def parse_wire(text):
    """Parse a `wire` reply. Raises WireError rather than returning a guess."""
    hz = None
    idle = 0
    buckets = []

    for raw in text.splitlines():
        line = raw.strip()
        if not line:
            continue
        if line.startswith("cycles_per_sec"):
            hz = int(line.split()[1])
            continue
        if line.startswith("idle_skipped"):
            idle = int(line.split()[1])
            continue
        m = re.fullmatch(r"b(\d+)\s+(\d+)\s+(\d+)\s+(\d+)", line)
        if m:
            b, count, nbytes, cycles = (int(g) for g in m.groups())
            if count == 0:
                # The firmware omits empty buckets, so a zero count here means
                # the reply was altered or truncated mid-number. Refused
                # rather than skipped, because dividing by it later would
                # raise somewhere far from the cause.
                raise WireError(f"bucket b{b} reports zero transfers")
            buckets.append({"bucket": b, "count": count,
                            "bytes": nbytes, "cycles": cycles})
            continue
        raise WireError(f"unrecognized line: {line!r}")

    if hz is None:
        raise WireError("no cycles_per_sec - cannot convert cycles to time")
    if hz <= 0:
        raise WireError(f"cycles_per_sec is {hz}")
    return {"hz": hz, "idle_skipped": idle, "buckets": buckets}


def fit(parsed):
    """Weighted least squares of cycles-per-transfer against bytes-per-transfer."""
    buckets = parsed["buckets"]
    if len(buckets) < 2:
        # Two points define the line. One point gives a mean and no way to
        # split it into a fixed and a per-byte part, which is the entire
        # question.
        raise WireError(
            f"need at least 2 size buckets to separate the fixed cost from "
            f"the per-byte cost; got {len(buckets)}")

    pts = []
    for b in buckets:
        pts.append((b["bytes"] / b["count"],      # mean bytes per transfer
                    b["cycles"] / b["count"],     # mean cycles per transfer
                    b["count"]))                  # weight

    if len({round(x, 6) for x, _, _ in pts}) < 2:
        raise WireError("every bucket has the same mean size; no slope exists")

    sw = sum(w for _, _, w in pts)
    sx = sum(w * x for x, _, w in pts)
    sy = sum(w * y for _, y, w in pts)
    sxx = sum(w * x * x for x, _, w in pts)
    sxy = sum(w * x * y for x, y, w in pts)

    denom = sw * sxx - sx * sx
    if denom == 0:
        raise WireError("degenerate fit")

    slope = (sw * sxy - sx * sy) / denom          # cycles per byte
    intercept = (sy - slope * sx) / sw            # cycles fixed

    hz = parsed["hz"]
    per_byte_us = slope / hz * 1e6
    fixed_us = intercept / hz * 1e6

    out = {
        "points": pts,
        "cycles_per_byte": slope,
        "fixed_cycles": intercept,
        "per_byte_us": per_byte_us,
        "fixed_us": fixed_us,
        "implied_bps": (8.0 / (per_byte_us * 1e-6)) if per_byte_us > 0 else None,
    }

    # Residuals, so a bad fit is visible rather than averaged into confidence.
    out["residual_us"] = [
        abs(y - (intercept + slope * x)) / hz * 1e6 for x, y, _ in pts
    ]
    return out


def verdict(result):
    """Say which of the two explanations the slope supports, or neither."""
    us = result["per_byte_us"]
    if us <= 0:
        return "slope is not positive - the measurement is wrong, not the link"
    # 8 bits at 10 MHz
    continuous_10mhz = 0.8
    ratio = us / continuous_10mhz
    if ratio < 1.35:
        return (f"{us:.3f} us/byte is near {continuous_10mhz} - the wire runs "
                f"close to continuously at 10 MHz, so the host software "
                f"accounted for most of the 1.79 us measured from Linux, and "
                f"the link has more headroom than assumed")
    if ratio > 1.8:
        return (f"{us:.3f} us/byte is about {ratio:.1f}x a continuous 10 MHz "
                f"wire - the cost is really on the bus, either a slower clock "
                f"than the device tree claims or 10 MHz with gaps between "
                f"bytes; the saturation figure stands")
    return (f"{us:.3f} us/byte sits between the two explanations "
            f"({ratio:.2f}x a continuous 10 MHz wire) - report it as "
            f"inconclusive rather than picking one")


def report(text):
    parsed = parse_wire(text)
    result = fit(parsed)

    print(f"cycle counter      {parsed['hz']/1e6:.3f} MHz")
    print(f"idle waits skipped {parsed['idle_skipped']}")
    print()
    print("  bucket   transfers   mean bytes   mean us   residual us")
    for b, (x, y, w) in zip(parsed["buckets"], result["points"]):
        res = abs(y - (result["fixed_cycles"] + result["cycles_per_byte"] * x))
        print(f"  b{b['bucket']:<6d} {w:9d} {x:12.1f} "
              f"{y/parsed['hz']*1e6:9.2f} {res/parsed['hz']*1e6:13.3f}")
    print()
    print(f"fixed cost     {result['fixed_us']:8.3f} us per transfer")
    print(f"per byte       {result['per_byte_us']:8.4f} us")
    if result["implied_bps"]:
        print(f"implied rate   {result['implied_bps']/1e6:8.3f} Mbit/s "
              f"({result['implied_bps']/8e6:.3f} MB/s)")
    print()
    print(f"verdict: {verdict(result)}")
    return 0


# --------------------------------------------------------------- selftest

def _synth(hz, fixed_us, per_byte_us, sizes_counts):
    """Build a reply for a KNOWN fixed cost and per-byte cost.

    This is what makes the fit testable before any hardware runs: the answer
    is chosen first and the tool has to recover it.
    """
    lines = [f"cycles_per_sec {hz}", "idle_skipped 0"]
    for size, count in sizes_counts:
        per = fixed_us + per_byte_us * size
        cycles = round(per * 1e-6 * hz) * count
        b = 0
        s = size
        while s > 1 and b < 7:
            s >>= 1
            b += 1
        lines.append(f"b{b} {count} {size * count} {cycles}")
    return "\n".join(lines)


def selftest():
    fails = []

    def check(cond, name):
        if not cond:
            fails.append(name)

    HZ = 64000000

    # Recover a known 10 MHz continuous wire.
    text = _synth(HZ, 40.0, 0.8, [(4, 4000), (1020, 4000)])
    r = fit(parse_wire(text))
    check(abs(r["per_byte_us"] - 0.8) < 0.01, "recovers a 0.8 us/byte wire")
    check(abs(r["fixed_us"] - 40.0) < 0.5, "recovers a 40 us fixed cost")
    check("more headroom" in verdict(r), "calls 0.8 us/byte near-continuous")

    # Recover a known slow/gappy wire.
    text = _synth(HZ, 40.0, 1.8, [(4, 4000), (256, 4000), (1020, 4000)])
    r = fit(parse_wire(text))
    check(abs(r["per_byte_us"] - 1.8) < 0.01, "recovers a 1.8 us/byte wire")
    check("saturation figure stands" in verdict(r),
          "calls 1.8 us/byte a real wire cost")

    # The ambiguous middle is reported as ambiguous, not resolved.
    text = _synth(HZ, 40.0, 1.2, [(4, 4000), (1020, 4000)])
    check("inconclusive" in verdict(fit(parse_wire(text))),
          "refuses to pick a side at 1.2 us/byte")

    # MUST REJECT: one bucket cannot separate fixed from per-byte.
    try:
        fit(parse_wire(f"cycles_per_sec {HZ}\nb9 4000 4080000 1000000\n"))
        check(False, "MUST REJECT a single bucket")
    except WireError as exc:
        check("at least 2" in str(exc), "MUST REJECT a single bucket")

    # MUST REJECT: no counter frequency means cycles cannot become time.
    try:
        parse_wire("b2 10 40 500\nb9 10 10200 60000\n")
        check(False, "MUST REJECT a reply with no cycles_per_sec")
    except WireError as exc:
        check("cycles_per_sec" in str(exc),
              "MUST REJECT a reply with no cycles_per_sec")

    # MUST REJECT: a zero count, which the firmware never emits.
    try:
        parse_wire(f"cycles_per_sec {HZ}\nb2 0 0 0\n")
        check(False, "MUST REJECT a zero-count bucket")
    except WireError as exc:
        check("zero transfers" in str(exc), "MUST REJECT a zero-count bucket")

    # MUST REJECT: a line that is not part of this format.
    try:
        parse_wire(f"cycles_per_sec {HZ}\nb2 10 40 500\nwat\n")
        check(False, "MUST REJECT an unrecognized line")
    except WireError as exc:
        check("unrecognized" in str(exc), "MUST REJECT an unrecognized line")

    # MUST REJECT: two buckets that happen to hold the same mean size.
    try:
        fit(parse_wire(f"cycles_per_sec {HZ}\nb9 10 5120 60000\n"
                       f"b9 10 5120 60000\n"))
        check(False, "MUST REJECT buckets with no spread in size")
    except WireError as exc:
        check("same mean size" in str(exc),
              "MUST REJECT buckets with no spread in size")

    total = 11
    print(f"# {total} check(s), {len(fails)} failure(s); "
          f"5 are refusals the tool must make")
    for f in fails:
        print(f"#   FAILED: {f}")
    print("# RESULT " + ("pass" if not fails else "FAIL"))
    return 1 if fails else 0


def main(argv):
    if len(argv) > 1 and argv[1] == "--selftest":
        return selftest()
    text = sys.stdin.read() if len(argv) < 2 else open(argv[1]).read()
    try:
        return report(text)
    except WireError as exc:
        print(f"wirefit: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
