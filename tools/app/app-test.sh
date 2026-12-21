#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Linoxs.app: its window draws, and lists what linoxs ls does. Its buttons run
# linoxs commands that the other sets check. Needs screen recording for the
# program this runs from (screencapture), and the display awake. PASS/FAIL.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
t=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-app.XXXXXX")
bad=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; bad=1; fi; }
# Other sets make and remove environments meanwhile: each name the app
# lists must be in ls just before or just after
ls_names() { build/host/linoxs ls --format json | python3 -I -c 'import json,sys; print("\n".join(e["Name"] for e in json.load(sys.stdin)))'; }
# (three tries: a short-lived one can come and go in between)
for try in 1 2 3; do
	ls_names > "$t/before"
	names=$(tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --snapshot "$t/app.png")
	drawn="$? $(test -s "$t/app.png" && echo yes)"
	ls_names >> "$t/before"
	missing=$(for n in $names; do grep -qx "$n" "$t/before" || echo "$n"; done)
	[ -z "$missing" ] && break
done
check "the window is drawn" "$drawn" "0 yes"
check "it lists the environments" "$(test -n "$names" && echo some) $missing" "some "
check "ls --format json has what the app reads" "$(build/host/linoxs ls --format json | python3 -I -c 'import json,sys; l=json.load(sys.stdin); print(all({"Name","Image","State","Programs","Memory","Disk","Desktop","Systemd"} <= set(e) for e in l))')" True
rm -rf "$t"
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }
