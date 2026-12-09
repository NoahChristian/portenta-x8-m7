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

**EVERY DIRECTORY BESIDE `extra`, not only the ones this script named.** The
glob was `extra.bak-*` until 2026-12-01, when `--check` found `extra.pre0011`
on the board - a set put there by hand before this script existed, holding
the vendor's 2018 driver, with `modules.dep` resolving the bridge modules to
it. The patched driver was running anyway, because the boot path loads
`extra/x8h7_drv.ko` by absolute path; the index and the running driver
disagreed and nothing reported it.

**AND THE RELOAD USES THE ARGUMENTS THE BOOT PATH USES.** `crc_enable` is
read-only once the module is loaded and `insmod` does not read modprobe.d, so
those arguments live in a drop-in on the vendor's loader unit. A bare
`modprobe` here would bring the driver up with its own defaults - the check
word unchecked and the link clock and exchange length the module picks - so a
reload would run a different link from the one that boots. The arguments are
read out of that drop-in rather than repeated here, so a reload and a boot
cannot come up with different ones.

AND IT VERIFIES BY BEHAVIOR, NOT BY PATH. What distinguishes one exchange
length from another is the length of the transfer the driver performs, and
the controller counts bytes and transfers independently:

    bytes / transfers == the exchange size

The check word is the last four bytes INSIDE the exchange, so the wire
carries the exchange length exactly, check word or not.

THE COUNTERS BELONG TO THE CONTROLLER, NOT THE MODULE. A reload does not
reset them, so their lifetime average mixes every length run since boot: a
reload after a length sweep up to 65536 averaged 1754 bytes on 2026-12-09
while the driver was at 256. The length is therefore read from the
DIFFERENCE across traffic this script provokes itself. `--expect-bytes`
makes it a refusal rather than a line of output to read past.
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

# Load order matters in both directions, for different reasons. x8h7_drv
# exports the symbols the rest use, so every dependent unloads before it; and
# on the way up the driver is loaded separately from these, by absolute path
# and with the boot path's arguments, so this list is the dependents alone.
DEPENDENTS = ("x8h7_ui", "x8h7_h7", "x8h7_can", "x8h7_gpio", "x8h7_rtc",
              "x8h7_pwm", "x8h7_adc", "x8h7_uart")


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
# Across traffic provoked here, not the controller's lifetime: see the
# module docstring, "THE COUNTERS BELONG TO THE CONTROLLER".
S=/sys/class/spi_master/spi2/statistics
t0=$(cat $S/transfers 2>/dev/null || echo 0)
b0=$(cat $S/bytes 2>/dev/null || echo 0)
i=0
while [ "$i" -lt 8 ]; do
  timeout 5 cat /sys/kernel/x8h7_firmware/version >/dev/null 2>&1
  i=$((i + 1))
done
t=$(( $(cat $S/transfers 2>/dev/null || echo 0) - t0 ))
b=$(( $(cat $S/bytes 2>/dev/null || echo 0) - b0 ))
if [ "$t" -gt 0 ]; then
  printf '  %s transfers, %s bytes -> %s bytes per transfer\n' \
    "$t" "$b" "$((b / t))"
else
  echo "  the controller performed no transfers, so there is nothing to divide"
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
echo "--- taking every directory beside extra/ OUT of the search path ---"
# ==========================================================================
# EVERY `extra.*`, NOT ONLY `extra.bak-*`.
# ==========================================================================
#
# depmod indexes every directory under /lib/modules/<release>, so any name
# beside `extra` holding a second copy of these nine modules puts the choice
# of driver in the hands of directory iteration order.
#
# FOUND 2026-12-01 BY RUNNING --check. This board carried `extra.pre0011`,
# written by hand before this script existed and holding the vendor's 2018
# driver, and `modules.dep` resolved the bridge modules to it. The glob here
# matched only `extra.bak-*`, so the relocation above would have left it in
# place, and the index check below would then have refused - after the
# unload and the install, with no module loaded and the link down.
#
# The boot path loads `extra/x8h7_drv.ko` by absolute path, which is why the
# patched driver was running while the index pointed at the vendor's.
mkdir -p "$BAK"
moved=0
for d in "$D"/extra.*; do
  [ -d "$d" ] || continue
  mv "$d" "$BAK/$(basename "$d")" && moved=$((moved + 1))
done
printf '  relocated %s stale set(s) to %s\n' "$moved" "$BAK"
left=$(ls -d "$D"/extra.* 2>/dev/null | wc -l)
if [ "$left" -ne 0 ]; then
  echo "  $left DIRECTORIES REMAIN BESIDE extra/ IN THE SEARCH PATH" >&2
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
loaded=$(lsmod | grep -c '^x8h7' || true)
if [ "$loaded" -eq 0 ]; then
  # NOTHING TO UNLOAD MEANS NOTHING TO WAIT ON. The check below guards the
  # unload, so with no module loaded it is asking about a step that will be
  # skipped - and refusing there would block the one install that carries no
  # risk at all, which is the install that puts a driver back after there was
  # none. Reached on 2026-12-01, when a reset during the load step left the
  # board with nine empty files and no bridge driver.
  echo "  nothing is loaded, so there is nothing to unload and this install"
  echo "  does not need the link"
else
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
echo "--- flushing to disk before anything else runs ---"
# ==========================================================================
# WHY A sync BELONGS BETWEEN THE INSTALL AND THE LOAD.
# ==========================================================================
#
# On 2026-12-01 the board reset during the load step below. Afterwards the
# module directory held nine names and every one of them was ZERO BYTES, and
# so was the set copied aside seconds earlier. That is what delayed
# allocation leaves behind: the names reach the journal while the data blocks
# were never allocated, so the files exist and are empty. `insmod` then
# reports `Invalid parameters`, because a zero-byte file is not an ELF
# object, and the board had no bridge driver at all - including after a
# reboot, because what is on disk is what boots.
#
# This does not stop the board resetting. It stops a reset from taking the
# installed modules with it.
sync
echo "  done"

echo
echo "--- checking what landed, by digest ---"
# COUNTING FILES CANNOT SEE THIS. The count above was nine both times, and
# nine empty files satisfy it. A digest is a statement about the contents.
bad=0
for f in @FILES@; do
  a=$(sha256sum "$STAGE/$f" 2>/dev/null | cut -d' ' -f1)
  b=$(sha256sum "$D/extra/$f" 2>/dev/null | cut -d' ' -f1)
  if [ -n "$a" ] && [ "$a" = "$b" ]; then
    printf '  %-14s %s\n' "$f" "$(echo "$a" | cut -c1-16)"
  else
    printf '  %-14s STAGED %s INSTALLED %s\n' "$f" "${a:-unreadable}" \
      "${b:-unreadable}" >&2
    bad=$((bad + 1))
  fi
done
if [ "$bad" -ne 0 ]; then
  echo "  $bad module(s) did not land intact - loading none of them" >&2
  exit 2
fi
printf '  all %s match what was staged\n' "$(echo @FILES@ | wc -w)"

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
echo "--- the load-time arguments the boot path uses ---"
# ==========================================================================
# A RELOAD WITHOUT THESE BRINGS UP A DIFFERENT DRIVER THAN THE ONE THAT
# BOOTS.
# ==========================================================================
#
# `crc_enable` is read-only once the module is loaded, so the check field is
# on only because whoever loads it says so - and the vendor's loader uses
# `insmod`, which does not read modprobe.d, so the arguments live in a
# systemd drop-in instead. A bare `modprobe x8h7_drv` here comes up with the
# module's own defaults for the check word, link clock and exchange length,
# which is a different link from the one that boots.
#
# READ OUT OF THAT FILE, NEVER REPEATED HERE, so a reload and a boot cannot
# come up with different arguments. Only `ExecStartPre` lines are considered:
# the file explains itself at length and its prose names `x8h7_drv.ko` too.
DROPIN=/etc/systemd/system/stm32h7-program.service.d/x8h7-params.conf
ARGS=""
if [ -f "$DROPIN" ]; then
  ARGS=$(grep '^ExecStartPre=' "$DROPIN" 2>/dev/null \
         | grep 'x8h7_drv\.ko' \
         | sed -e 's/.*x8h7_drv\.ko[[:space:]]*//' -e "s/'.*$//" \
         | head -1)
fi
printf '  %s\n' "$DROPIN"
printf '  arguments: %s\n' "${ARGS:-NONE FOUND}"
if [ -z "$ARGS" ] && [ "@FORCE@" -eq 0 ]; then
  echo "  REFUSING: with no arguments this reload would load the module" >&2
  echo "  with its own defaults, a different link from the one that" >&2
  echo "  boots. Pass --force to load anyway." >&2
  exit 2
fi

echo
echo "--- loading ---"
# The driver by absolute path with those arguments, which is exactly what the
# boot path does; the dependents by name, which resolves under extra/ because
# the index check above refused anything else.
insmod "$D/extra/x8h7_drv.ko" $ARGS 2>&1 | sed 's/^/  x8h7_drv: /'
for m in @DEPENDENTS@; do
  modprobe "$m" 2>&1 | sed "s/^/  $m: /"
done
printf '  loaded: %s of 9\n' "$(lsmod | grep -c '^x8h7' || true)"
echo "--- the arguments as the loaded module reports them ---"
for f in crc_enable link_hz exchange_bytes; do
  printf '  %s=' "$f"
  cat "/sys/module/x8h7_drv/parameters/$f" 2>/dev/null || echo "ABSENT"
done

echo
echo "--- the transfer length, which is what says WHICH driver came up ---"
# Read across traffic provoked here, as a difference: the counters belong to
# the controller and survive a reload (module docstring). `--expect-bytes` is
# the exchange length, and the wire carries exactly that, because the check
# word is inside the exchange.
S=/sys/class/spi_master/spi2/statistics
t0=$(cat $S/transfers 2>/dev/null || echo 0)
b0=$(cat $S/bytes 2>/dev/null || echo 0)
i=0
while [ "$i" -lt 8 ]; do
  timeout 5 cat /sys/kernel/x8h7_firmware/version >/dev/null 2>&1
  i=$((i + 1))
done
t=$(( $(cat $S/transfers 2>/dev/null || echo 0) - t0 ))
b=$(( $(cat $S/bytes 2>/dev/null || echo 0) - b0 ))
if [ "$t" -le 0 ]; then
  echo "  no transfers across the provoked traffic, so the length cannot be read" >&2
  exit 3
fi
per=$((b / t))
want=@EXPECT@
printf '  %s transfers, %s bytes -> %s bytes per transfer\n' "$t" "$b" "$per"
if [ "$want" -ne 0 ] && [ "$per" -ne "$want" ]; then
  echo "  EXPECTED $want BYTES PER TRANSFER, GOT $per" >&2
  echo "  A wrong value here means the wrong module came up, or it is" >&2
  echo "  running a different exchange length from the one expected." >&2
  exit 3
fi
echo "  which is the expected exchange size"
"""
    for token, value in (
            ("@BAKROOT@", BAKROOT),
            ("@DEPENDENTS@", " ".join(DEPENDENTS)),
            ("@FILES@", " ".join(names)),
            ("@EXPECT@", str(int(expect_bytes))),
            ("@FORCE@", "1" if force else "0"),
    ):
        body = body.replace(token, value)
    left = [t for t in ("@BAKROOT@", "@DEPENDENTS@", "@FILES@",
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
