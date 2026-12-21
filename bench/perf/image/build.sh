#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Build the image every performance test runs in, and load the identical
# archive into linoxs, Apple container and Carrick.
#
#   bench/perf/image/build.sh [build|load]     (default: both; BUILDER=container)
#
# One layer made by GNU tar in a debian:13 container, as for M0
# (bench/m0/image/build.sh). Everything is preinstalled; tests download
# nothing. The tests themselves are not in it (bench/perf/run.sh).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
tag=linoxs-perf:1
work="$root/build/perf/image"
what=${1:-all}

if [ "$what" != load ]; then
mkdir -p "$work"
packages="python3 python3-numpy nodejs default-jdk-headless nginx-light apache2
	wrk iperf3 redis-server redis-tools postgresql sqlite3 gcc libc6-dev make git
	procps ca-certificates openssl"
# Made in linoxs itself, or Apple container with BUILDER=container: the same
# layer either way
if [ "${BUILDER:-linoxs}" = container ]; then
	builder="container run --rm -c 8 -m 6G --volume $work:/out debian:13"
else
	builder="$root/build/host/linoxs run --rm --cpus 8 -m 6G -u root -v $work:/out debian:13"
fi
$builder /bin/sh -c "
	set -e
	export DEBIAN_FRONTEND=noninteractive
	apt-get update -qq
	apt-get install -y -qq --no-install-recommends $(echo $packages) >/dev/null
	rm -rf /var/lib/apt/lists/*
	head -c 1024 /dev/urandom >/var/www/html/1k; head -c 1048576 /dev/urandom >/var/www/html/1m
	tar --one-file-system --numeric-owner -C / -cf /out/layer.tar \
		--exclude=./proc --exclude=./sys --exclude=./dev --exclude=./out \
		--exclude=./tmp --exclude=./run .
	mkdir -p /empty/tmp /empty/run && chmod 1777 /empty/tmp
	tar -C /empty -rf /out/layer.tar ./tmp ./run
"
python3 -I "$root/bench/m0/image/make-archive.py" "$work" "$tag"
[ ! -f "$work/linoxs-m0.tar" ] || mv "$work/linoxs-m0.tar" "$work/image.tar"
fi
[ "$what" = build ] && exit
! command -v container >/dev/null || ! container system status >/dev/null 2>&1 || container image load -i "$work/image.tar" &
c="${CARRICK:-$root/build/carrick/target/release/carrick}"
[ ! -x "$c" ] || "$c" load -i "$work/image.tar" &
LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}" "$root/build/host/linoxs" load "$work/image.tar" "$tag" &
wait
