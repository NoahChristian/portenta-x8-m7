#!/usr/bin/env python3
"""Report which build packages this Ubuntu actually has. Runs in WSL2, no root.

SPDX-License-Identifier: MIT

The Yocto reference package list is written for older Ubuntu releases and some
of its names no longer exist - `liblz4-tool` was a transitional package and is
gone, which is how the first install attempt died partway through. Checking the
whole list up front costs nothing and avoids discovering the next casualty one
failed run at a time.
"""

import subprocess
import sys

WANTED = [
    # the Yocto reference set
    "gawk", "wget", "git", "diffstat", "unzip", "texinfo", "gcc",
    "build-essential", "chrpath", "socat", "cpio", "python3", "python3-pip",
    "python3-pexpect", "xz-utils", "debianutils", "iputils-ping",
    "python3-git", "python3-jinja2", "python3-subunit", "mesa-common-dev",
    "zstd", "file", "locales", "libacl1", "curl", "ca-certificates",
    # names that have moved around between releases
    "liblz4-tool", "lz4",
    "libegl1-mesa-dev", "libegl-dev",
    "libsdl1.2-dev", "libsdl2-dev",
    # occasionally needed by LmP recipes
    "rsync", "bzip2", "lzop", "libssl-dev", "bc", "flex", "bison",
    "libelf-dev", "libncurses-dev",
]


def available(pkg):
    """True if apt can install it, i.e. it has a candidate version."""
    try:
        out = subprocess.run(["apt-cache", "policy", pkg],
                             capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.SubprocessError):
        return None
    for line in out.splitlines():
        line = line.strip()
        if line.startswith("Candidate:"):
            cand = line.split(":", 1)[1].strip()
            return cand not in ("(none)", "")
    return False


def main():
    good, bad, unknown = [], [], []
    for pkg in WANTED:
        state = available(pkg)
        if state is True:
            good.append(pkg)
            mark = "ok"
        elif state is False:
            bad.append(pkg)
            mark = "NOT AVAILABLE"
        else:
            unknown.append(pkg)
            mark = "could not check"
        print(f"  {pkg:<22} {mark}")

    print()
    print(f"available: {len(good)}   missing: {len(bad)}   unchecked: {len(unknown)}")
    if bad:
        print()
        print("drop from the install list:")
        print("  " + " ".join(bad))
    print()
    print("install line that should work on this release:")
    print("  sudo apt-get install -y " + " ".join(good))
    return 0


if __name__ == "__main__":
    sys.exit(main())
