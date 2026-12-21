#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Export kernel edits from the working checkout (KSRC, default
# /Volumes/linoxs-cs/linux, a git repo whose first commit is the pinned tree)
# into kernel/patches/. Files that come from kernel/overlay are left out:
# the overlay is their source of truth.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
ksrc=${KSRC:-/Volumes/linoxs-cs/linux}
"$here/../tools/source-disk.sh" "$ksrc"
base=$(git -C "$ksrc" rev-list --max-parents=0 HEAD)
exclude=$(cd "$here/overlay" && find . -type f | sed 's#^\./#:(exclude)#')
# shellcheck disable=SC2086
git -C "$ksrc" add -A
git -C "$ksrc" diff --cached "$base" -- . $exclude > "$here/patches/0001-linoxs-host.patch"
echo "kernel/patches/0001-linoxs-host.patch: $(grep -c '^diff --git' "$here/patches/0001-linoxs-host.patch") files"
