#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Connect the disk image with the kernel source and the test roots, if it is
# not connected: Linux's source needs a file system that tells upper from lower
# case. The scripts that need it call this; nobody else has to.
#
#   tools/source-disk.sh [PATH]     only if PATH is on it
#
# It shows neither on the Desktop nor in the Finder (-nobrowse). It stays until
# the Mac restarts, or: hdiutil detach /Volumes/linoxs-cs
set -eu
at=/Volumes/linoxs-cs
case ${1:-$at} in $at|$at/*) ;; *) exit 0 ;; esac
mount | grep -q " on $at (" && exit 0
image=$(cd "$(dirname "$0")/.." && pwd)/build/linoxs-cs.sparsebundle
[ -d "$image" ] || { echo "$image is missing: see BUILDING.md, step 5a" >&2; exit 1; }
hdiutil attach -quiet -nobrowse -noautoopen -mountpoint "$at" "$image" ||
	mount | grep -q " on $at ("	# another script was quicker
