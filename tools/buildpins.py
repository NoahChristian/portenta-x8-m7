#!/usr/bin/env python3
"""Check that the versions QUICKSTART.md names are the ones the build uses.

SPDX-License-Identifier: MIT

    python tools/buildpins.py             QUICKSTART.md against west.yml and
                                          the workflow's software development
                                          kit (SDK) version; no workspace needed
    python tools/buildpins.py --west      also against what `west list`
                                          resolved, run inside the workspace
    python tools/buildpins.py --selftest  planted disagreements, each refused

Four places carry a version: the QUICKSTART.md table a reader installs from,
west.yml, the SDK version in .github/workflows/ci.yml, and the module
revisions Zephyr's own manifest pins. Nothing links them. Changing one alone
would leave continuous integration green on a version no reader is told to
install, and a reader matching QUICKSTART.md exactly would be building
something continuous integration never compiled.

A PIN THAT CANNOT BE FOUND IS A FAILURE. If the QUICKSTART.md table is
reworded so the pattern below no longer matches, this says so and exits 1;
reporting agreement about values it never read would be a false clean.

Standard library only, so it runs before anything is installed.
"""

import contextlib
import io
import os
import re
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QUICKSTART = os.path.join(REPO, "QUICKSTART.md")
WEST_YML = os.path.join(REPO, "west.yml")
WORKFLOW = os.path.join(REPO, ".github", "workflows", "ci.yml")

SHA = r"`([0-9a-f]{40})`"


def quickstart_pins(text):
    """The pinned values in QUICKSTART.md's Cortex-M7 table, or a reason.

    Returns (pins, missing): pins maps a name to its value, missing lists
    every pin whose row was not found.
    """
    pins, missing = {}, []
    m = re.search(r"^\| Zephyr \| \*\*v[0-9.]+\*\*, " + SHA, text, re.M)
    if m:
        pins["zephyr"] = m.group(1)
    else:
        missing.append("zephyr")
    m = re.search(r"^\| `hal_stm32` / `cmsis` modules \| " + SHA + " / " + SHA,
                  text, re.M)
    if m:
        pins["hal_stm32"], pins["cmsis"] = m.group(1), m.group(2)
    else:
        missing += ["hal_stm32", "cmsis"]
    m = re.search(r"^\| Zephyr software development kit \(SDK\) \| "
                  r"\*\*([0-9][0-9.]*)\*\*", text, re.M)
    if m:
        pins["sdk"] = m.group(1)
    else:
        missing.append("sdk")
    return pins, missing


def west_yml_zephyr(text):
    """The zephyr project's revision in west.yml, or None."""
    m = re.search(r"- name: zephyr\n(?:[ \t]+[^\n]*\n)*?[ \t]+revision:"
                  r"[ \t]*([0-9a-f]{40})", text)
    return m.group(1) if m else None


def workflow_sdk(text):
    """The sdk-version the workflow passes to the setup action, or None."""
    m = re.search(r"^[ \t]+sdk-version:[ \t]*['\"]?([0-9][0-9.]*)['\"]?[ \t]*$",
                  text, re.M)
    return m.group(1) if m else None


def west_revisions(listing):
    """Parse `west list -f "{name} {revision}"` output into a dict."""
    out = {}
    for line in listing.splitlines():
        parts = line.split()
        if len(parts) == 2:
            out[parts[0]] = parts[1]
    return out


def compare(pins, missing, others):
    """One line per check, the agreements included; returns the failures.

    others maps a label to (pin name, value found there or None).
    """
    fails = 0
    for name in missing:
        print("FAIL  QUICKSTART.md: no row found for %s - was the table "
              "reworded?" % name)
        fails += 1
    for label, (name, value) in others.items():
        want = pins.get(name)
        if want is None:
            continue                     # already reported as missing
        if value is None:
            print("FAIL  %s: no %s pin found" % (label, name))
            fails += 1
        elif value != want:
            print("FAIL  %s: %s is %s, QUICKSTART.md says %s"
                  % (label, name, value, want))
            fails += 1
        else:
            print("ok    %s: %s %s" % (label, name, value))
    return fails


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def run(use_west):
    pins, missing = quickstart_pins(read(QUICKSTART))
    others = {
        "west.yml": ("zephyr", west_yml_zephyr(read(WEST_YML))),
        ".github/workflows/ci.yml": ("sdk", workflow_sdk(read(WORKFLOW))),
    }
    if use_west:
        listing = subprocess.run(
            ["west", "list", "-f", "{name} {revision}",
             "zephyr", "hal_stm32", "cmsis"],
            stdin=subprocess.DEVNULL, capture_output=True, text=True)
        if listing.returncode != 0:
            print("FAIL  west list exited %d: %s"
                  % (listing.returncode, listing.stderr.strip()))
            return 1
        got = west_revisions(listing.stdout)
        for name in ("zephyr", "hal_stm32", "cmsis"):
            others["west list " + name] = (name, got.get(name))
    fails = compare(pins, missing, others)
    print("buildpins: %s" % ("%d disagreement(s)" % fails if fails
                             else "every pin agrees with QUICKSTART.md"))
    return 1 if fails else 0


def quiet_compare(pins, missing, others):
    """compare() with its report swallowed, for the planted cases.

    A planted disagreement prints a FAIL line by design, and in a log that
    passed it would read as a failure somebody has to go and explain.
    """
    with contextlib.redirect_stdout(io.StringIO()):
        return compare(pins, missing, others)


def selftest():
    compare = quiet_compare             # noqa: the planted cases print FAIL
    good =("| Zephyr | **v4.5.0**, `%s` |\n"
            "| `hal_stm32` / `cmsis` modules | `%s` / `%s` |\n"
            "| Zephyr software development kit (SDK) | **1.0.1** |\n"
            % ("a" * 40, "b" * 40, "c" * 40))
    yml = ("  projects:\n    - name: zephyr\n      remote: z\n"
           "      revision: %s   # v4.5.0\n" % ("a" * 40))
    wf = "        with:\n          sdk-version: 1.0.1\n"
    checks = []

    pins, missing = quickstart_pins(good)
    checks.append(("all four pins read from the table",
                   not missing and pins == {"zephyr": "a" * 40,
                                            "hal_stm32": "b" * 40,
                                            "cmsis": "c" * 40, "sdk": "1.0.1"}))
    checks.append(("west.yml revision read past other keys",
                   west_yml_zephyr(yml) == "a" * 40))
    checks.append(("workflow sdk-version read", workflow_sdk(wf) == "1.0.1"))
    checks.append(("agreement passes", compare(pins, missing, {
        "w": ("zephyr", "a" * 40), "s": ("sdk", "1.0.1")}) == 0))

    # The cases below exist only to show it still fires.
    checks.append(("a different revision is refused", compare(pins, missing, {
        "w": ("zephyr", "d" * 40)}) == 1))
    checks.append(("a pin absent from the other file is refused",
                   compare(pins, missing, {"w": ("sdk", None)}) == 1))
    reworded = good.replace("| Zephyr |", "| Zephyr RTOS |")
    p2, m2 = quickstart_pins(reworded)
    checks.append(("a reworded QUICKSTART row is a failure, not a pass",
                   m2 == ["zephyr"] and compare(p2, m2, {
                       "w": ("zephyr", "a" * 40)}) == 1))
    checks.append(("an unpinned branch name in west.yml is not read as a pin",
                   west_yml_zephyr(yml.replace("a" * 40, "main")) is None))
    checks.append(("west list output parsed",
                   west_revisions("zephyr %s\nhal_stm32 %s\n"
                                  % ("a" * 40, "b" * 40))
                   == {"zephyr": "a" * 40, "hal_stm32": "b" * 40}))

    failed = [name for name, ok in checks if not ok]
    for name in failed:
        print("FAILED: " + name)
    print("selftest: %d of %d checks passed"
          % (len(checks) - len(failed), len(checks)))
    return 1 if failed else 0


if __name__ == "__main__":
    if "--selftest" in sys.argv[1:]:
        sys.exit(selftest())
    sys.exit(run("--west" in sys.argv[1:]))
