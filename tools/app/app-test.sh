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
# The sheet that makes one: with the switch for the Mac's files (decision 0024)
for k in desktop env; do
	tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --snapshot "$t/new-$k.png" --new $k >/dev/null
	check "the New sheet draws ($k)" "$? $(test -s "$t/new-$k.png" && echo yes)" "0 yes"
done
# An environment's page (as the window: the display awake)
first=$(ls_names | head -1)
if [ -n "$first" ]; then
	tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --snapshot "$t/detail.png" --detail "$first" >/dev/null
	check "an environment's page draws" "$? $(test -s "$t/detail.png" && echo yes)" "0 yes"
fi
check "ls --format json has what the app reads" "$(build/host/linoxs ls --format json | python3 -I -c 'import json,sys; l=json.load(sys.stdin); print(all({"Name","Image","State","Programs","Memory","Disk","DiskSize","MemorySize","Cpus","Desktop","Systemd","MacFiles"} <= set(e) for e in l))')" True
# A larger disk: the sheet, and what its button does
r=appr$$; app=build/host/Linoxs.app/Contents/MacOS/Linoxs
tools/lib/timeout.pl 60 build/host/linoxs environment new $r alpine:3 >/dev/null 2>&1
tools/lib/timeout.pl 60 $app --snapshot "$t/resize.png" --detail $r --new resize >/dev/null
check "the Resize sheet draws" "$? $(test -s "$t/resize.png" && echo yes)" "0 yes"
check "resized: to 24 GB" "$(tools/lib/timeout.pl 60 $app --resize $r 24)" "$r: 24 GB"
check "a smaller one: says why not" "$(tools/lib/timeout.pl 60 $app --resize $r 20 | sed 's/.*: //')" "its disk is 24.0G, and can only grow"
# Memory and CPUs: what the menus do, and what Linux then has
check "without a choice: 2 GB, as many CPUs as the Mac has fast ones" "$(build/host/linoxs ls --format json | python3 -I -c 'import json,sys; print(*[(e["MemorySize"]>>20, e["Cpus"]) for e in json.load(sys.stdin) if e["Name"]==sys.argv[1]])' $r)" "(2048, $(sysctl -n hw.perflevel0.logicalcpu))"
check "3 GB and 2 CPUs chosen" "$(tools/lib/timeout.pl 60 $app --machine $r 3072 2)" "$r: 3 GB, 2 CPUs"
got=$(tools/lib/timeout.pl 60 build/host/linoxs env run $r sh -c 'nproc; awk "/MemTotal/{print (\$2 > 2700000 && \$2 <= 3145728) ? \"3 GB\" : \$2}" /proc/meminfo' </dev/null | xargs)
check "Linux has them at its next start" "$got" "2 3 GB"
tools/lib/timeout.pl 60 build/host/linoxs env stop $r >/dev/null 2>&1
tools/lib/timeout.pl 60 build/host/linoxs env rm $r >/dev/null 2>&1
# The menu bar's menu (--menu prints it): two that run, at the top, with
# Stop; Stop All, as more than one runs
a=appm$$a b=appm$$b
for e in $a $b; do tools/lib/timeout.pl 120 build/host/linoxs environment new $e alpine:3 >/dev/null 2>&1 &&
	tools/lib/timeout.pl 120 build/host/linoxs env start $e >/dev/null 2>&1; done
menu=$(tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --menu)
check "the menu: what runs first, with Terminal and Stop" \
	"$(printf '%s\n' "$menu" | sed -n '1,/^# Stopped/p' | grep -E "^($a|$b) " | sed 's/ —.*: /: /' | sort | tr '\n' ' ')" \
	"$a: Terminal, Stop $b: Terminal, Stop "
check "the menu: Running at the top, Stop All and Open Linoxs below" \
	"$(printf '%s\n' "$menu" | head -1) $(printf '%s\n' "$menu" | grep -c '^\[Stop All\]$') $(printf '%s\n' "$menu" | grep -c '^\[Open Linoxs\]$')" "# Running 1 1"
for e in $a $b; do tools/lib/timeout.pl 120 build/host/linoxs env stop $e >/dev/null 2>&1; tools/lib/timeout.pl 60 build/host/linoxs env rm $e >/dev/null 2>&1; done
menu=$(tools/lib/timeout.pl 60 build/host/Linoxs.app/Contents/MacOS/Linoxs --menu)
check "the menu: once stopped and removed, not there" "$(printf '%s\n' "$menu" | grep -c "^appm$$")" 0
rm -rf "$t"
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }
