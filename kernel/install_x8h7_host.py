#!/usr/bin/env python3
"""Put this repository's MIT bridge driver into the layer the image builds from.

SPDX-License-Identifier: MIT

    python3 kernel/install_x8h7_host.py            install, then verify
    python3 kernel/install_x8h7_host.py --check    verify only

Runs in the image build's distribution. The layer is X8H7_LAYER, default
~/lmp/layers/meta-partner-arduino.

The recipe replaces the layer's recipes-kernel/kernel-modules/x8h7.bb, and
every file its SRC_URI names is copied into recipes-kernel/kernel-modules/x8h7/
beside it. The vendor recipe is kept once as x8h7.bb.vendor-or-previous.

Patches left in that directory by the earlier patch installer are moved
aside: they belong to the vendor driver, and this recipe names none of them.

Exit 0 when the layer matches this repository, 1 when it does not.
"""

import argparse
import hashlib
import os
import pathlib
import re
import shutil
import sys

HERE = pathlib.Path(__file__).resolve().parent
SRC_DIR = HERE / "x8h7_host"
RECIPE = SRC_DIR / "x8h7.bb"

RECIPE_REL = pathlib.Path("recipes-kernel/kernel-modules/x8h7.bb")
FILES_REL = pathlib.Path("recipes-kernel/kernel-modules/x8h7")

DEFAULT_LAYER = os.environ.get(
    "X8H7_LAYER",
    str(pathlib.Path.home() / "lmp" / "layers" / "meta-partner-arduino"))


def sha(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()[:16]


def named_files():
    """Every file:// the recipe's SRC_URI names, in order."""
    text = RECIPE.read_text(encoding="utf-8")
    names = re.findall(r"file://([\w./-]+)", text)
    if not names:
        raise SystemExit("no file:// entries in %s" % RECIPE)
    missing = [n for n in names if not (SRC_DIR / n).is_file()]
    if missing:
        raise SystemExit("named by the recipe but absent here: %s"
                         % " ".join(missing))
    return names


def check(layer):
    """Count the differences between the layer and this repository."""
    layer = pathlib.Path(layer)
    bad = 0
    recipe = layer / RECIPE_REL
    if not recipe.is_file() or sha(recipe) != sha(RECIPE):
        print("  DIFFERS  %s" % RECIPE_REL)
        bad += 1
    else:
        print("  same     %s" % RECIPE_REL)
    for n in named_files():
        there = layer / FILES_REL / n
        if not there.is_file() or sha(there) != sha(SRC_DIR / n):
            print("  DIFFERS  %s" % (FILES_REL / n))
            bad += 1
        else:
            print("  same     %s  %s" % (sha(there), n))
    stray = sorted((layer / FILES_REL).glob("*.patch"))
    for p in stray:
        print("  STRAY    %s" % (FILES_REL / p.name))
        bad += 1
    return bad


def install(layer):
    layer = pathlib.Path(layer)
    recipe = layer / RECIPE_REL
    files = layer / FILES_REL
    if not recipe.parent.is_dir():
        raise SystemExit("no %s in %s - is X8H7_LAYER right?"
                         % (RECIPE_REL.parent, layer))
    files.mkdir(parents=True, exist_ok=True)

    stray = sorted(files.glob("*.patch"))
    if stray:
        aside = files.parent / "x8h7-vendor-patches"
        aside.mkdir(exist_ok=True)
        for p in stray:
            shutil.move(str(p), str(aside / p.name))
        print("  moved %d vendor patch(es) to %s" % (len(stray), aside))

    for n in named_files():
        shutil.copy2(SRC_DIR / n, files / n)
        print("  installed %s" % n)

    if recipe.is_file() and sha(recipe) != sha(RECIPE):
        backup = recipe.with_suffix(".bb.vendor-or-previous")
        if not backup.exists():
            shutil.copy2(recipe, backup)
            print("  kept the previous recipe as %s" % backup.name)
    shutil.copy2(RECIPE, recipe)
    print("  recipe written from this repository")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--layer", default=DEFAULT_LAYER)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    if not args.check:
        install(args.layer)
    bad = check(args.layer)
    print("%d difference(s)" % bad)
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
