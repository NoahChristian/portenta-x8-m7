#!/usr/bin/env python3
"""Measure the inter-chip link's round-trip cadence. RUNS ON THE BOARD.

Pushed and run by tools/linkbench.py. Not meant to be invoked by hand, though
it does no harm if it is: it only reads.

WHAT THIS MEASURES, STATED PRECISELY, BECAUSE THE NUMBER IS EASY TO MISREAD.

Each read of a bridged analog-to-digital converter channel costs exactly one
request and one response across the serial peripheral interface link to the
coprocessor. The vendor's own protocol document says that converter is polled
rather than streamed, so there is no caching between us and the wire: one
sysfs read is one round trip.

That makes this a measurement of the link's REQUEST CADENCE - how many
master-initiated exchanges per second actually happen - which is the figure
that decides where the reduction boundary goes. The arithmetic ceiling of
roughly 2.5 megabytes per second is not the binding constraint; this is.

WHAT IT IS NOT. It is not a bulk-throughput test. Each exchange here carries a
few bytes of payload inside a frame that could carry up to 1024, so the bytes
per second seen here is a floor set by payload size, not a limit of the link.
Reporting it as throughput would understate the link by orders of magnitude.

TEMPERATURE IS PART OF THE RESULT, NOT CONTEXT. A cadence measured on a
throttled machine is a measurement of the thermal situation wearing the
link's clothes, and throttling here means dropping the processor clock. So
the temperature and the throttle state are sampled throughout and reported
beside the timing, and the run says plainly whether it throttled.

CORRECTED 2026-12-01: THE TRIP POINTS ARE 95 AND 105 DEGREES, read from the
thermal zone itself rather than recalled. This text said "idles at roughly 62
degrees Celsius with its first throttle point at 75", and the 75 was wrong -
`thermal_zone0` reports `trip_point_0_temp` at 95000 and
`trip_point_1_temp` at 105000 millidegrees. The idle figure was about right:
a sweep on 2026-12-01 found it between 60 and 61 across every point, so the
margin to the first trip is about 34 degrees rather than the 13 this implied.
"""

import sys
import time

# NO 'statistics' IMPORT. The board's Python has a trimmed standard library
# and does not ship it - measured, by this script failing on the board with
# ModuleNotFoundError. The mean below is two lines; depending on a module
# that is absent on the only machine this runs on is not.

IIO = "/sys/bus/iio/devices/iio:device0"
CHANNELS = 8
THERMAL = "/sys/class/thermal/thermal_zone0/temp"
# cooling_device1 is the processor-frequency reducer. Non-zero means the
# kernel is actively holding the clock down.
THROTTLE = "/sys/class/thermal/cooling_device1/cur_state"
DEVFREQ = "/sys/class/thermal/cooling_device0/cur_state"

WARMUP = 200
SAMPLES = 2000


def read_file(path):
    try:
        with open(path) as fh:
            return fh.read().strip()
    except Exception:
        return None


def temp_c():
    raw = read_file(THERMAL)
    return float(raw) / 1000.0 if raw else None


def throttle_state():
    return read_file(THROTTLE), read_file(DEVFREQ)


def one_round_trip(path):
    """One sysfs read = one request and one response over the link."""
    t0 = time.perf_counter_ns()
    with open(path) as fh:
        fh.read()
    return time.perf_counter_ns() - t0


def percentiles(values):
    s = sorted(values)
    n = len(s)

    def at(p):
        idx = min(n - 1, max(0, int(round(p * (n - 1)))))
        return s[idx]

    mean = float(sum(s)) / n
    # Standard deviation the long way. The 'statistics' module is not on this
    # image, and two lines here beats depending on something absent.
    var = sum((float(x) - mean) ** 2 for x in s) / n

    return {
        "min": s[0] / 1000.0,
        "p50": at(0.50) / 1000.0,
        "p90": at(0.90) / 1000.0,
        "p99": at(0.99) / 1000.0,
        "max": s[-1] / 1000.0,
        "mean": mean / 1000.0,
        "sd": (var ** 0.5) / 1000.0,
    }


def histogram(values, buckets=16, width=52):
    """A distribution, because percentiles hide the shape that matters here.

    WHY THIS EARNS ITS PLACE. The median and the 99th percentile differ by a
    factor of five on this link. Those two numbers are consistent with two
    completely different situations: a broad smear, where every exchange is
    unpredictable, or a tight peak with rare excursions, where almost every
    exchange is dependable and a few are terrible. Those call for different
    designs, and percentiles alone cannot tell them apart.

    Bucketed from the minimum to the 99th percentile so the bulk of the
    distribution is visible rather than compressed into one column by a
    single outlier; everything beyond goes into an explicit overflow row,
    which is where the interesting failures live.
    """
    s = sorted(values)
    n = len(s)
    lo = s[0]
    hi = s[min(n - 1, int(round(0.99 * (n - 1))))]
    if hi <= lo:
        return ["(all samples identical: %.1f us)" % (lo / 1000.0)]

    step = (hi - lo) / float(buckets)
    counts = [0] * buckets
    over = 0
    for v in s:
        if v > hi:
            over += 1
            continue
        idx = int((v - lo) / step)
        counts[min(idx, buckets - 1)] += 1

    peak = max(max(counts), over) or 1
    lines = []
    for i, c in enumerate(counts):
        edge_lo = (lo + i * step) / 1000.0
        edge_hi = (lo + (i + 1) * step) / 1000.0
        bar = "#" * int(round(width * c / float(peak)))
        lines.append("  %7.1f - %7.1f us | %-*s %5d  %4.1f%%"
                     % (edge_lo, edge_hi, width, bar, c, 100.0 * c / n))
    bar = "#" * int(round(width * over / float(peak)))
    lines.append("  %7.1f +          us | %-*s %5d  %4.1f%%   <- beyond p99"
                 % (hi / 1000.0, width, bar, over, 100.0 * over / n))
    return lines


def main():
    ch0 = "%s/in_voltage0_raw" % IIO
    if read_file(ch0) is None:
        print("FAILED: cannot read %s" % ch0)
        print("  The bridged converter is not present, so there is nothing to")
        print("  time. This is a failure, not a result of zero.")
        return 1

    print("link round-trip cadence, measured on the board")
    print("one sample = one sysfs read = one request + one response on the link")
    # THE IMAGE THIS WAS TAKEN ON, reported by the side that is running it.
    #
    # The capture header could not say this, which is why the 2026-11-23 link
    # clock cannot be placed today: the reading exists and the image it was
    # taken on does not. A measurement without a version is a measurement of
    # nothing in particular, and this script is the one thing in the loop that
    # can read the version for free.
    #
    # Printed as a line the capture keeps verbatim rather than passed back for
    # the host to format, so there is one definition of it and the raw capture
    # carries it whether or not anything parsed it.
    fw = read_file("/sys/kernel/x8h7_firmware/version")
    print("coprocessor firmware: %s"
          % (fw.strip() if fw else "COULD NOT BE READ - this capture cannot "
             "be placed against an image"))
    print("")

    t_start = temp_c()
    thr_start = throttle_state()
    print("before:  die %.1f C   throttle cpufreq=%s devfreq=%s"
          % (t_start, thr_start[0], thr_start[1]))

    # Warm up. The first reads pay for page cache, sysfs attribute setup and
    # whatever the governor does on waking, none of which is the link.
    for _ in range(WARMUP):
        one_round_trip(ch0)

    # ---- single channel, repeated -------------------------------------
    samples = []
    temps = [t_start]
    throttled_during = False
    t0 = time.perf_counter()
    for i in range(SAMPLES):
        samples.append(one_round_trip(ch0))
        if i % 200 == 0:
            tc = temp_c()
            if tc:
                temps.append(tc)
            cur, _ = throttle_state()
            if cur and cur != "0":
                throttled_during = True
    wall = time.perf_counter() - t0

    p = percentiles(samples)
    print("")
    print("single channel, %d samples over %.2f s" % (SAMPLES, wall))
    print("  round trip   min %8.1f us   p50 %8.1f us   p90 %8.1f us"
          % (p["min"], p["p50"], p["p90"]))
    print("               p99 %8.1f us   max %8.1f us   mean %8.1f us"
          % (p["p99"], p["max"], p["mean"]))
    print("               sd  %8.1f us   jitter p99-p50 %.1f us   max-min %.1f us"
          % (p["sd"], p["p99"] - p["p50"], p["max"] - p["min"]))
    print("  CADENCE      %.0f round trips per second sustained"
          % (SAMPLES / wall))
    print("")
    print("  distribution (bulk to p99, then an explicit overflow row):")
    for line in histogram(samples):
        print(line)

    # ---- all channels in sequence -------------------------------------
    # Whether cost is per-exchange or per-byte shows up here: eight channels
    # is eight separate exchanges, so if the per-exchange overhead dominates
    # this should cost about eight times a single read.
    paths = ["%s/in_voltage%d_raw" % (IIO, c) for c in range(CHANNELS)]
    sweep = []
    t0 = time.perf_counter()
    for _ in range(200):
        a = time.perf_counter_ns()
        for pth in paths:
            with open(pth) as fh:
                fh.read()
        sweep.append(time.perf_counter_ns() - a)
    wall8 = time.perf_counter() - t0
    ps = percentiles(sweep)
    print("")
    print("all %d channels in sequence, 200 sweeps over %.2f s" % (CHANNELS, wall8))
    print("  per sweep    min %8.1f us   p50 %8.1f us   max %8.1f us"
          % (ps["min"], ps["p50"], ps["max"]))
    print("  per channel  %8.1f us  (p50 sweep / %d)" % (ps["p50"] / CHANNELS, CHANNELS))
    print("  CADENCE      %.0f channel reads per second sustained"
          % (200 * CHANNELS / wall8))

    t_end = temp_c()
    thr_end = throttle_state()
    print("")
    print("after:   die %.1f C   throttle cpufreq=%s devfreq=%s"
          % (t_end, thr_end[0], thr_end[1]))
    print("die temperature over the run: min %.1f C  max %.1f C"
          % (min(temps), max(temps)))
    if throttled_during:
        print("")
        print("*** THROTTLED DURING THE RUN. The numbers above are a")
        print("*** measurement of a thermally limited machine, not of the link.")
    else:
        print("did not throttle at any sample point, so the timing is the link's")

    print("")
    print("INTERPRETING THIS: the cadence figure is requests per second, not")
    print("bytes per second. Each exchange here carries a few bytes in a frame")
    print("that holds up to 1024, so multiply cadence by the payload you would")
    print("actually send to get a bandwidth estimate for that payload.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
