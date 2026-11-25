#!/bin/bash
# Bootstrap Ubuntu 22.04 as the build host. Runs AS ROOT in the fresh distro.
#
# SPDX-License-Identifier: MIT
#
# WHY A SECOND DISTRO. A current distribution ships Python 3.14, and the
# BitBake that LmP's kirkstone release pins is from 2022. Python 3.14 changed
# the default multiprocessing start method, and fixing that only revealed the
# next incompatibility - deprecated `re.sub` positional arguments, a resource
# tracker dying, parser workers vanishing with no traceback. Three patches in
# and the end was not in sight.
#
# Kirkstone's supported hosts are Ubuntu 18.04 to 22.04 with Python 3.8 to
# 3.10. Using one is not a workaround; patching a build tool to run on an
# interpreter five years newer than itself was the workaround.
#
# BITBAKE REFUSES TO RUN AS ROOT, which is why this creates a user rather than
# building in the root account.
#
# PASSWORDLESS SUDO IS SET FOR THAT USER, and that is a real choice worth
# naming: it means anything running in this distro can become root without a
# prompt. It is set because every alternative needs somebody to type a
# password into a shell that cannot show a prompt, which has already cost two
# failed attempts. To undo it:
#
#     sudo rm /etc/sudoers.d/90-builder-nopasswd
#
# and set a password with `sudo passwd builder`.
#
# IT IS NARROWED TO THE PACKAGE MANAGER, because "this distro exists only to
# compile an image" is true of its purpose and false of its reach. This is a
# Windows Subsystem for Linux distribution, where the Windows drives are
# mounted at /mnt/c by default - so root in here is read and write access to
# the entire Windows user profile, not just to this build tree. And what it
# builds is a Yocto image assembled from dozens of third-party layer
# repositories, every one of which runs its own recipe code as this user at
# build time. A general grant puts each of those one `sudo` away from the
# documents on the host.
#
# The privileged step this script actually needs is installing packages, so
# that is all it is given. Add a command here if a later step needs one;
# widening it back to ALL should be a decision rather than a default.
#
# TWO THINGS THAT MAKE THIS HOLD, both checked on the live distro rather than
# reasoned about:
#
#   - The account is created in the `sudo` group, and /etc/sudoers grants that
#     group `ALL=(ALL:ALL) ALL`. That path is unusable because the account's
#     password is LOCKED (`passwd -S builder` reports `L`), and a locked
#     password cannot authenticate. So the narrowed rule above is the only
#     working route to root. Note what re-opens the general one: running
#     `passwd builder` from the undo note above unlocks the account, and the
#     group rule then applies immediately.
#   - None of this obstructs a person, which is why it costs nothing. Root in
#     a Windows Subsystem for Linux distribution is one flag away -
#     `wsl -d <distro> -u root` - with no password at any point. The grant
#     exists for UNATTENDED code running as this user, and that is the only
#     thing it was ever protecting against.

set -euo pipefail

USERNAME="${USERNAME:-builder}"

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ) bootstrapping $(. /etc/os-release; echo "$PRETTY_NAME")"
echo "python3 is $(python3 --version 2>&1)"

if id "$USERNAME" > /dev/null 2>&1; then
	echo "--- user $USERNAME already exists"
else
	echo "--- creating user $USERNAME"
	useradd -m -s /bin/bash -G sudo "$USERNAME"
fi

echo "--- passwordless sudo for $USERNAME, package manager only (see the top of this file)"
# SETENV is required, not decorative: lmp_setup.sh runs
# `sudo DEBIAN_FRONTEND=noninteractive apt-get ...`, and a command-restricted
# rule without SETENV refuses a leading environment assignment outright. The
# narrowed rule was tested against that exact command line rather than
# assumed to work - a narrowing that breaks the build gets reverted wholesale,
# which would leave the general grant back in place.
printf '%s ALL=(ALL) NOPASSWD:SETENV: /usr/bin/apt-get, /usr/bin/apt, /usr/sbin/locale-gen, /usr/sbin/dpkg-reconfigure\n' \
	"$USERNAME" > /etc/sudoers.d/90-builder-nopasswd
chmod 440 /etc/sudoers.d/90-builder-nopasswd
visudo -c -f /etc/sudoers.d/90-builder-nopasswd

echo "--- making $USERNAME the default for this distro"
printf '[user]\ndefault=%s\n' "$USERNAME" > /etc/wsl.conf

echo "--- build dependencies"
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
# Same verified list as the other host, minus names that do not exist on this
# release. `liblz4-tool` exists here and not on newer ones - the Yocto
# reference list was written for releases of this vintage.
apt-get install -y \
	gawk wget git diffstat unzip texinfo gcc g++ build-essential \
	chrpath socat cpio python3 python3-pip python3-pexpect python3-git \
	python3-jinja2 python3-subunit xz-utils zstd liblz4-tool lzop bzip2 \
	rsync debianutils iputils-ping mesa-common-dev libegl1-mesa-dev \
	file locales libacl1 curl ca-certificates \
	bc flex bison libssl-dev libelf-dev libncurses-dev

locale-gen en_US.UTF-8

echo
echo "=== verifying"
missing=0
for tool in git python3 gcc g++ make chrpath diffstat gawk wget cpio unzip \
	    rsync bzip2 xz zstd lz4 file socat makeinfo bc flex bison; do
	if command -v "$tool" > /dev/null 2>&1; then
		printf '  %-10s present\n' "$tool"
	else
		printf '  %-10s MISSING\n' "$tool"
		missing=$((missing + 1))
	fi
done

echo
echo "python3: $(python3 --version 2>&1)"
echo "missing: $missing"
test "$missing" -eq 0 || exit 1
echo "Host ready. Build as $USERNAME, not as root."
