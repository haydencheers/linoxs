#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# linoxs update --size: a larger disk for an environment (plan R.15).
#
#   tools/env/grow-test.sh
#
# LINOXS: the CLI to test (default build/host/linoxs). LINOXS_HOME needs
# debian:13 (default build/m6/store2). Prints PASS/FAIL per check, then PASS
# or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
X=${LINOXS:-$root/build/host/linoxs}; P=grow$$; fails=0
L() { tools/lib/timeout.pl 60 "$X" "$@" </dev/null; }
end() { for e in $P-a $P-b; do L env stop $e; L env rm $e; done >/dev/null 2>&1; }
trap end EXIT
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
disk() { echo "$LINOXS_HOME/envs/$1/disk.ext4"; }
gb() { echo $(($(stat -f %z "$(disk $1)") >> 30)); }
fsck() { L run --no-net --no-cwd --root "$(dirname "$X")/../guest/unpack-root" --disk "$(disk $1)" e2fsck -fn /dev/ubda >/dev/null 2>&1; echo $?; }
files='cd / && find usr etc root -xdev -type f ! -path etc/hosts -print0 | sort -z | xargs -0 sha256sum | sha256sum'
room='df -BG --output=size / | tail -1 | tr -dc 0-9'

L environment new $P-a debian:13 2>/dev/null & L environment new $P-b debian:13 2>/dev/null & wait
want=$(L env run $P-a sh -c "head -c 30000000 /dev/urandom >/root/big; $files")
check "a running one is refused, with what to do" \
	"$(L env start $P-a >/dev/null 2>&1; L env update --size 40G $P-a 2>&1 | sed 's/.*: //') $(gb $P-a)" "$P-a is running (linoxs env stop $P-a first) 16"
L env stop $P-a >/dev/null 2>&1
out=$(L env update --size 8G $P-a 2>&1); check "a smaller one is refused" "$? ${out#*its disk is } $(gb $P-a)" "1 16.0G, and can only grow 16"
out=$(L env update --size lots $P-a 2>&1); check "a SIZE that is none is refused" "$? $(gb $P-a)" "1 16"

out=$(L env update --size 40G -m 1G $P-a 2>&1); check "to 40G, with -m at once" "$? $out $(gb $P-a) $(tail -1 "$LINOXS_HOME/envs/$P-a/options")" "0 $P-a 40 1G"
check "e2fsck finds nothing" "$(fsck $P-a)" 0
got=$(L env run $P-a sh -c "$files; $room")
check "the same files" "$(echo "$got" | head -1)" "$want"
n=$(echo "$got" | tail -1); check "and Linux has the room ($n GB)" "$([ "$n" -ge 38 ] && echo yes)" yes
check "the Mac's file takes only what is used" "$([ "$(du -m "$(disk $P-a)" | cut -f1)" -lt 1000 ] && echo yes)" yes
L env stop $P-a >/dev/null 2>&1
out=$(L env update --size 40G $P-a 2>&1); check "the same size again does no harm" "$? $out $(gb $P-a)" "0 $P-a 40"

# One whose VM was killed as it wrote: the journal first
L env start $P-b >/dev/null 2>&1
L env run $P-b sh -c 'echo kept >/root/mark; sync; for i in $(seq 400); do echo $i >/root/f$i; done; sync /root/f200; rm /root/f1' 
kill -9 $(lsof -t "$(disk $P-b)") 2>/dev/null; sleep 1
# ^C part way: as it was, and nothing left over
"$X" env update --size 50G $P-b </dev/null >/dev/null 2>&1 & p=$!
for i in $(seq 200); do [ -e "$(disk $P-b).larger" ] && break; sleep 0.01; done
kill -TERM $p; wait $p 2>/dev/null; sleep 0.5
check "stopped part way: the disk is as it was" "$(gb $P-b)" 16
out=$(L env update --size 50G $P-b 2>&1); check "killed as it wrote, then larger" "$? $out $(gb $P-b)" "0 $P-b 50"
check "nothing is left over" "$(ls "$LINOXS_HOME/envs/$P-b" | grep -c larger)" 0
check "what was written is there" "$(L env run $P-b sh -c 'cat /root/mark /root/f200' | xargs)" "kept 200"
L env stop $P-b >/dev/null 2>&1; check "and e2fsck finds nothing" "$(fsck $P-b)" 0
[ $fails = 0 ] && echo PASS || { echo FAIL; exit 1; }
