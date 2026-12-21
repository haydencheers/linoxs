#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Linoxs.app: its window draws, and lists what linoxs ls does. Its buttons run
# linoxs commands that the other sets check. Needs screen recording for the
# program this runs from (screencapture). PASS/FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
t=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-app.XXXXXX")
bad=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; bad=1; fi; }
names=$(tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --snapshot "$t/app.png")
check "the window is drawn" "$? $(test -s "$t/app.png" && echo yes)" "0 yes"
check "it lists the environments" "$names" "$(build/host/linoxs ls --format json | python3 -I -c 'import json,sys; print(" ".join(e["Name"] for e in json.load(sys.stdin)))')"
check "ls --format json has what the app reads" "$(build/host/linoxs ls --format json | python3 -I -c 'import json,sys; l=json.load(sys.stdin); print(all({"Name","Image","State","Programs","Memory","Disk","Desktop","Systemd"} <= set(e) for e in l))')" True
rm -rf "$t"
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }
