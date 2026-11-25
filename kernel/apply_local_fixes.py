#!/usr/bin/env python3
"""Apply the local fixes a `repo sync` reverts, in the order that works.

SPDX-License-Identifier: MIT

    apply_local_fixes.py --check
    apply_local_fixes.py --mac AA:BB:CC:11:22:33 --pubkey <path>
    apply_local_fixes.py --from 4
    apply_local_fixes.py --only 9,10

Runs on the build host, in the same directory as the scripts it drives.

WHY THIS EXISTS. `docs/bringup_sop.md` lists eleven scripts and the order
they go in, and a person reading that list types eleven commands. Four of
them touch files a `repo sync` reverts, so the list gets retyped after every
sync, and the step that gets skipped is whichever one the reader's eye
jumped. The runbook names this absence as its own gap.

WHAT THIS DOES NOT DO, AND THE RESERVATION IS THE POINT.

It does not decide whether a step was already applied. Every one of the
nine scripts that has a `--check` mode exits 0 in that mode whether the
change is present or absent, and the two states are told apart only by the
wording each script prints - "would add" against "already present, would be
replaced", differently phrased in each. A driver that read those strings
would be a control resting on nine separate pieces of prose, and the first
reworded message would make it report a step applied that was not. So the
exit code is what is believed here, with one meaning per value, and the
already-applied question is left where it is answered correctly: inside each
script, every one of which is idempotent and says what it found.

It does not take a build-tree location either. Nine of the eleven scripts
have `~/lmp` compiled into them, so an option here could not be honored for
them. An option honored for two steps out of eleven would move those two and
leave the other nine silently writing the old tree. Changing the tree root
means changing those scripts.

THE ORDER IS NOT ARBITRARY AND TWO PLACES IN IT ARE LOAD-BEARING.

Step 3 pins the bootloader version before anything touches the bootloader
patch series. Against the newer bootloader the vendor's patches need six
separate repairs; pinned, they apply untouched.

Step 11 edits source that only exists after that recipe has been unpacked,
so it is checked for and reported as blocked rather than run into a bare
"not found". It is also the one step this cannot finish - see below.

EXIT CODES, AND 3 IS NOT A FAILURE.

    0   every selected step reached its end state
    1   a step reported a state it did not expect; nothing after it ran
    2   a prerequisite is missing - the build tree, or an argument
    3   every step that could be completed was, and manual work remains

3 exists because step 11 is two actions and only the first is a script: the
patch still has to be generated from git and added to the recipe. Reporting
0 there would be this project's recurring defect in a new place, a tool
announcing success for a change that is half applied.
"""
import argparse
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.expanduser("~/lmp/build")
LOCAL_CONF = os.path.join(BUILD, "conf/local.conf")

# Step 11 edits this, and it exists only after `bitbake -c unpack x8h7`.
X8H7_SRC = os.path.join(
    BUILD, "tmp-lmp_base/work/portenta_x8-lmp-linux/x8h7/0.1-r1/git",
    "x8h7_drv.c")

UNPACK_HINT = "bitbake -c unpack x8h7"

# After step 11's script runs, these are still owed. The script edits the
# fetched tree; bitbake builds from the recipe, so an edit that is not
# captured as a patch is discarded by the next clean and the driver would
# otherwise report the fix applied when the build will not carry it.
STEP11_REMAINING = [
    "cd <x8h7 source tree> && git diff > \\",
    "    <layer>/recipes-kernel/kernel-modules/x8h7/\\",
    "    0001-validate-the-received-header.patch",
    "add file://0001-validate-the-received-header.patch to SRC_URI in x8h7.bb",
    "bitbake -c clean x8h7 && bitbake x8h7",
]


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
    """The eleven steps, with the arguments this invocation gives them."""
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
        Step(11, "fix_x8h7_header_check.py", "driver validates the header",
             True, True),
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
        description="apply the local fixes in order, steps 1 to 11")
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
    manual = []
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

        if s.n == 11 and not os.path.isfile(X8H7_SRC):
            print("    BLOCKED: the unpacked source is not there yet.")
            print("    %s" % X8H7_SRC)
            print("    Run this first, then re-run with --only 11:")
            print("        %s" % UNPACK_HINT)
            skipped.append(s)
            continue

        rc = run(s, a.check)
        if rc == 0:
            print("    step %d ok" % s.n)
            done.append(s)
            if s.n == 11 and not a.check:
                manual.append(s)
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

    if manual:
        print()
        print("  STEP 11 IS NOT FINISHED. The source is edited; bitbake")
        print("  builds from the recipe, so this is still owed:")
        for line in STEP11_REMAINING:
            print("    %s" % line)

    if failed:
        return 2 if failed[1] == 2 else 1
    if manual:
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
