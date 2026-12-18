#!/bin/sh
# Task 0.11: build and boot the pinned arm64 UML port inside a Debian 12
# container under Apple container. Output (source, kernel, rootfs, logs) goes
# to build/uml and is reused on the next run.
#
# Unverified until first run: the --cpus/--memory/--volume flag names, and
# whether seccomp=on works inside an Apple container (if not, try
# EXTRA="seccomp=off" by editing inner.sh).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out="$here/../../build/uml"
mkdir -p "$out"
out=$(cd "$out" && pwd)

# Wrapped in { } so the shell reads the whole script before running it and
# apt-get cannot swallow the rest of it from stdin (same as bench/m0/run.sh).
{ echo "{"; cat "$here/inner.sh"; echo "} </dev/null"; } |
	container run -i --rm --cpus "${CPUS:-8}" --memory "${MEMORY:-8G}" \
		--volume "$out:/work" debian:12 /bin/sh -s 2>&1 |
	tee "$out/run.log"
