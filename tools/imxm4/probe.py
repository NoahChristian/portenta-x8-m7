#!/usr/bin/env python3
"""Run m4probe on the i.MX 8M Mini's Cortex-M4 and print its report.

    python tools/imxm4/probe.py --host H     (X8_PASSWORD in the environment)

Runs build/m4probe.bin at 200 MHz, prints what the M4 read or which reads
faulted, then reads the same peripheral registers from Linux for comparison,
and puts the core and its clock root back as they were.
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import m7load  # noqa: E402

# Registers Linux has already read safely on this board: drivers own them
# and keep their clocks on. (address, devmem2 width)
LINUX_SIDE = [("0x30388080", "w"), ("0x3039000C", "w"), ("0x303D0000", "w"),
              ("0x30200008", "w"), ("0x30210008", "w"), ("0x30280000", "h"),
              ("0x30860080", "w"), ("0x30820008", "w")]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host", default="portenta-x8.local")
    ap.add_argument("--build", default=os.path.join(HERE, "build"))
    a = ap.parse_args()
    b = m7load.Board(a.host, os.environ["X8_PASSWORD"])
    try:
        for name, mode in (("m4probe.bin", 0o644), ("imxm4ctl", 0o755)):
            with open(os.path.join(a.build, name), "rb") as f:
                b.put(f.read(), "/tmp/" + name, mode)
        out, rc = b.sudo("/tmp/imxm4ctl status", timeout=30)
        print("== before\n" + out.rstrip())
        root = re.search(r"M4 root\s+(0x[0-9a-f]+)", out).group(1)
        out, rc = b.sudo("/tmp/imxm4ctl run /tmp/m4probe.bin 1 1 1; "
                         "echo; /tmp/imxm4ctl dump", timeout=60)
        print("\n== the M4's report\n" + out.rstrip())
        cmd = "; ".join("printf '%%s ' %s; devmem2 %s %s | tail -1 | "
                        "sed 's/.*: //'" % (ad, ad, w) for ad, w in LINUX_SIDE)
        out, rc = b.sudo(cmd, timeout=30)
        print("\n== the same registers read by Linux\n" + out.rstrip())
        out, rc = b.sudo("/tmp/imxm4ctl stop %s" % root, timeout=30)
        print("\n== stop\n" + out.rstrip())
    finally:
        b.close()


if __name__ == "__main__":
    main()
