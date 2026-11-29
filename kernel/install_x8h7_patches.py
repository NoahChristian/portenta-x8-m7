#!/usr/bin/env python3
"""Install this repository's x8h7 patch series into the build tree.

SPDX-License-Identifier: MIT

    install_x8h7_patches.py                   install, then verify
    install_x8h7_patches.py --check           verify only, change nothing
    install_x8h7_patches.py --revert          take our changes back out
    install_x8h7_patches.py --clean-backups   remove the .bak-* litter
    install_x8h7_patches.py --selftest        no build tree needed

WHY THIS EXISTS, AND IT IS THE ONLY REASON WORTH GIVING. The six patches and
the modified recipe lived in the vendor layer's working tree and NOWHERE ELSE
- not in this repository, not in any commit, not in a backup. The layer is a
`repo`-managed checkout, so a sync would have discarded all of it, and the
machine holding it is the single copy.

That is the shape this bench has a standing rule about: a change made in
somebody else's checkout is invisible from where the work is being done, and
it silently decides what every build produces. The other three edits this
project makes to that layer each already have a script here that reproduces
them. The driver series was the one that did not, so it is the one that could
be lost.

WHAT IT DOES NOT DO. It does not commit anything in the vendor layer. The
layer stays a vendor checkout whose modifications are reproducible from here,
which is the same arrangement as `pin_board_identity.py` and
`fix_m7_firmware_toolchain.py`.

THE ORDER OF SRC_URI IS THE ORDER THE PATCHES WERE GENERATED IN, and each was
generated against the tree with its predecessors applied. Reordering them
makes later ones fail to apply, so the numeric order is load-bearing rather
than decorative.
"""

import argparse
import difflib
import hashlib
import os
import pathlib
import re
import shutil
import sys

HERE = pathlib.Path(__file__).resolve().parent
SERIES_DIR = HERE / "x8h7"

# The recipe this series belongs to, relative to the layer root.
RECIPE_REL = pathlib.Path("recipes-kernel/kernel-modules/x8h7.bb")
PATCHDIR_REL = pathlib.Path("recipes-kernel/kernel-modules/x8h7")

DEFAULT_LAYER = os.environ.get(
    "X8H7_LAYER",
    str(pathlib.Path.home() / "lmp" / "layers" / "meta-partner-arduino"))


def series():
    """The patch files, in numeric order, which is the order they apply in."""
    found = sorted(SERIES_DIR.glob("[0-9][0-9][0-9][0-9]-*.patch"))
    if not found:
        raise SystemExit("no patches in %s - nothing to install" % SERIES_DIR)
    numbers = [p.name[:4] for p in found]
    if len(set(numbers)) != len(numbers):
        raise SystemExit("two patches share a number: %s" % " ".join(numbers))
    expected = ["%04d" % (i + 1) for i in range(len(found))]
    if numbers != expected:
        # A GAP IS A FAILURE, NOT A WARNING. A missing number means a patch
        # was removed without renumbering, and the ones after it were
        # generated against a tree that included it, so they will not apply.
        raise SystemExit(
            "the series is numbered %s but should be %s - a gap means a patch\n"
            "  was dropped without regenerating the ones after it"
            % (" ".join(numbers), " ".join(expected)))
    return found


def sha(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()[:16]


def src_uri_names(text):
    """The patch filenames SRC_URI names, in the order it names them."""
    block = re.search(r'^SRC_URI\s*=\s*"(.*?)^"', text, re.S | re.M)
    if not block:
        return []
    return re.findall(r'file://(\S+\.patch)', block.group(1))


def check(layer, verbose=True):
    """Prove the build tree holds exactly this series, and say so either way.

    Returns the number of problems. Zero is the only pass; the function
    prints one line per patch INCLUDING the ones that are fine, because a
    sweep read selectively is not a sweep and the lines that say "same" are
    what show the file was compared at all.
    """
    layer = pathlib.Path(layer)
    recipe = layer / RECIPE_REL
    patchdir = layer / PATCHDIR_REL
    problems = 0

    if not recipe.exists():
        print("  NO RECIPE at %s" % recipe)
        return 1

    text = recipe.read_text(encoding="utf-8", errors="replace")
    named = src_uri_names(text)
    ours = [p.name for p in series()]

    for p in series():
        there = patchdir / p.name
        if not there.exists():
            print("  MISSING from the build tree   %s" % p.name)
            problems += 1
        elif sha(there) != sha(p):
            print("  DIFFERS from this repository  %s" % p.name)
            print("      repository %s   build tree %s" % (sha(p), sha(there)))
            problems += 1
        elif p.name not in named:
            print("  present but NOT IN SRC_URI    %s" % p.name)
            problems += 1
        else:
            print("  same, and built               %s  %s" % (sha(p), p.name))

    for n in named:
        if n not in ours:
            print("  in SRC_URI but NOT IN THIS REPOSITORY   %s" % n)
            problems += 1

    if named and named != [n for n in ours if n in named]:
        print("  SRC_URI ORDER DIFFERS from the numeric order of the series,")
        print("  which breaks the patches generated against their predecessors")
        problems += 1

    return problems


def install(layer):
    layer = pathlib.Path(layer)
    recipe = layer / RECIPE_REL
    patchdir = layer / PATCHDIR_REL
    if not recipe.exists():
        raise SystemExit("no recipe at %s - is X8H7_LAYER right?" % recipe)

    patchdir.mkdir(parents=True, exist_ok=True)
    for p in series():
        shutil.copy2(p, patchdir / p.name)
        print("  installed %s" % p.name)

    # The recipe is rewritten from this repository's copy rather than patched
    # in place, so the result does not depend on what was there before. The
    # copy here is the recipe as the working build uses it, vendor text plus
    # our SRC_URI lines and the annotation about the revision.
    ours = SERIES_DIR / "x8h7.bb"
    if not ours.exists():
        raise SystemExit("no x8h7.bb in %s" % SERIES_DIR)
    if sha(ours) != sha(recipe):
        backup = recipe.with_suffix(".bb.vendor-or-previous")
        if not backup.exists():
            shutil.copy2(recipe, backup)
            print("  kept the previous recipe as %s" % backup.name)
        shutil.copy2(ours, recipe)
        print("  recipe written from this repository")
    else:
        print("  recipe already matches this repository")


def revert(layer):
    """Take our changes out, leaving the layer as its own checkout has it.

    Deliberately uses git rather than the kept copy: the kept copy is only as
    good as whatever was there when it was made, and the layer is a checkout
    that knows its own content.
    """
    layer = pathlib.Path(layer)
    patchdir = layer / PATCHDIR_REL
    if patchdir.exists():
        shutil.rmtree(patchdir)
        print("  removed %s" % patchdir)
    print("  now restore the recipe from the layer's own history:")
    print("    git -C %s checkout -- %s" % (layer, RECIPE_REL))
    print("  (not done here, because this script does not run git in a")
    print("   checkout it does not own)")


def clean_backups(layer):
    """Remove the .bak-* files this project left in the vendor layer.

    Ten of them had accumulated beside one recipe. Each was a sensible
    precaution at the time and none of them is a record of anything now that
    the series is tracked here - and litter in somebody else's checkout is
    exactly what makes a modification hard to see.
    """
    import subprocess
    layer = pathlib.Path(layer)
    found = sorted(layer.rglob("*.bak-*"))
    if not found:
        print("  no backup files")
        return

    # ONLY FILES THE LAYER DOES NOT TRACK. Everything matching that pattern
    # here was left by this project, but the pattern itself is not proof of
    # that, and this is a deletion inside a checkout we do not own. Asking
    # git which files it knows about turns the assumption into a check.
    try:
        tracked = set(subprocess.run(
            ["git", "-C", str(layer), "ls-files"],
            capture_output=True, text=True, check=True).stdout.split())
    except Exception as exc:                                    # noqa: BLE001
        print("  REFUSING: cannot ask git what this layer tracks (%s)" % exc)
        print("  Without that, deleting here would be guesswork.")
        return

    gone = kept = 0
    for p in found:
        rel = p.relative_to(layer).as_posix()
        if rel in tracked:
            print("  KEEPING, the layer tracks it   %s" % rel)
            kept += 1
            continue
        print("  removing   %s" % rel)
        p.unlink()
        gone += 1
    print("  %d removed, %d kept" % (gone, kept))
    if gone:
        print("  Nothing is lost: the vendor original of each tracked file is")
        print("  in the layer's own history, and every intermediate state of")
        print("  the recipe is reconstructible from the series in this")
        print("  repository.")


def selftest():
    """Cases that need no build tree. Several exist only to show it refuses."""
    cases = []

    def case(name, got, want):
        cases.append((name, got == want, got, want))

    text = ('SRC_URI = " \\\n'
            '    git://example.invalid/x.git \\\n'
            '    file://0001-a.patch \\\n'
            '    file://0002-b.patch \\\n'
            '"\n')
    case("names read in order", src_uri_names(text),
         ["0001-a.patch", "0002-b.patch"])
    case("no SRC_URI gives nothing", src_uri_names("PV = 1\n"), [])
    case("a non-patch entry is not counted",
         src_uri_names('SRC_URI = " \\\n    file://x.conf \\\n"\n'), [])
    # Shown refusing: a file:// line that is not a patch, and an empty block.
    case("empty block", src_uri_names('SRC_URI = " \\\n"\n'), [])

    fails = 0
    for name, ok, got, want in cases:
        if not ok:
            print("selftest FAIL: %s - got %r want %r" % (name, got, want))
            fails += 1
    print("# %d case(s), %d failure(s)" % (len(cases), fails))

    # And the numbering guard, which is the one that can lose work. It is
    # exercised against a temporary directory so the real series is untouched.
    import tempfile
    global SERIES_DIR
    keep = SERIES_DIR
    try:
        for names, should_pass in ((["0001-a.patch", "0002-b.patch"], True),
                                   (["0001-a.patch", "0003-c.patch"], False),
                                   (["0002-b.patch"], False)):
            with tempfile.TemporaryDirectory() as d:
                SERIES_DIR = pathlib.Path(d)
                for n in names:
                    (SERIES_DIR / n).write_text("x")
                try:
                    series()
                    passed = True
                except SystemExit:
                    passed = False
            if passed != should_pass:
                print("selftest FAIL: numbering %s should %s"
                      % (names, "pass" if should_pass else "be refused"))
                fails += 1
    finally:
        SERIES_DIR = keep
    print("# numbering guard checked in both directions")
    print("# RESULT %s" % ("pass" if fails == 0 else "FAIL"))
    return 0 if fails == 0 else 1


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--layer", default=DEFAULT_LAYER,
                    help="the vendor layer to install into (X8H7_LAYER)")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--revert", action="store_true")
    ap.add_argument("--clean-backups", action="store_true")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)

    if a.selftest:
        return selftest()

    print("series in this repository: %d patch(es)" % len(series()))
    for p in series():
        print("  %s  %s" % (sha(p), p.name))
    print("layer: %s" % a.layer)
    print("")

    if a.revert:
        revert(a.layer)
        return 0
    if a.clean_backups:
        clean_backups(a.layer)
        return 0
    if not a.check:
        print("installing:")
        install(a.layer)
        print("")

    print("checking the build tree against this repository:")
    problems = check(a.layer)
    print("")
    if problems:
        print("%d problem(s). The build tree and this repository disagree, so"
              % problems)
        print("whatever is built is not what is recorded here.")
        return 1
    print("the build tree holds exactly this series, in this order")
    return 0


if __name__ == "__main__":
    sys.exit(main())
