#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Make a linoxs kernel tree from the pinned source: apply kernel/patches in
# order, then copy kernel/overlay over it.
#   kernel/apply.sh /path/to/pinned/linux-um-arm64   (a clean extract of 32e5e10b)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tree=${1:?usage: apply.sh <pinned kernel tree>}
for p in "$here"/patches/*.patch; do
	(cd "$tree" && patch -p1 --forward --quiet < "$p")
done
rsync -a "$here/overlay/" "$tree/"
echo "applied $(ls "$here"/patches/*.patch | wc -l | tr -d ' ') patch(es) and the overlay to $tree"
