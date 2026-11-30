#!/usr/bin/env python3
"""Put a built set of bridge driver modules onto the board, and prove it took.

SPDX-License-Identifier: MIT

    deploy_x8h7_modules.py --host H --check
    deploy_x8h7_modules.py --host H --from DIR --expect-bytes 1024

THE MODULES GO ON BEFORE THE MATCHING FIRMWARE, NOT AFTER. Both sides of the
exchange-size change have to move together, so there is a window either way -
but the unload in the middle of this script talks to the coprocessor, so it
needs the link that is about to break. Install here first, then flash. The
check below refuses rather than relying on anybody remembering.

WHY THIS EXISTS AS A SCRIPT. Three module sets had been copied onto this board
by hand, and the result was a trap that no amount of care at the keyboard
would have avoided:

    modules.dep  ->  extra.bak-20261129-045026/x8h7_drv.ko

**The driver being loaded came out of a BACKUP directory.** Each hand install
had moved the previous set aside as `extra.bak-<stamp>` and left it inside
`/lib/modules/<release>/`, which is the module search path. `depmod` indexes
every directory under there, so after the first backup the same nine module
names existed in two places, and which one `modprobe` resolved was settled by
directory iteration order rather than by anything intended.

The consequence is the shape this project keeps meeting: a copy into `extra/`
followed by `depmod` and a reload reports success at every step and can load
the OLD driver. Nothing in `lsmod`, `dmesg` or the copy itself says which one
came up.

So this script takes the backups OUT of the search path, and then checks that
the index points where it just wrote.

AND IT VERIFIES BY BEHAVIOR, NOT BY PATH. `modinfo -F srcversion` is empty for
these modules, so there is no build identifier to compare. What distinguishes
the 1024-byte driver from the 256-byte one is the length of the transfer it
performs, and the controller counts bytes and transfers independently:

    bytes / transfers == the exchange size

That is a measurement of the thing itself. `--expect-bytes` makes it a
refusal rather than a line of output to read past.
"""

import argparse
import hashlib
import io
import os
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
TOOLS = HERE.parent / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

# Where backups go: beside the board's other state, OUTSIDE /lib/modules, so
# depmod cannot index them.
BAKROOT = "/var/lib/x8h7-modbak"

# Load order matters on the way down, not on the way up: x8h7_drv exports the
# symbols the rest use, so every dependent unloads before it.
DEPENDENTS = ("x8h7_ui", "x8h7_h7", "x8h7_can", "x8h7_gpio", "x8h7_rtc",
              "x8h7_pwm", "x8h7_adc", "x8h7_uart")
MODULES = ("x8h7_drv",) + DEPENDENTS


def sh_release():
    return "$(uname -r)"


def check_script():
    """Report where the index points and what the link is doing. Read-only."""
    return r"""
set -u
K=$(uname -r)
D=/lib/modules/$K
echo "kernel $K"
echo
echo "--- directories in the module search path ---"
ls -d "$D"/extra* 2>/dev/null | sed 's/^/  /'
echo
echo "--- where modules.dep resolves the bridge modules ---"
grep -o '^[^:]*x8h7[^:]*:' "$D/modules.dep" | sed 's/:$//' | sed 's/^/  /'
echo
echo "--- loaded ---"
lsmod | grep -c '^x8h7' | sed 's/^/  modules loaded: /'
echo
echo "--- the transfer length the driver is actually using ---"
t=$(cat /sys/class/spi_master/spi2/statistics/transfers 2>/dev/null || echo 0)
b=$(cat /sys/class/spi_master/spi2/statistics/bytes 2>/dev/null || echo 0)
if [ "$t" -gt 0 ]; then
  printf '  transfers %s  bytes %s  -> %s bytes per transfer\n' \
    "$t" "$b" "$((b / t))"
else
  echo "  the controller has performed no transfers, so there is nothing to divide"
fi
"""


def install_script(names, expect_bytes, force):
    """Relocate the backups, install, reindex, reload, and check.

    TOKEN REPLACEMENT RATHER THAN PERCENT FORMATTING. The script is full of
    `printf` patterns, and every literal `%s` in one has to be doubled for
    Python's formatter. The first version doubled some and not others, which
    raised `TypeError: not enough arguments for format string` - after the
    firmware had been flashed and while the link was down waiting for this.
    Replacement has nothing to escape.
    """
    body = r"""
set -u
K=$(uname -r)
D=/lib/modules/$K
STAGE=/tmp/x8h7mod
BAK=@BAKROOT@
STAMP=$(date -u +%Y%m%d-%H%M%S)
rc=0

echo "--- what was staged ---"
ls -l "$STAGE" | sed 's/^/  /'
n=$(ls -1 "$STAGE"/*.ko 2>/dev/null | wc -l)
if [ "$n" -ne 9 ]; then
  echo "  EXPECTED 9 staged modules, found $n - nothing was installed" >&2
  exit 2
fi

echo
echo "--- taking every backup directory OUT of the search path ---"
mkdir -p "$BAK"
moved=0
for d in "$D"/extra.bak-*; do
  [ -d "$d" ] || continue
  mv "$d" "$BAK/$(basename "$d")" && moved=$((moved + 1))
done
printf '  relocated %s stale set(s) to %s\n' "$moved" "$BAK"
left=$(ls -d "$D"/extra.bak-* 2>/dev/null | wc -l)
if [ "$left" -ne 0 ]; then
  echo "  $left BACKUP DIRECTORIES REMAIN IN THE SEARCH PATH" >&2
  exit 2
fi

echo
echo "--- keeping the set now installed, outside the search path ---"
mkdir -p "$BAK/extra-$STAMP"
cp -f "$D"/extra/x8h7_*.ko "$BAK/extra-$STAMP/" 2>/dev/null || true
printf '  kept %s module(s) as %s\n' \
  "$(ls -1 "$BAK/extra-$STAMP"/*.ko 2>/dev/null | wc -l)" \
  "$BAK/extra-$STAMP"

echo
echo "--- is the link alive? ---"
# ==========================================================================
# UNLOADING NEEDS A WORKING LINK. THIS IS NOT OPTIONAL CAUTION.
# ==========================================================================
#
# The bridged peripheral modules talk to the coprocessor on their way out:
# a network interface is brought down, a serial port drained, a timer
# released. Each of those sends a request and waits for a reply. With the
# link dead there is no reply, and an unload that waits in the kernel cannot
# be killed - the board stops answering the network and needs its power
# cycled at the bench.
#
# MEASURED 2026-11-29, by doing it the other way round: the firmware was
# flashed to a 1024-byte exchange first, on the reasoning that flashing runs
# over the debug port and needs no link. True, and beside the point - the
# UNLOAD needs it. The board went off the network inside that sequence and
# did not come back.
#
# SO THE ORDER IS: modules first, while the link still works, then the
# firmware. The window with a mismatched pair is the same length either way.
if [ "@FORCE@" -eq 0 ]; then
  if timeout 8 cat /sys/kernel/x8h7_firmware/version >/dev/null 2>&1; then
    echo "  the coprocessor answers, so the peripherals can be unloaded"
  else
    echo "  THE LINK IS NOT ANSWERING." >&2
    echo "  Refusing to unload: the peripheral modules wait on the" >&2
    echo "  coprocessor as they go, and a wait in the kernel cannot be" >&2
    echo "  killed - the board would go off the network and need its" >&2
    echo "  power cycled by hand." >&2
    echo "  Put matching firmware back first, or pass --force if the" >&2
    echo "  board is somewhere you can reach it." >&2
    exit 4
  fi
else
  echo "  NOT CHECKED - --force was passed, so an unload may block here"
fi

echo
echo "--- unloading, dependents first ---"
for m in @DEPENDENTS@; do
  if lsmod | grep -q "^$m "; then
    rmmod "$m" 2>&1 | sed "s/^/  $m: /"
  fi
done
if lsmod | grep -q '^x8h7_drv '; then
  rmmod x8h7_drv 2>&1 | sed 's/^/  x8h7_drv: /'
fi
still=$(lsmod | grep -c '^x8h7' || true)
printf '  still loaded: %s\n' "$still"
if [ "$still" -ne 0 ]; then
  echo "  SOMETHING IS STILL LOADED - not overwriting a module in use" >&2
  exit 2
fi

echo
echo "--- installing ---"
install -d "$D/extra"
for f in @FILES@; do
  install -m 644 "$STAGE/$f" "$D/extra/$f" || rc=1
done
printf '  installed %s module(s)\n' "$(ls -1 "$D"/extra/x8h7_*.ko | wc -l)"
if [ "$rc" -ne 0 ]; then echo "  AN INSTALL FAILED" >&2; exit 2; fi

echo
echo "--- reindexing ---"
depmod -a "$K" 2>&1 | sed 's/^/  /'
bad=0
for p in $(grep -o '^[^:]*x8h7[^:]*:' "$D/modules.dep" | sed 's/:$//'); do
  case "$p" in
    extra/*) ;;
    *) echo "  INDEX POINTS OUTSIDE extra/: $p" >&2; bad=1 ;;
  esac
done
if [ "$bad" -ne 0 ]; then
  echo "  the index does not resolve to what was just written" >&2
  exit 2
fi
printf '  every bridge module resolves under extra/\n'

echo
echo "--- loading ---"
for m in @MODULES@; do
  modprobe "$m" 2>&1 | sed "s/^/  $m: /"
done
printf '  loaded: %s of 9\n' "$(lsmod | grep -c '^x8h7' || true)"

echo
echo "--- provoking traffic so there is something to measure ---"
i=0
while [ "$i" -lt 8 ]; do
  timeout 5 cat /sys/kernel/x8h7_firmware/version >/dev/null 2>&1
  i=$((i + 1))
done

echo
echo "--- the transfer length, which is what says WHICH driver came up ---"
t=$(cat /sys/class/spi_master/spi2/statistics/transfers 2>/dev/null || echo 0)
b=$(cat /sys/class/spi_master/spi2/statistics/bytes 2>/dev/null || echo 0)
if [ "$t" -le 0 ]; then
  echo "  no transfers, so the length cannot be read" >&2
  exit 3
fi
per=$((b / t))
printf '  transfers %s  bytes %s  -> %s bytes per transfer\n' "$t" "$b" "$per"
if [ "@EXPECT@" -ne 0 ] && [ "$per" -ne @EXPECT@ ]; then
  echo "  EXPECTED @EXPECT@ BYTES PER TRANSFER, GOT $per" >&2
  echo "  The counters are cumulative across the driver's life, so a" >&2
  echo "  reload resets them and this average is of the reloaded driver" >&2
  echo "  alone. A wrong value here means the wrong module came up." >&2
  exit 3
fi
echo "  which is the expected exchange size"
"""
    for token, value in (
            ("@BAKROOT@", BAKROOT),
            ("@DEPENDENTS@", " ".join(DEPENDENTS)),
            ("@MODULES@", " ".join(MODULES)),
            ("@FILES@", " ".join(names)),
            ("@EXPECT@", str(int(expect_bytes))),
            ("@FORCE@", "1" if force else "0"),
    ):
        body = body.replace(token, value)
    left = [t for t in ("@BAKROOT@", "@DEPENDENTS@", "@MODULES@", "@FILES@",
                        "@EXPECT@", "@FORCE@") if t in body]
    if left:
        raise RuntimeError("unsubstituted token(s): %s" % ", ".join(left))
    return body


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--host", required=True)
    ap.add_argument("--from", dest="src",
                    help="local directory holding the nine .ko files")
    ap.add_argument("--check", action="store_true",
                    help="report and change nothing")
    ap.add_argument("--expect-bytes", type=int, default=0,
                    help="refuse unless the driver transfers this many bytes")
    ap.add_argument("--force", action="store_true",
                    help="unload even though the link is not answering; the "
                         "unload can then block in the kernel and the board "
                         "needs its power cycled by hand")
    args = ap.parse_args()

    pw = os.environ.get("X8_PASSWORD")
    if not pw:
        print("set X8_PASSWORD", file=sys.stderr)
        return 2

    import m7load

    board = m7load.Board(args.host, pw)
    try:
        if args.check or not args.src:
            out, rc = board.sudo(check_script(), timeout=180)
            print(out.rstrip())
            return 0 if args.check else 2

        src = pathlib.Path(args.src)
        kos = sorted(src.glob("x8h7_*.ko"))
        if len(kos) != 9:
            print("REFUSED: %d module(s) in %s, expected 9. A partial set "
                  "installed beside an old one is how a mixed driver gets "
                  "loaded." % (len(kos), src), file=sys.stderr)
            return 2

        print("staging %d module(s) from %s" % (len(kos), src))
        board.sudo("rm -rf /tmp/x8h7mod && mkdir -p /tmp/x8h7mod")
        for ko in kos:
            with io.open(ko, "rb") as fh:
                blob = fh.read()
            board.put(blob, "/tmp/x8h7mod/" + ko.name, 0o644)
            print("  %-14s %8d  %s" % (ko.name, len(blob),
                                       hashlib.sha256(blob).hexdigest()[:16]))

        out, rc = board.sudo(
            install_script([k.name for k in kos], args.expect_bytes,
                           args.force),
            timeout=600)
        print(out.rstrip())
        print("")
        print("[exit %d]" % rc)
        if rc != 0:
            print("The previous set is under %s and can be put back by "
                  "copying it into extra/ and running depmod." % BAKROOT,
                  file=sys.stderr)
        return rc
    finally:
        board.close()


if __name__ == "__main__":
    sys.exit(main())
