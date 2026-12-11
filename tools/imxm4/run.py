#!/usr/bin/env python3
"""Run the i.MX 8M Mini's own Cortex-M4 at 200 and 400 MHz, then put it back.

    python tools/imxm4/run.py --host H     (X8_PASSWORD in the environment)

Copies build/m4spin.bin and build/imxm4ctl (tools/imxm4/build.sh) to the
board, runs the image at each clock and reports the rate the M4's own cycle
counter gives against Linux's monotonic clock. At the end the core is held in
reset and its clock root register is written back to the value it had at the
start, so the kernel's clock tree describes the hardware again.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import m7load  # noqa: E402

# (label, clock source index, post divider): one point from each source the
# kernel keeps running, including its own setting (200 MHz) and the part's
# rated maximum (400 MHz). Sources the kernel has gated are left alone: the
# core would have no clock. The full table is in docs/MEASURED.md.
CLOCKS = [("24 MHz, osc_24m / 1", 0, 1),
          ("100 MHz, sys_pll2_200m / 2", 1, 2),
          ("200 MHz, sys_pll2_200m / 1", 1, 1),
          ("266.7 MHz, sys_pll1_266m / 1", 3, 1),
          ("375 MHz, sys_pll3_out / 2", 7, 2),
          ("400 MHz, sys_pll1_800m / 2", 4, 2)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host", default="portenta-x8.local")
    ap.add_argument("--seconds", type=float, default=5.0)
    ap.add_argument("--build", default=os.path.join(HERE, "build"))
    a = ap.parse_args()
    b = m7load.Board(a.host, os.environ["X8_PASSWORD"])
    try:
        for name, mode in (("m4spin.bin", 0o644), ("imxm4ctl", 0o755)):
            with open(os.path.join(a.build, name), "rb") as f:
                b.put(f.read(), "/tmp/" + name, mode)
        out, rc = b.sudo("/tmp/imxm4ctl status", timeout=30)
        print("== before\n" + out.rstrip())
        root = re.search(r"M4 root\s+(0x[0-9a-f]+)", out).group(1)
        for label, mux, post in CLOCKS:
            out, rc = b.sudo("/tmp/imxm4ctl run /tmp/m4spin.bin %d %d %g"
                             % (mux, post, a.seconds), timeout=60)
            print("\n== %s\n%s" % (label, out.rstrip()))
            if rc:
                print("[rc %d]" % rc)
        out, rc = b.sudo("/tmp/imxm4ctl stop %s" % root, timeout=30)
        print("\n== stop\n" + out.rstrip())
    finally:
        b.close()


if __name__ == "__main__":
    main()
