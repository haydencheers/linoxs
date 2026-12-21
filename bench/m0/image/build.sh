#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Build the M0 workload image once and load the identical archive into both
# Apple container and Carrick, so both runtimes run the same bits.
#
#   bench/m0/image/build.sh
#
# Everything a workload needs is preinstalled: Debian 12 packages for the
# probes, and the Go benchmarks built statically into /opt/linoxs. Runs then
# test kernel features, not apt or the Go toolchain, both of which fail under
# Carrick at the pinned commit (see docs/workloads.md).
#
# Built by hand as a single-layer image rather than with `container build`,
# whose builder needs Rosetta (not installed here), and loaded from a file
# rather than a localhost registry, which this session cannot reach.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
tag=${TAG:-linoxs-m0:1}
work="$root/build/m0-image"
rm -rf "$work"
mkdir -p "$work/bin"

echo "== go binaries"
container run --rm -c 4 -m 4G --volume "$here/go:/src" --volume "$work/bin:/out" \
	golang:1.23-bookworm /bin/sh -c '
		cd /src && export CGO_ENABLED=0 GOFLAGS=-buildvcs=false &&
		go build -o /out/syscall ./syscall && go build -o /out/httpload ./httpload'

echo "== root filesystem"
packages="strace gdb python3 redis-server redis-tools docker.io ca-certificates
	iptables curl bpftrace bubblewrap iproute2 procps"
container run --rm -c 4 -m 4G --volume "$work:/out" debian:12 /bin/sh -c "
	set -e
	apt-get update -qq
	DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends $(echo $packages) >/dev/null
	rm -rf /var/lib/apt/lists/*
	mkdir -p /opt/linoxs && cp /out/bin/* /opt/linoxs/
	tar --one-file-system -C / -cf /out/layer.tar \
		--exclude=./proc --exclude=./sys --exclude=./dev --exclude=./out \
		--exclude=./tmp --exclude=./run .
	# Empty mount points the excludes left out; /tmp must be world-writable.
	mkdir -p /out/empty/tmp /out/empty/run && chmod 1777 /out/empty/tmp
	tar -C /out/empty -rf /out/layer.tar ./tmp ./run
	rm -rf /out/empty
"

echo "== archive"
python3 -I "$here/make-archive.py" "$work" "$tag"
ls -lh "$work/linoxs-m0.tar"

echo "== load: Apple container"
container image load -i "$work/linoxs-m0.tar"

carrick=${CARRICK:-$root/build/carrick/target/release/carrick}
if [ -x "$carrick" ]; then
	echo "== load: Carrick"
	"$carrick" load -i "$work/linoxs-m0.tar"
fi
