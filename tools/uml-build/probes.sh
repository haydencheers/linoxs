#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Task 0.12: run the M0 probe workloads (01-07) inside the UML kernel built
# by build.sh, booted under Apple container. A probe only counts as a linoxs
# advantage if Carrick fails it and this UML kernel passes it.
#
# Step 1 builds an offline Debian 12 tree once (probe-rootfs.sh).
# Step 2 boots UML on it and prints one verdict per probe (probe-boot.sh).
# Full guest log: build/uml/probes-boot.log
#
# Do not run while build.sh is running: the volume is one ext4 disk image,
# and two VMs mounting it at once can corrupt it.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out="$root/build/uml"
mkdir -p "$out"
vol=${VOLUME:-linoxs-uml}

wrap() { echo "{"; cat "$1"; echo "} </dev/null"; }

wrap "$here/probe-rootfs.sh" |
	container run -i --rm -c 4 -m 4G --cap-add ALL --volume "$vol:/work" \
		debian:12 /bin/sh -s

wrap "$here/probe-boot.sh" |
	container run -i --rm -c 4 -m 8G --volume "$vol:/work" --volume "$out:/out" \
		--volume "$root/bench/m0:/bench" debian:13 /bin/sh -s
