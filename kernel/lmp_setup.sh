#!/bin/bash
# Set up a Linux microPlatform build host and fetch the sources. Runs in WSL2.
#
# SPDX-License-Identifier: MIT
#
# WHY A FULL IMAGE BUILD IS THE ONLY ROUTE. The goal is the x8h7 driver's own
# packet dump - `pkt_dump` and `x8h7_dbg_set` are in the shipped module, with
# no runtime control surface - plus a real-time kernel. The cheap version of
# the first half would be to rebuild that one out-of-tree module and insert it,
# and the running kernel forbids it:
#
#     CONFIG_MODULE_SIG_FORCE=y
#     CONFIG_MODULE_SIG_KEY="modsign_key.pem"
#     # CONFIG_MODULE_FORCE_LOAD is not set
#
# Every module must carry a signature from a key held by whoever built the
# image, and there is no override. So a modified module can only be loaded by
# an image that signs it - which means building the image. The real-time
# kernel needs that anyway, so the two halves share one build.
#
# WHY THE SOURCES MUST NOT LIVE ON /mnt/c. Yocto needs hardlinks, case
# sensitivity and a great many small-file operations. On the Windows drive
# through WSL's translation layer it is both broken and extremely slow, so
# everything here stays on the ext4 filesystem inside WSL, which has 954 GB
# free.
#
# WHAT THIS DOES NOT DO. It does not start a build. Fetch and configuration
# are separable from the hours of compiling, and the configuration still needs
# two decisions recorded in docs/MEASURED.md.

set -euo pipefail

WORK="${WORK:-$HOME/lmp}"
BRANCH="${BRANCH:-kirkstone}"
LOG="$WORK/setup.log"

mkdir -p "$WORK"
exec > >(tee -a "$LOG") 2>&1

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ) setting up in $WORK, branch $BRANCH"

echo "--- build dependencies"
echo "This needs your password. Run it from an interactive terminal:"
echo "    wsl -d Ubuntu"
echo "    ~/lmp/lmp_setup.sh"
echo "Piping it through a non-interactive shell makes sudo time out, which is"
echo "exactly how the first attempt failed."
echo
sudo DEBIAN_FRONTEND=noninteractive apt-get update -qq
# The Yocto reference set for a Debian-family host, plus what LmP adds.
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y -qq \
	gawk wget git diffstat unzip texinfo gcc build-essential chrpath \
	socat cpio python3 python3-pip python3-pexpect xz-utils \
	debianutils iputils-ping python3-git python3-jinja2 \
	libegl1-mesa-dev libsdl1.2-dev python3-subunit mesa-common-dev \
	zstd liblz4-tool file locales libacl1 curl ca-certificates \
	|| { echo "apt install failed"; exit 1; }

sudo locale-gen en_US.UTF-8 || true

echo "--- the repo tool"
if ! command -v repo >/dev/null; then
	mkdir -p "$HOME/.bin"
	curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo \
		-o "$HOME/.bin/repo"
	chmod a+x "$HOME/.bin/repo"
fi
export PATH="$HOME/.bin:$PATH"
command -v repo || { echo "repo still missing"; exit 1; }

echo "--- git identity, which repo insists on"
git config --global user.email >/dev/null 2>&1 || \
	git config --global user.email "builder@localhost"
git config --global user.name >/dev/null 2>&1 || \
	git config --global user.name "LmP builder"
git config --global color.ui false

echo "--- repo init, branch $BRANCH"
cd "$WORK"
if [ ! -d .repo ]; then
	repo init -u https://github.com/foundriesio/lmp-manifest -b "$BRANCH"
fi

echo "--- repo sync (this is the long part)"
repo sync -j"$(nproc)" --fetch-submodules --no-clone-bundle --no-tags

echo "--- what came down"
repo list | head -30
echo "total projects: $(repo list | wc -l)"
du -sh "$WORK" 2>/dev/null || true

echo "=== $(date -u +%Y-%m-%dT%H:%M:%SZ) fetch complete"
