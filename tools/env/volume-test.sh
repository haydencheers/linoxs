#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Named volumes (plan D.3a, decision 0010).
#
#   tools/env/volume-test.sh
#
# LINOXS: the CLI to test (default build/host/linoxs). LINOXS_HOME needs
# debian:13 and postgres:17, or a network (default build/m6/store2). Prints
# PASS/FAIL per check, then PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
X=${LINOXS:-$root/build/host/linoxs}; P=vt$$; fails=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-vol.XXXXXX")
L() { tools/lib/timeout.pl 120 "$X" "$@" </dev/null; }
end() {
	"$X" env stop $P-db >/dev/null 2>&1; "$X" env rm $P-db >/dev/null 2>&1
	for v in $("$X" volume ls -q | grep "^$P-"); do "$X" volume rm "$v" >/dev/null; done
	rm -r "$tmp"
}
trap end EXIT
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}
has() { # NAME GOT PART
	case $2 in *"$3"*) echo "PASS  $1";; *) echo "FAIL  $1"; echo "  got:  $2"; echo "  want: ...$3..."; fails=$((fails + 1));; esac
}
disk() { echo "$LINOXS_HOME/volumes/$1/disk.ext4"; }
guest() { L run --no-net --no-cwd --root "$(dirname "$X")/../guest/unpack-root" --disk "$(disk "$1")" "${@:2}" /dev/ubda 2>&1; }
clean() { # NAME VOLUME: no journal to replay, and no errors
	local s; s=$(guest "$2" dumpe2fs -h)
	[ -n "${s##*dumpe2fs*not found*}" ] || s=$(guest "$2" tune2fs -l)
	has "$1: closed cleanly" "$s" "clean"
	case $s in *needs_recovery*) echo "FAIL  $1: the journal has work left"; fails=$((fails + 1));; esac
	guest "$2" e2fsck -fn >"$tmp/fsck"; check "$1: e2fsck finds nothing" "$?" 0
}
kill_vm() { # of the VM that has this volume
	pkill -9 -f "linoxs-vm .*/volumes/$1/disk.ext4"
}
D="debian:13"

# Data and owners stay
L run -v $P-a:/data $D sh -c 'echo hello >/data/f; chown 1000:50 /data/f; chmod 640 /data/f; mkdir /data/d' 2>"$tmp/err"; check "a run makes its volume" "$? $(cat "$tmp/err")" "0 "
check "the next run finds the data, with its owner" "$(L run -v $P-a:/x $D sh -c 'cat /x/f; stat -c %u:%g:%a /x/f')" "hello
1000:50:640"
clean "after runs" $P-a
check "a run cannot write to a :ro volume" "$(L run -v $P-a:/x:ro $D sh -c 'cat /x/f; echo no 2>/dev/null >/x/f || echo refused')" "hello
refused"
check "--mount type=volume, and one volume in two places" "$(L run --mount type=volume,source=$P-a,target=/m -v $P-a:/n $D sh -c 'echo two >/m/g; cat /n/g')" "two"
check "through a link: /var/run is /run" "$(L run -v $P-a:/var/run/v $D cat /run/v/f)" "hello"

# A new volume starts with the image's files
list='cd /usr/bin && { find . -printf "%P %U:%G %m %y %s %l %n %T@\n" | sort; find . -type f -print0 | sort -z | xargs -0 sha256sum; } | sha256sum'
want=$(L run $D sh -c "$list")
check "a new volume has the image's files: names, owners, modes, links, times, contents" "$(L run -v $P-bin:/usr/bin $D sh -c "$list")" "$want"
check "nocopy: it does not" "$(L run -v $P-no:/usr/share:nocopy $D sh -c 'ls -A /usr/share | wc -l')" "0"
# cut short: kill the VM when part of /usr is there
list2='cd /usr && find . -printf "%P %U:%G %m %y %s %l\n" | sort | sha256sum'
want=$(L run $D sh -c "$list2")
"$X" volume create $P-cut >/dev/null 2>&1
"$X" run -v $P-cut:/usr $D true </dev/null >/dev/null 2>&1 & bg=$!
until [ "$(du -m "$(disk $P-cut)" | cut -f1)" -gt 25 ] || ! kill -0 $bg 2>/dev/null; do sleep .005; done
kill_vm $P-cut; killed=$?; wait $bg 2>/dev/null
check "a copy that was cut short (VM killed: $killed) is made again" "$(L run -v $P-cut:/usr $D sh -c "$list2")" "$want"

# One at a time
"$X" run -v $P-a:/x $D sh -c 'echo up >/x/up; sleep 100' </dev/null >/dev/null 2>&1 & bg=$!
until "$X" volume ls | grep -q "^$P-a .*in use"; do sleep .05; done
has "a second run is refused" "$(L run -v $P-a:/x $D true 2>&1)" "volume $P-a is in use"
has "so is rm" "$(L volume rm $P-a 2>&1)" "in use"
# Killed: what was synced is there, and the filesystem recovers
until L volume ls | grep -q "^$P-a .*in use"; do sleep .05; done
kill_vm $P-a; wait $bg 2>/dev/null
"$X" run -v $P-a:/x $D sh -c 'echo kept >/x/kept; sync /x/kept; echo ready; while :; do dd if=/dev/zero of=/x/junk bs=64k count=100 2>/dev/null; rm /x/junk; done' </dev/null >"$tmp/out" 2>&1 & bg=$!
until grep -q ready "$tmp/out" || ! kill -0 $bg 2>/dev/null; do sleep .02; done
kill_vm $P-a; wait $bg 2>/dev/null
check "killed while writing: synced data is there" "$(L run -v $P-a:/x $D cat /x/kept /x/f)" "kept
hello"
clean "after a kill and a run" $P-a

# Names, sizes, messages
check "create says the name" "$(L volume create --size 1G $P-small 2>/dev/null)" "$P-small"
has "and keeps to the size" "$(L run -v $P-small:/x $D df -h --output=size /x)" "9"
L run -v $P-small:/x $D sh -c 'echo stays >/x/f' 2>/dev/null
"$X" run -v $P-small:/x $D sleep 100 </dev/null >/dev/null 2>&1 & bg=$!
until "$X" volume ls | grep -q "^$P-small .*in use"; do sleep .05; done
has "update --size: not while it is in use" "$(L volume update --size 3G $P-small 2>&1)" "is in use"
kill_vm $P-small; wait $bg 2>/dev/null
has "update --size: not smaller" "$(L volume update --size 500M $P-small 2>&1)" "can only grow"
check "update --size: larger" "$(L volume update --size 3G $P-small 2>&1)" "$P-small"
check "with what was in it, and the room" "$(L run -v $P-small:/x $D sh -c 'cat /x/f; df -BM --output=size /x | tail -1 | tr -dc 0-9' | awk 'NR == 2 { $0 = ($0 > 2700 ? "3G" : $0) } 1' | xargs)" "stays 3G"
clean "made larger" $P-small
has "update --size: one that is not there" "$(L volume update --size 3G $P-none 2>&1)" "there is no volume"
has "a bad name" "$(L run -v _x:/x $D true 2>&1)" "not a volume's name"
mkdir "$tmp/$P-dir"; echo mac >"$tmp/$P-dir/f"
check "./NAME is the Mac's directory" "$(cd "$tmp" && "$X" run -v ./$P-dir:/x $D cat /x/f </dev/null)" "mac"
has "NAME is a volume, and says so" "$(cd "$tmp" && "$X" run -v $P-dir:/x $D ls /x </dev/null 2>&1)" "is a named volume, not the one here"

# PostgreSQL: the data outlives the environment
db() { # start it, and wait until it answers
	"$X" env run $P-db </dev/null >"$tmp/db" 2>&1 & bg=$!
	for i in $(seq 300); do
		sql 'select 1' >/dev/null 2>&1 && return
		kill -0 $bg 2>/dev/null || break; sleep .2
	done
	echo "FAIL  PostgreSQL does not start"; tail -5 "$tmp/db"; fails=$((fails + 1))
}
# over TCP: the server that sets up a new database does not listen there
sql() { L env run $P-db psql -h 127.0.0.1 -U postgres -Atc "$1"; }
make() { L environment new $P-db postgres:17 -m 1G -e POSTGRES_PASSWORD=x -e POSTGRES_HOST_AUTH_METHOD=trust -v $P-pg:/var/lib/postgresql/data >/dev/null 2>&1; }
make; db; sql 'create table t(n int); insert into t select generate_series(1,50000)' >/dev/null
has "volume rm names the environment that has it" "$(L volume rm $P-pg 2>&1)" "belongs to the environment $P-db"
L env stop $P-db >/dev/null 2>&1; wait $bg 2>/dev/null
clean "PostgreSQL stopped" $P-pg
L env rm $P-db 2>/dev/null
make; db; check "PostgreSQL's data is there in a new environment" "$(sql 'select count(*), sum(n) from t')" "50000|1250025000"
kill_vm $P-pg; wait $bg 2>/dev/null
db; check "and after its VM was killed" "$(sql 'select count(*) from t')" "50000"
L env stop $P-db >/dev/null 2>&1; wait $bg 2>/dev/null; L env rm $P-db 2>/dev/null
check "volume rm" "$(L volume rm $P-pg)" "$P-pg"
check "and it is gone" "$("$X" volume ls -q | grep -c "^$P-pg$")$(ls -d "$LINOXS_HOME/volumes/$P-pg" 2>/dev/null)" "0"

# Linux's owners in a folder of the Mac's
mkdir "$tmp/own"
check "chown, and who made a file, in a shared folder" "$(L run --no-net -v "$tmp/own:/data" -v "$root/tools/env:/t:ro" -w /data debian:13 sh /t/owners.sh 2>&1)" "$(cat tools/env/owners.txt)"
check "kept for the next machine" "$(L run --no-net -v "$tmp/own:/data" -w /data debian:13 stat -c '%n %u:%g' l ro d/f d/sub/g | xargs)" "l 7:7 ro 999:999 d/f 999:999 d/sub/g 999:999"
check "the Mac's own owner and contents stay" "$(stat -f %u "$tmp/own/ro") $(cat "$tmp/own/d/f")" "$(id -u) mine"
# shared folders and files added and taken away after it was made
mkdir -p "$tmp/later"; echo later >"$tmp/later/a"; echo one >"$tmp/onefile"
L environment new vupd alpine:3 >/dev/null 2>&1
L env update -v "$tmp/later:/later:ro" -v "$tmp/onefile:/etc/one" vupd >/dev/null
check "update -v: a folder and a file from the next start" "$(L env run vupd sh -c 'cat /later/a /etc/one; touch /later/b 2>/dev/null || echo ro')" "later
one
ro"
L env update --volume-rm /later vupd >/dev/null
check "update --volume-rm" "$(L env run vupd sh -c 'ls /later | wc -l; cat /etc/one')" "0
one"
L env rm -f vupd >/dev/null 2>&1
[ $fails = 0 ] && echo PASS || { echo FAIL; exit 1; }
