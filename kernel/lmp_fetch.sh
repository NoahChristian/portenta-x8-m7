#!/bin/bash
# Fetch the Linux microPlatform sources. Needs no root, so it can run
# unattended while the privileged package install waits on a person.
#
# SPDX-License-Identifier: MIT
#
# Split out from lmp_setup.sh deliberately: the package install needs a
# password and the fetch takes tens of minutes, so making them one script
# would have the download waiting on a prompt for no reason.

set -euo pipefail

WORK="${WORK:-$HOME/lmp}"
BRANCH="${BRANCH:-kirkstone}"

mkdir -p "$WORK/.bin"
cd "$WORK"

if ! command -v repo >/dev/null && [ ! -x "$WORK/.bin/repo" ]; then
	echo "--- fetching the repo tool"
	curl -fsSL https://storage.googleapis.com/git-repo-downloads/repo \
		-o "$WORK/.bin/repo"
	chmod a+x "$WORK/.bin/repo"
fi
export PATH="$WORK/.bin:$PATH"

git config --global user.email >/dev/null 2>&1 || \
	git config --global user.email "builder@localhost"
git config --global user.name >/dev/null 2>&1 || \
	git config --global user.name "LmP builder"
git config --global color.ui false

echo "--- repo init, branch $BRANCH"
if [ ! -d .repo ]; then
	repo init -u https://github.com/foundriesio/lmp-manifest -b "$BRANCH"
fi

echo "--- repo sync, $(nproc) jobs"
repo sync -j"$(nproc)" --no-clone-bundle --no-tags

echo "--- projects fetched: $(repo list | wc -l)"
repo list | sed -n '1,40p'
echo "--- size"
du -sh "$WORK"
echo "--- does any layer provide the portenta-x8 machine?"
find "$WORK" -path '*/conf/machine/*portenta*' 2>/dev/null | head -10 || true
echo "--- is there an x8h7 kernel-module recipe anywhere?"
find "$WORK" -path '*x8h7*' -name '*.bb*' 2>/dev/null | head -10 || true
echo "=== FETCH DONE $(date -u +%Y-%m-%dT%H:%M:%SZ)"
