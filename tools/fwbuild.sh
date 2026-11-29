#!/bin/bash
# Build the coprocessor bridge firmware. Runs on the build host.
#
# SPDX-License-Identifier: MIT
#
#   fwbuild.sh                 build, then check what came out
#   fwbuild.sh --check-env     report the hazard below and build nothing
#
# WHY THIS IS A SCRIPT IN THIS REPOSITORY RATHER THAN A COMMAND LINE.
#
# The firmware's Makefile names its output with a soft default:
#
#   NAME ?= STM32H747AII6_CM7
#
# `?=` yields to the environment. The build host runs under the Windows
# Subsystem for Linux, which puts the WINDOWS MACHINE NAME into `NAME` for
# every shell it starts. So `make` produced <machine>.bin, <machine>.elf and
# <machine>.hex, and every firmware build on this bench had been doing that.
#
# TWO COSTS, and the second is the one that bites:
#
#   * The machine name travels. Any log, command or documented path quoting
#     the artifact carries a hostname into whatever it is written into, which
#     this bench's rules forbid in committed files.
#   * A later step looking for the intended filename finds nothing. It either
#     fails for a reason that looks unrelated to the build, or picks up a
#     stale file from an earlier run and reports success. The flashing step is
#     exactly such a step.
#
# So NAME is pinned here, and the artifact's name is checked afterwards rather
# than assumed - a pinned variable that silently failed to take would look
# identical to one that worked.
#
# AND THE CLASS IS CHECKED, not just this one variable. Every `?=` default in
# that Makefile is compared against the environment, so the next variable the
# subsystem happens to export is reported instead of being discovered months
# later by its wreckage.
set -uo pipefail

SRC="${FW_SRC:-$HOME/stm32fw}"
OUT="${FW_BUILD:-$HOME/fwb}"

# OUTNAME, NOT NAME. The first version of this script called it NAME, which
# is the very variable the check below looks for in the environment - so the
# check found this script's own assignment and reported that the environment
# set NAME to the right value, on a machine where it sets it to the hostname.
# A check that reads what the script just wrote reports on itself.
OUTNAME=STM32H747AII6_CM7

[ -d "$SRC" ] || { echo "no firmware source at $SRC (set FW_SRC)"; exit 1; }
cd "$SRC"

echo "== soft defaults in the Makefile that the environment could override =="
hazard=0
while IFS= read -r line; do
  var=${line%%[[:space:]]*}
  var=${var%%\?*}
  var=$(printf '%s' "$var" | tr -d ' \t')
  [ -n "$var" ] || continue
  if [ -n "${!var+x}" ]; then
    printf '  %-22s default in Makefile, AND SET IN THE ENVIRONMENT to %s\n' \
      "$var" "$(printf '%s' "${!var}" | head -c 40)"
    hazard=$((hazard + 1))
  else
    printf '  %-22s default in Makefile, not in the environment\n' "$var"
  fi
done < <(grep -hE '^[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\?=' Makefile)
printf '  %d of them would be overridden by this environment\n' "$hazard"
echo "  (each one pinned on the make line below is immune; any OTHER line"
echo "   above is the next instance of this waiting to happen)"

if [ "${1:-}" = "--check-env" ]; then
  exit 0
fi

echo
echo "== building, with the output name pinned =="
rm -rf "$OUT"
# NAME on the make line, which beats both the Makefile's default and the
# environment. BUILDDIR is where the firmware's own README says objects go.
BUILDDIR="$OUT" make -j"$(nproc)" NAME="$OUTNAME" \
  > "$HOME/fwmake.log" 2>&1
rc=$?
echo "  make returned $rc"
if [ "$rc" -ne 0 ]; then
  grep -m5 -iE 'error|No such file' "$HOME/fwmake.log" | sed 's/^/    /'
  exit "$rc"
fi

echo
echo "== what came out, and under what name =="
shopt -s nullglob
wrong=0
for f in ./*.bin ./*.elf ./*.hex; do
  b=$(basename "$f")
  case "$b" in
    "$OUTNAME".*) printf '  %-28s %9s bytes\n' "$b" "$(stat -c %s "$f")" ;;
    *) printf '  UNEXPECTED NAME: %-20s %9s bytes\n' "$b" "$(stat -c %s "$f")"
       wrong=$((wrong + 1)) ;;
  esac
done

echo
if [ ! -f "./$OUTNAME.bin" ]; then
  echo "  FAILED: $OUTNAME.bin was not produced, so the pin did not take."
  exit 1
fi
if [ "$wrong" -ne 0 ]; then
  echo "  FAILED: $wrong artifact(s) carry a name this script did not choose."
  echo "  One of them is probably named after this machine; do not quote it"
  echo "  anywhere and find out which default leaked."
  exit 1
fi
echo "  the only artifacts are the ones named here, so nothing carries the"
echo "  machine's name"

echo
echo "== the version string compiled into it =="
strings "./$OUTNAME.bin" | grep -m1 -E '^[0-9]+\.[0-9]+\.[0-9]+' | sed 's/^/  /'
printf '  sha256 %s\n' "$(sha256sum "./$OUTNAME.bin" | cut -c1-16)"
echo "  (a -dirty suffix means the checkout had uncommitted changes, which"
echo "   also means this binary cannot be matched to a revision later)"

echo
echo "== moving the artifacts out of the checkout =="
# THE MAKEFILE WRITES THEM INTO THE SOURCE DIRECTORY. BUILDDIR only redirects
# object files, so the .bin, .elf and .hex land next to the source and leave
# the checkout dirty - which is how three machine-named files came to be
# sitting in it. Worse, the version string is derived from `git status
# --porcelain`, so artifacts left behind make the NEXT build's version carry
# a `-dirty` suffix and stop being matchable to a revision at all.
mkdir -p "$OUT"
for f in ./"$OUTNAME".bin ./"$OUTNAME".elf ./"$OUTNAME".hex; do
  [ -f "$f" ] || continue
  mv -f "$f" "$OUT"/
  printf '  %s -> %s\n' "$(basename "$f")" "$OUT"
done
left=$(git status --porcelain 2>/dev/null | wc -l)
printf '  the checkout now reports %s modified or untracked file(s)\n' "$left"
if [ "$left" -ne 0 ]; then
  git status --porcelain | sed 's/^/    /'
  echo "  Anything listed will make the next build's version string -dirty."
fi
