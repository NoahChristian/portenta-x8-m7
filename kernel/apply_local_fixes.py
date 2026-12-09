#!/usr/bin/env python3
"""Apply the local fixes a `repo sync` reverts, in the order that works.

SPDX-License-Identifier: MIT

    apply_local_fixes.py --check
    apply_local_fixes.py --mac AA:BB:CC:11:22:33 --pubkey <path>
    apply_local_fixes.py --from 4
    apply_local_fixes.py --only 9,10

Runs on the build host, in the same directory as the scripts it drives.

WHY THIS EXISTS. `docs/bringup_sop.md` lists twelve scripts and the order
they go in, and a person reading that list types twelve commands. Six of
them touch files a `repo sync` reverts, so the list gets retyped after every
sync, and the step that gets skipped is whichever one the reader's eye
jumped. The runbook names this absence as its own gap.

WHAT THIS DOES NOT DO, AND THE RESERVATION IS THE POINT.

It does not decide whether a step was already applied. Steps 3 to 10 exit
0 in `--check` mode whether the change is present or absent, and the two
states are told apart only by the
wording each script prints - "would add" against "already present, would be
replaced", differently phrased in each. A driver that read those strings
would be a control resting on nine separate pieces of prose, and the first
reworded message would make it report a step applied that was not. So the
exit code is what is believed here, with one meaning per value, and the
already-applied question is left where it is answered correctly: inside each
script, every one of which is idempotent and says what it found.

Steps 11 and 12 are the two installers, and their `--check` means something
else: exit 0 when the layer already matches this repository, 1 when it does
not yet. So in check mode a 1 from either is reported as "would install",
not as a failure; in apply mode a 1 still means the install did not take.

It does not take a build-tree location either. Steps 1 to 10 have `~/lmp`
compiled into them, so an option here could not be honored for them. An
option honored for two steps out of twelve would move those two and leave
the other ten silently writing the old tree. Changing the tree root means
changing those scripts.

THE ORDER IS NOT ARBITRARY AND TWO PLACES IN IT ARE LOAD-BEARING.

Step 3 pins the bootloader version before anything touches the bootloader
patch series. Against the newer bootloader the vendor's patches need six
separate repairs; pinned, they apply untouched.

Step 11 replaces the vendor's bridge driver recipe with this repository's
MIT one, `kernel/x8h7_host/`. Until 2026-12-09 step 11 patched the vendor
driver instead, and needed a hand-made patch afterwards; that driver is no
longer built, so neither is the patch.

Step 12 puts the kernel patch and configuration fragments in: the direct
memory access (DMA) burst patch, tracing, the persistent store for oops
logs, and processor speed control.

EXIT CODES

    0   every selected step reached its end state
    1   a step reported a state it did not expect; nothing after it ran
    2   a prerequisite is missing - the build tree, or an argument
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.expanduser("~/lmp/build")
LOCAL_CONF = os.path.join(BUILD, "conf/local.conf")

# The installers: their --check exits 1 for "not installed yet".
INSTALLERS = (11, 12)


class Step(object):
    def __init__(self, n, script, what, layer, checkable, args=None):
        self.n = n
        self.script = script
        self.what = what
        # True where a `repo sync` reverts this step's work. Listed again at
        # the end, because that list is the reason to re-run this at all.
        self.layer = layer
        # False for the two scripts that have no --check. They write when
        # run, so --check must not reach them.
        self.checkable = checkable
        self.args = args or []


def steps(a):
    """The twelve steps, with the arguments this invocation gives them."""
    parallel = []
    # Forward only what was asked for. The build host's thread and job counts
    # belong to the machine it compiled on, so there are no numbers here and
    # omitting them leaves each script's own default in force.
    if a.threads is not None:
        parallel += ["--threads", str(a.threads)]
    if a.jobs is not None:
        parallel += ["--jobs", str(a.jobs)]
    if a.clang_jobs is not None:
        parallel += ["--clang-jobs", str(a.clang_jobs)]

    pin = []
    if a.uboot_version:
        pin += ["--version", a.uboot_version]

    identity = []
    if a.mac:
        identity += ["--mac", a.mac]
    if a.pubkey:
        identity += ["--pubkey", a.pubkey]

    return [
        Step(1, "fix_parallelism.py", "build concurrency",
             False, False, parallel),
        Step(2, "enable_xeno4_feature.py", "the xeno4 machine feature",
             False, False),
        Step(3, "pin_uboot_version.py", "bootloader version pin",
             False, True, pin),
        Step(4, "fix_uboot_config_style.py", "boot image assembly style",
             True, True),
        Step(5, "add_combined_boot_container.py", "combined boot container",
             False, True),
        Step(6, "fix_m7_firmware_toolchain.py", "coprocessor toolchain path",
             True, True),
        Step(7, "fix_xenomai4_source.py", "real-time userspace host",
             True, True),
        Step(8, "add_image_packages.py", "device trees and debug tooling",
             False, True),
        Step(9, "pin_board_identity.py", "hardware address and authorized key",
             True, True, identity),
        Step(10, "hold_m7_firmware.py", "hold the coprocessor reflash",
             False, True),
        Step(11, "install_x8h7_host.py", "the MIT bridge driver recipe",
             True, True),
        Step(12, "install_kernel_extras.py",
             "kernel patch and configuration fragments", True, True),
    ]


def selected(all_steps, a):
    if a.only:
        wanted = set()
        for part in a.only.split(","):
            part = part.strip()
            if not part.isdigit():
                return None, "--only takes step numbers: %r is not one" % part
            wanted.add(int(part))
        unknown = sorted(wanted - set(s.n for s in all_steps))
        if unknown:
            return None, "no such step: %s" % ", ".join(str(u) for u in unknown)
        return [s for s in all_steps if s.n in wanted], None
    return [s for s in all_steps if s.n >= a.from_step], None


def preflight(chosen, a):
    """Refuse before writing anything, not partway through.

    Eight of these steps write files. A missing argument found at step 9
    leaves the tree half changed and the operator deciding whether to re-run
    from the top, so everything knowable in advance is settled here.
    """
    problems = []

    if not os.path.isfile(LOCAL_CONF):
        problems.append(
            "no build configuration at %s - run lmp_build.sh 1 first, or\n"
            "    this is not the build host" % LOCAL_CONF)

    # Step 9 wants its arguments in CHECK MODE TOO. Its --check reports what
    # it would install, so with nothing to install it exits 2, and a dry run
    # that left this to be discovered stopped at step 9 and never looked at
    # 10 or 11 - two thirds of a dry run, reported as a failure of the tree.
    identity = [s for s in chosen if s.n == 9]
    if identity:
        if not (a.mac or a.pubkey) and not a.skip_identity:
            problems.append(
                "step 9 needs --mac and --pubkey, or --skip-identity to say\n"
                "    leaving them out is deliberate. Skipping it silently\n"
                "    builds an image with no authorized key in it, and the\n"
                "    next flash then costs network access to the board.")
        elif a.pubkey and not os.path.isfile(a.pubkey):
            problems.append("step 9: no such public key: %s" % a.pubkey)

    for s in chosen:
        path = os.path.join(HERE, s.script)
        if not os.path.isfile(path):
            problems.append("step %d: %s is not beside this script"
                            % (s.n, s.script))

    return problems


def run(step, check):
    """Run one step, streaming its output. Returns its exit code.

    Standard output is inherited rather than captured, so a step that takes a
    while does not look dead - a scan that was running and looked stopped
    cost this bench a session once already.

    Standard error IS captured, and reprinted here after the step finishes.
    Left inherited, it arrived at the console out of order with this script's
    own buffered output: the first run of this driver printed the reason step
    9 failed BELOW the summary that announced the failure, where an operator
    reading top to bottom does not find it. communicate() reads that pipe to
    end of file, so a step writing more than a pipe buffer cannot wedge here.
    """
    cmd = [sys.executable, os.path.join(HERE, step.script)]
    if check:
        cmd.append("--check")
    cmd += step.args
    print("    %s" % " ".join(cmd[1:]))
    print("    " + "-" * 68)
    sys.stdout.flush()

    proc = subprocess.Popen(cmd, stderr=subprocess.PIPE)
    _, err = proc.communicate()
    if err:
        for line in err.decode("utf-8", "replace").splitlines():
            print("    stderr: %s" % line)
    return proc.returncode


def main():
    ap = argparse.ArgumentParser(
        description="apply the local fixes in order, steps 1 to 12")
    ap.add_argument("--check", action="store_true",
                    help="report what each step would do, change nothing")
    ap.add_argument("--from", dest="from_step", type=int, default=1,
                    metavar="N", help="start at step N (default 1)")
    ap.add_argument("--only", metavar="N[,N...]",
                    help="run just these steps, in order")
    ap.add_argument("--mac", metavar="ADDR",
                    help="step 9: fixed hardware address for the image")
    ap.add_argument("--pubkey", metavar="PATH",
                    help="step 9: public key to install in the image")
    ap.add_argument("--skip-identity", action="store_true",
                    help="step 9: leave the address and key out, deliberately")
    ap.add_argument("--threads", type=int, help="step 1: passed through")
    ap.add_argument("--jobs", type=int, help="step 1: passed through")
    ap.add_argument("--clang-jobs", type=int, dest="clang_jobs",
                    help="step 1: passed through")
    ap.add_argument("--uboot-version", metavar="V",
                    help="step 3: bootloader version to pin")
    a = ap.parse_args()

    all_steps = steps(a)
    chosen, err = selected(all_steps, a)
    if err:
        print(err, file=sys.stderr)
        return 2
    if not chosen:
        print("no steps selected", file=sys.stderr)
        return 2

    problems = preflight(chosen, a)
    if problems:
        print("refusing to start:", file=sys.stderr)
        for p in problems:
            print("  - %s" % p, file=sys.stderr)
        return 2

    mode = "CHECK - nothing is written" if a.check else "APPLY"
    print("=== %s, steps %s" % (mode, ", ".join(str(s.n) for s in chosen)))

    done = []
    skipped = []
    failed = None

    for s in chosen:
        print()
        print("=== step %d: %s (%s)" % (s.n, s.what, s.script))

        if s.n == 9 and a.skip_identity:
            # Named in the summary, because an image with no authorized key
            # in it costs network access to the board at the next flash and
            # that has to be a decision someone can see they took.
            print("    SKIPPED on purpose: --skip-identity. No fixed address")
            print("    and no authorized key go into the image.")
            skipped.append(s)
            continue

        if a.check and not s.checkable:
            # This script has no --check and writes when it runs, so a dry
            # run that called it would modify the tree the operator asked it
            # not to touch.
            print("    NO CHECK MODE. This script has no --check, so it is")
            print("    not run here. It is idempotent and reports what it")
            print("    found, so run it directly when applying.")
            skipped.append(s)
            continue

        rc = run(s, a.check)
        if rc == 0:
            print("    step %d ok" % s.n)
            done.append(s)
        elif rc == 1 and a.check and s.n in INSTALLERS:
            print("    step %d: not installed yet, would install" % s.n)
            done.append(s)
        elif rc == 2:
            print("    step %d: a prerequisite is missing (exit 2)" % s.n)
            failed = (s, rc)
            break
        else:
            print("    step %d: unexpected state (exit %d)" % (s.n, rc))
            failed = (s, rc)
            break

    print()
    print("=== summary")
    print("  completed: %s" % (", ".join(str(s.n) for s in done) or "none"))
    if skipped:
        print("  not run:   %s" % ", ".join(str(s.n) for s in skipped))
    if failed:
        s, rc = failed
        print("  FAILED at step %d (%s), exit %d" % (s.n, s.script, rc))
        after = [x.n for x in chosen if x.n > s.n]
        if after:
            print("  never reached: %s" % ", ".join(str(n) for n in after))
            print("  Fix step %d, then: --from %d" % (s.n, s.n))

    layer = [s for s in done if s.layer]
    if layer and not a.check:
        print()
        print("  A repo sync reverts steps %s. Re-run this after one, and"
              % ", ".join(str(s.n) for s in layer))
        print("  confirm with the two git status commands in the runbook.")

    if failed:
        return 2 if failed[1] == 2 else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
