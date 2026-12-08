#!/usr/bin/env python3
"""Sweep the nine core-clock rungs, 480 MHz down to 4, one build each.

SPDX-License-Identifier: MIT

    python tools/rungs.py --host H              every rung, descending
    python tools/rungs.py --host H 240 120      just those, in the order given
    python tools/rungs.py --host H 32 --no-sweep        build, flash, gate
    python tools/rungs.py --host H 32 --sweep-only      sweep what is running
    python tools/rungs.py --selftest

WHAT EACH RUNG COSTS, so the arithmetic is stated rather than discovered:
one build, one signature, one flash of two boots, and a sweep of the ladder at
six link clocks.

WHY IT DESCENDS. The fast rungs are the ones already known to work, so a
failure at 240 is a failure of this script and a failure at 8 is a finding
about the part. Going down, every rung that breaks has a working one behind it
to compare against. Going up, the first failure would be the first rung.

IT STOPS AT THE FIRST RUNG THAT DOES NOT ANSWER, and does not go on to the
next. A sweep against a board whose firmware did not come up produces a table
of refusals that looks like a measurement of a slow link.

AND IT CHECKS THE CLOCK THE IMAGE REPORTS AGAINST THE CLOCK IT ASKED FOR,
before sweeping. The overlay derives the declared frequency from the same two
dividers it programs, so a mismatch means the build did not take the overlay
at all - and the sweep would then write a table named for a clock the part was
not running at.

THE LENGTH AXIS IS GATED INSIDE tools/linktable.py, not here. It refuses to
sweep an image with no recorded pass from tools/linklen.py, so a rung series
cannot quietly become a series of one-length tables - which is what happened
on 2026-12-04, seven rungs deep. Run the gate once, at 64 MHz or above,
before starting a descent.

WHAT THIS SCRIPT NEEDS FROM THE ENVIRONMENT, because none of it may be
written down in a repository:

    X8_PASSWORD   the board login
    X8_KEYS       the directory holding the signing key and the public header
"""
import argparse
import os
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent
TOOLS = HERE

# WHERE THE BUILD HAPPENS. The Zephyr toolchain lives in a Linux subsystem
# distribution on this bench; the Windows-side checkout is reached through
# its /mnt mount. Both are overridable, because a bench that builds natively
# needs no subsystem at all.
WSL = (os.environ.get("X8_WSL") or "wsl -d Ubuntu-22.04").split()
# THE BUILD HOME IS READ FROM THE SUBSYSTEM, not written here. It was a fixed
# path naming one machine's account; `build_home()` asks
# the subsystem for its own `$HOME` the first time a build needs it.
BUILD_HOME = os.environ.get("X8_BUILD_HOME")
ZEPHYR_BASE = os.environ.get("X8_ZEPHYR_BASE")
BUILD_PYTHON = os.environ.get("X8_BUILD_PYTHON")
CROSS = os.environ.get("X8_CROSS_COMPILE", "/usr/bin/arm-none-eabi-")

BOARD = "arduino_portenta_x8/stm32h747xx/m7"

# mhz -> (mul-n, div-p). Seven of the nine share the 960 MHz loop; 4 and 64
# need the 256 MHz one, because 4 would want div-p 240 (past 128) and 64 would
# want div-p 15 (odd, and this output's divider must be 1 or even).
RUNGS = [
    (480, 120, 2),
    (240, 120, 4),
    (120, 120, 8),
    (64, 32, 4),
    (32, 120, 30),
    (24, 120, 40),
    (16, 120, 60),
    (8, 120, 120),
    (4, 32, 64),
]

# EVERY RUNG IS BUILT FROM THE OVERLAY, INCLUDING 480. It was skipped at
# first, on the grounds that the board's own device tree programs the same
# dividers - true, and wrong twice over: the board stops running that image as
# soon as another rung is flashed, and a series in which one member was built
# a different way is a series with one member nobody can reproduce.
ALREADY_RUNNING = None

# WHERE THE LINK IS PARKED, FOR EVERY RUNG IN THE SERIES. linktable.py's own
# default is 25 MHz, which was chosen at a fast core clock, and the park is
# where the length is commanded and where the verb traffic before and after
# the sweep runs. At the 32 MHz rung a 25 MHz bus measured 625 bad check
# fields out of 2090 at the fallback - see
# docs/archive-20261204-byte-words/measured_32MHz.md - so a third of the
# exchanges carrying the length command and the clock read-back were being
# discarded there, and every rung below 32 MHz is slower still.
#
# SO EVERY RUNG PARKS AT THE SLOWEST RATE THE SWEEP DRIVES. Slower is
# monotonically safer on this axis, since the coprocessor gets more cycles per
# word, and the park carries no measurement: each timed point sets its own
# clock and restores this one when it is done. One rate for the whole series
# rather than a table per rung, both because a series whose members were
# parked differently has members that cannot be compared, and because there
# was no measured data below 32 MHz from which such a table could be built.
PARK_HZ = 6300000

# The ladder each rung is swept on. `fine` is linktable.py's nine-length list,
# the fallback to the ceiling; the gate named above is what makes a run of it
# mean nine lengths rather than one.
SWEEP_SIZES = "fine"


def wsl_path(p):
    """A Windows path as the build distribution sees it.

    COMPUTED RATHER THAN WRITTEN DOWN. A literal /mnt/c/Users/<name>/... in
    this file would commit the account name of whoever built it, and it would
    be wrong on every other machine. A path that is already absolute in the
    subsystem's own namespace is handed back unchanged, so a bench whose
    checkout lives inside the distribution needs no translation.
    """
    s = str(p).replace("\\", "/")
    if s.startswith("/"):
        return s
    if len(s) > 1 and s[1] == ":":
        return "/mnt/%s%s" % (s[0].lower(), s[2:])
    return s


def keys_dir():
    """The signing material, from the environment and never from this file.

    REFUSED RATHER THAN DEFAULTED. A default would be a path on one machine,
    and a wrong one silently signs with material the board does not trust -
    which the loader then refuses by name, several minutes into a flash.
    """
    where = os.environ.get("X8_KEYS")
    if not where:
        return None
    return pathlib.Path(where)


def run(argv, **kw):
    print("$ " + " ".join(str(a) for a in argv), flush=True)
    rc = subprocess.call([str(a) for a in argv], **kw)
    print("[rc %d]" % rc, flush=True)
    return rc


def out(argv):
    return subprocess.run([str(a) for a in argv], capture_output=True,
                          text=True).stdout


def build_home():
    """Fill in BUILD_HOME, ZEPHYR_BASE and BUILD_PYTHON, asking the subsystem
    for `$HOME` when X8_BUILD_HOME is not set. Returns None, or a sentence
    saying why the home could not be read. Standard input is closed, so the
    query cannot wait on a terminal."""
    global BUILD_HOME, ZEPHYR_BASE, BUILD_PYTHON
    if not BUILD_HOME:
        r = subprocess.run(WSL + ["--", "bash", "-lc", 'printf %s "$HOME"'],
                           capture_output=True, text=True,
                           stdin=subprocess.DEVNULL)
        home = r.stdout.strip()
        if r.returncode != 0 or not home.startswith("/"):
            return ("could not read $HOME from %s (exit %d); set X8_BUILD_HOME"
                    % (" ".join(WSL), r.returncode))
        BUILD_HOME = home
    ZEPHYR_BASE = ZEPHYR_BASE or BUILD_HOME + "/zephyrproject/zephyr"
    BUILD_PYTHON = BUILD_PYTHON or BUILD_HOME + "/.x8venv/bin/python"
    return None


def build(mhz, mul_n, div_p, scratch):
    """Configure and build this rung, and read the clock back out of the
    generated configuration rather than trusting the command line."""
    why = build_home()
    if why is not None:
        print("  %s" % why, flush=True)
        return None
    d = "%s/x8build/rung%d" % (BUILD_HOME, mhz)
    src = wsl_path(REPO / "m7")
    ovl = src + "/boards/coreclock.overlay"
    root = wsl_path(REPO)
    cfg_log = "%s/rung%d-cfg.log" % (BUILD_HOME, mhz)
    build_log = "%s/rung%d-build.log" % (BUILD_HOME, mhz)
    script = (
        "set -u; export ZEPHYR_BASE=%s; "
        "export ZEPHYR_TOOLCHAIN_VARIANT=cross-compile; "
        "export CROSS_COMPILE=%s; "
        "rm -rf %s; "
        "cmake -GNinja -B %s -S %s "
        "-DBOARD=%s "
        "-DPython3_EXECUTABLE=%s "
        "-DBOARD_ROOT=%s "
        "-DEXTRA_DTC_OVERLAY_FILE=%s "
        "-DDTS_EXTRA_CPPFLAGS='-DCORE_MUL_N=%d;-DCORE_DIV_P=%d' "
        "> %s 2>&1 || { tail -20 %s; exit 1; }; "
        "ninja -C %s > %s 2>&1 || "
        "{ grep -i error %s | head -10; exit 1; }; "
        "grep -m1 CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC %s/zephyr/.config"
        % (ZEPHYR_BASE, CROSS, d, d, src, BOARD, BUILD_PYTHON, root, ovl,
           mul_n, div_p, cfg_log, cfg_log, d, build_log, build_log, d))
    r = subprocess.run(WSL + ["--", "bash", "-lc", script],
                       capture_output=True, text=True)
    print(r.stdout.strip(), flush=True)
    if r.returncode != 0:
        print(r.stderr.strip()[-2000:], flush=True)
        return None
    want = "CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC=%d" % (mhz * 1000000)
    if want not in r.stdout:
        print("  THE BUILD DOES NOT DECLARE %d MHz. Expected %r."
              % (mhz, want), flush=True)
        return None
    print("  the generated configuration declares %d MHz" % mhz, flush=True)
    return d


def flash(mhz, builddir, host, keys, scratch):
    priv = keys / "x8update_private_key.pem"
    pub = keys / "update_pubkey.h"
    raw = scratch / ("rung%d.bin" % mhz)
    signed = scratch / ("rung%d.signed.bin" % mhz)
    with open(raw, "wb") as fh:
        if run(WSL + ["--", "cat", builddir + "/zephyr/zephyr.bin"],
               stdout=fh) != 0:
            return False
    if raw.stat().st_size < 1024:
        print("  the image is too small to be one")
        return False
    print("  image %d bytes" % raw.stat().st_size)

    if run([sys.executable, TOOLS / "imgsign.py", "sign", "--key", priv,
            "--core", "m7", "--in", raw, "--out", signed]) != 0:
        return False
    if run([sys.executable, TOOLS / "imgsign.py", "checksig", "--pub", pub,
            "--core", "m7", "--in", signed]) != 0:
        return False

    m7 = TOOLS / "m7load.py"

    # CONFIRM WHATEVER IS ON TRIAL BEFORE STAGING, because staging refuses
    # while one is - which is the test-and-confirm machinery working, and it
    # has now stopped this sequence twice. A rung that was gated and swept is
    # an image that ran; confirming it is what the gate was for. The return
    # value is ignored on purpose: with nothing on trial there is nothing to
    # confirm and that is not an error.
    run([sys.executable, m7, "confirm", "--host", host])

    if run([sys.executable, m7, "stage", "--host", host, "--image", signed,
            "--pub", pub, "--label", "core clock rung %d MHz" % mhz]) != 0:
        return False
    if run([sys.executable, m7, "flash", "--host", host,
            "--yes-flash"]) != 0:
        return False
    if run([sys.executable, m7, "gate", "--host", host]) != 0:
        print("  re-gating once: a length left behind by an earlier sweep "
              "recovers by fallback")
        if run([sys.executable, m7, "gate", "--host", host]) != 0:
            return False
    # CONFIRMED, OR THE NEXT RUNG CANNOT BE STAGED. Staging refuses while an
    # image is on trial, which is the machinery working - and it stopped this
    # sequence once already.
    if run([sys.executable, m7, "confirm", "--host", host]) != 0:
        return False
    return True


def running_mhz(host):
    """What the part says it is running at, from the link rather than from
    the build."""
    text = out([sys.executable, TOOLS / "x8link.py", "wire", "--host", host])
    for line in text.splitlines():
        if line.startswith("cpu_hz "):
            try:
                return round(int(line.split()[1]) / 1e6)
            except (ValueError, IndexError):
                return None
    return None


def sweep(mhz, host, scratch):
    raw = scratch / ("raw%d.txt" % mhz)
    # --force-results, AND IT IS SAFE ONLY FROM HERE.
    #
    # linktable.py refuses to let a short run replace a longer table, because
    # a one-cell check after a firmware change is a run too and one of them
    # overwrote a thirty-point reference sweep on 2026-12-01. That guard is
    # about NARROW runs, and this driver has none: it always sweeps
    # SWEEP_SIZES, the whole ladder. So a rung that comes back with fewer
    # points than last time is a rung that got WORSE, and its new table is
    # the current truth about it rather than an accident to be protected
    # against - which is exactly what the 24 MHz rung did on 2026-12-04,
    # dropping from 35 points to 29 and leaving the stale table in place.
    # The guard stays in force for anything run by hand.
    return run([sys.executable, TOOLS / "linktable.py", "--host", host,
                "--sizes", SWEEP_SIZES, "--safe-hz", PARK_HZ,
                "--force-results", "--raw", raw],
               cwd=str(REPO)) == 0


def plan_for(want):
    """The rungs to visit, in the order they will be visited."""
    plan = [r for r in RUNGS if not want or r[0] in want]
    if want:
        plan.sort(key=lambda r: want.index(r[0]))
    return plan


def selftest():
    checks = []

    # THE PATH TRANSLATION, which is the whole reason this file can live in
    # the repository. Each case is a shape that has been handed to it.
    checks.append(("a Windows path becomes a subsystem mount",
                   wsl_path("C:\\a\\b") == "/mnt/c/a/b"))
    checks.append(("forward slashes are accepted too",
                   wsl_path("D:/a/b") == "/mnt/d/a/b"))
    checks.append(("the drive letter is lowercased",
                   wsl_path("C:/X") == "/mnt/c/X"))
    checks.append(("a path already in the subsystem is unchanged",
                   wsl_path("/srv/build/x") == "/srv/build/x"))
    # Which answer is right depends on where the checkout lives. A Windows
    # checkout has to reach the subsystem through /mnt; a Linux one, such as
    # continuous integration's, is already in the subsystem's namespace and
    # is handed back unchanged.
    if os.name == "nt":
        checks.append(("and this repository resolves to a mount, with no "
                       "account name written in this file",
                       wsl_path(REPO).startswith("/mnt/")))
    else:
        checks.append(("and this repository, already a Linux path, is "
                       "handed back unchanged",
                       wsl_path(REPO) == str(REPO)))

    # THE ORDER, because descending is a safety property rather than a taste:
    # a failure needs a working rung behind it to compare against.
    checks.append(("the default plan descends",
                   [r[0] for r in plan_for([])]
                   == sorted((r[0] for r in RUNGS), reverse=True)))
    checks.append(("named rungs are visited in the order given",
                   [r[0] for r in plan_for([120, 480])] == [120, 480]))
    checks.append(("a name that is not a rung selects nothing",
                   plan_for([7]) == []))

    # THE PARK, because the default this exists to override is the one that
    # discarded a third of the exchanges at 32 MHz.
    import linktable
    checks.append(("the park is the slowest clock the sweep drives",
                   PARK_HZ == min(linktable.CLOCKS)))
    checks.append(("and it is not linktable's own default",
                   PARK_HZ != linktable.SAFE_HZ))
    checks.append(("the ladder is the nine-length one, not the fallback "
                   "alone",
                   len(linktable.SIZES_FINE) == 9
                   and SWEEP_SIZES == "fine"))
    # WHAT MAKES --force-results SAFE FROM HERE. It is sound only because
    # this driver never sweeps a narrow ladder, so a short result is a rung
    # degrading rather than a one-cell check. If SWEEP_SIZES ever becomes a
    # subset, the flag has to go with it.
    checks.append(("the ladder is never a subset, which is what lets this "
                   "force a shorter table over a longer one",
                   SWEEP_SIZES == "fine"
                   and sorted(linktable.SIZES_FINE)
                   == sorted(set(linktable.SIZES_FINE) | {linktable.FALLBACK})
                   ))

    # EVERY RUNG HAS A DIVIDER PAIR AND NO TWO NAME THE SAME CLOCK.
    checks.append(("every rung carries both dividers",
                   all(len(r) == 3 and all(isinstance(v, int) for v in r)
                       for r in RUNGS)))
    checks.append(("no clock appears twice",
                   len({r[0] for r in RUNGS}) == len(RUNGS)))

    bad = 0
    for name, ok in checks:
        if ok:
            print("  ok        %s" % name)
        else:
            print("  FAILED    %s" % name)
            bad += 1
    print("")
    print("selftest: %d of %d checks passed" % (len(checks) - bad,
                                                len(checks)))
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(
        description="Build, flash and sweep the core-clock rungs.")
    ap.add_argument("--host")
    ap.add_argument("--scratch",
                    help="where images and raw sweep output go. Defaults "
                         "beside the build, never inside the repository")
    ap.add_argument("--no-sweep", action="store_true",
                    help="build, flash and gate; do not sweep")
    ap.add_argument("--sweep-only", action="store_true",
                    help="sweep whatever is already running")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("rungs", nargs="*", type=int,
                    help="core clocks in MHz; the default is all nine, "
                         "descending")
    args = ap.parse_args()

    if args.selftest:
        return selftest()

    if not args.host:
        print("rungs: --host is required", file=sys.stderr)
        return 2
    if not os.environ.get("X8_PASSWORD"):
        print("rungs: set X8_PASSWORD", file=sys.stderr)
        return 2

    keys = keys_dir()
    if keys is None and not args.sweep_only:
        print("rungs: set X8_KEYS to the directory holding "
              "x8update_private_key.pem and update_pubkey.h. It is not "
              "defaulted, because a default would be a path on one machine.",
              file=sys.stderr)
        return 2

    scratch = pathlib.Path(args.scratch) if args.scratch else (
        pathlib.Path(os.environ.get("X8_SCRATCH")
                     or os.path.join(os.path.expanduser("~"), "x8rungs")))
    scratch.mkdir(parents=True, exist_ok=True)

    # SPLIT BECAUSE A RUNG TAKES LONGER THAN ONE COMMAND MAY RUN in some
    # shells: the build and flash are about three minutes and the sweep is
    # several more. Run --no-sweep then --sweep-only for the same rung and the
    # result is identical to running both at once; the clock check happens in
    # each, so a sweep cannot run against a rung that did not come up.
    plan = plan_for(args.rungs)
    if not plan:
        print("rungs: no rung named %s. Known: %s"
              % (args.rungs, ", ".join(str(r[0]) for r in RUNGS)),
              file=sys.stderr)
        return 2

    print("=== %d rung(s): %s"
          % (len(plan), ", ".join("%d" % r[0] for r in plan)), flush=True)
    print("=== images and raw output in %s" % scratch, flush=True)

    done = []
    for mhz, mul_n, div_p in plan:
        print("", flush=True)
        print("=" * 70, flush=True)
        print("=== %d MHz   mul-n %d, div-p %d" % (mhz, mul_n, div_p),
              flush=True)
        print("=" * 70, flush=True)

        if args.sweep_only:
            print("  not flashing: --sweep-only", flush=True)
        elif mhz == ALREADY_RUNNING:
            print("  already flashed and confirmed from the board's own "
                  "device tree, which programs these same dividers",
                  flush=True)
        else:
            d = build(mhz, mul_n, div_p, scratch)
            if d is None:
                print("  STOPPING: the build for %d MHz failed" % mhz)
                break
            if not flash(mhz, d, args.host, keys, scratch):
                print("  STOPPING: %d MHz did not flash and gate" % mhz)
                break

        got = running_mhz(args.host)
        if got != mhz:
            print("  STOPPING: the part reports %r MHz, not %d. Not "
                  "sweeping, because the table would be named for a clock "
                  "it was not running at." % (got, mhz))
            break
        print("  the link answers, and the part reports %d MHz" % mhz,
              flush=True)

        if args.no_sweep:
            done.append(mhz)
            continue

        if not sweep(mhz, args.host, scratch):
            print("  STOPPING: the sweep at %d MHz failed" % mhz)
            break
        done.append(mhz)

    print("", flush=True)
    print("=== rungs completed: %s"
          % (", ".join("%d" % m for m in done) if done else "none"))
    print("=== every point is in sweep_log.csv; one markdown per rung")
    return 0 if len(done) == len(plan) else 1


if __name__ == "__main__":
    sys.exit(main())
