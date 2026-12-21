#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Task 0.11: build and boot the pinned arm64 UML port inside a Debian 13
# container under Apple container.
#
# The kernel source cannot live on a macOS folder: the tree has file names
# that differ only by case (xt_CONNMARK.h / xt_connmark.h) and APFS is
# case-insensitive by default. So source and build live on a container
# volume ("linoxs-uml", ext4, kept between runs), and only results are copied
# to build/uml on the Mac.
#
# Exit status: 0 only if the guest printed its boot marker.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out="$here/../../build/uml"
mkdir -p "$out"
out=$(cd "$out" && pwd)
vol=${VOLUME:-linoxs-uml}

cp "$here/linoxs.config" "$out/linoxs.config"

container volume inspect "$vol" >/dev/null 2>&1 ||
	container volume create -s "${VOLUME_SIZE:-20G}" "$vol" >/dev/null

# Wrapped in { } so the shell reads the whole script before running it and
# apt-get cannot swallow the rest of it from stdin (same as bench/m0/run.sh).
{ echo "{"; cat "$here/inner.sh"; echo "} </dev/null"; } |
	container run -i --rm -c "${CPUS:-8}" -m "${MEMORY:-12G}" \
		--volume "$vol:/work" --volume "$out:/out" \
		debian:13 /bin/sh -s >"$out/run.log" 2>&1 || true

tail -25 "$out/run.log"
grep -q '^VERDICT PASS' "$out/run.log"
