#!/bin/bash
# Install the build dependencies. Runs in WSL2 and NEEDS A PASSWORD.
#
# SPDX-License-Identifier: MIT
#
# RUN THIS FROM AN INTERACTIVE TERMINAL:
#
#     wsl -d Ubuntu
#     ~/lmp/lmp_setup.sh
#
# Piping it through a non-interactive shell makes sudo print its prompt into a
# stream nobody is typing into, wait, and exit with `sudo: timed out`. That is
# exactly how the first attempt failed.
#
# WHY THE PACKAGE LIST IS NOT THE YOCTO REFERENCE LIST. The reference list is
# written for older Ubuntu releases and `liblz4-tool` no longer exists - it was
# a transitional package and has been dropped. One unavailable name aborts the
# whole `apt-get install`, so the second attempt died having installed nothing.
#
# Every name below was checked against this release by `kernel/check_pkgs.py`
# before being put here, rather than discovered one failed run at a time. The
# list also gained what the kernel build itself needs - flex, bison, bc, the
# elf and ncurses headers - which the reference list does not mention because
# it predates building kernels this way.

set -euo pipefail

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ) installing build dependencies"
echo "This will ask for your password."
echo

sudo DEBIAN_FRONTEND=noninteractive apt-get update -qq

sudo DEBIAN_FRONTEND=noninteractive apt-get install -y \
	gawk wget git diffstat unzip texinfo gcc g++ build-essential \
	chrpath socat cpio python3 python3-pip python3-pexpect python3-git \
	python3-jinja2 python3-subunit xz-utils zstd lz4 lzop bzip2 rsync \
	debianutils iputils-ping mesa-common-dev libegl1-mesa-dev \
	file locales libacl1 curl ca-certificates \
	bc flex bison libssl-dev libelf-dev libncurses-dev

sudo locale-gen en_US.UTF-8 || true

echo
echo "=== verifying, rather than assuming"
missing=0
for tool in git python3 gcc g++ make chrpath diffstat gawk wget cpio unzip \
	    rsync bzip2 xz zstd lz4 file socat makeinfo bc flex bison; do
	if command -v "$tool" > /dev/null 2>&1; then
		printf '  %-10s present\n' "$tool"
	else
		printf '  %-10s STILL MISSING\n' "$tool"
		missing=$((missing + 1))
	fi
done

echo
if [ "$missing" -gt 0 ]; then
	echo "$missing still missing - the build would fail partway through."
	exit 1
fi

echo "All present. The build is ready to start."
