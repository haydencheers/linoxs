#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# What a machine may reach of the Mac through hostfs (decision 0023): only the
# folders and files it was given, also to root in it, who can mount hostfs
# with any path.
#
#   tools/env/hostfs-test.sh
#
# LINOXS: the CLI to test (default build/host/linoxs). LINOXS_HOME needs
# alpine:3.21, or a network (default build/m6/store2); Compose needs a network
# for its machine's packages the first time. Prints PASS/FAIL per check, then
# PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
X=${LINOXS:-$root/build/host/linoxs}; P=ht$$; fails=0
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-hostfs.XXXXXX")" && pwd -P)
L() { "$root/tools/lib/timeout.pl" 180 "$X" "$@" </dev/null; }
end() {
	(cd "$tmp/$P" 2>/dev/null && L compose down -v >/dev/null 2>&1)
	"$X" env stop $P-env >/dev/null 2>&1; "$X" env rm -f $P-env >/dev/null 2>&1
	"$X" env stop $P-mac >/dev/null 2>&1; "$X" env rm -f $P-mac >/dev/null 2>&1
	rm -rf "$tmp"
}
trap end EXIT
check() { # NAME GOT WANT
	if [ "$2" = "$3" ]; then echo "PASS  $1"; else
		echo "FAIL  $1"; echo "  got:  $2"; echo "  want: $3"; fails=$((fails + 1)); fi
}

mkdir -p "$tmp/share" "$tmp/ro" "$tmp/outside" "$tmp/files"
echo shared >"$tmp/share/a"; echo ro >"$tmp/ro/a"; echo secret >"$tmp/outside/secret"
echo one >"$tmp/files/one"; echo two >"$tmp/files/two"
ln -s "$tmp/outside" "$tmp/share/link"; ln -s ../outside "$tmp/share/rel"
# m K PATH: mount hostfs PATH at /m as root in the machine; "K: rc=N FILES"
M='m() { umount /m 2>/dev/null; mkdir -p /m; mount -t hostfs none /m -o "$2" 2>/dev/null; echo "$1: rc=$?" $(ls /m 2>/dev/null); }'
line() { printf '%s\n' "$got" | sed -n "s/^$1: //p"; }

# ---- a container ----
got=$(L run --rm --no-cwd -v "$tmp/share:/s" -v "$tmp/ro:/r:ro" -v "$tmp/files/one:/etc/one" alpine:3.21 sh -c "$M"'
	echo "share: $(cat /s/a) $(echo new >/s/b && cat /s/b)"
	m out '"$tmp/outside"'; m up '"$tmp"'; m slash /
	m link '"$tmp/share/link"'; m dots '"$tmp/share/../outside"'
	m again '"$tmp/share"'; echo "follow: $(cat /m/link/secret /m/rel/secret 2>/dev/null)"
	m ro '"$tmp/ro"'; echo "rowrite: $(echo x 2>/dev/null >/m/new && echo wrote) $(chmod 777 /m/a 2>/dev/null && echo chmodded)"
	echo "file: $(cat /etc/one)"
	m files '"$tmp/files"'; echo "filesread: $(cat /m/one /m/two 2>/dev/null) $(echo x 2>/dev/null >/m/three && echo wrote)"' 2>&1)
check "a share reads and writes" "$(line share)" "shared new"
check "a Mac folder not given is refused, to root too" "$(line out)" "rc=255"
check "so is the folder a share is in" "$(line up)" "rc=255"
check "and the Mac's / itself" "$(line slash)" "rc=255"
check "a link in a share does not lead out of it" "$(line link)" "rc=255"
check "nor does .." "$(line dots)" "rc=255"
check "the share itself may be mounted again" "$(line again)" "rc=0 a b link rel"
check "its links lead nowhere on the Mac" "$(line follow)" ""
check "a read-only share is read-only on the Mac's side too" "$(line ro) / $(line rowrite)" "rc=0 a /  "
check "a shared file (-v FILE)" "$(line file)" "one"
check "its folder: not listed; only the file reached, nothing new made" "$(line files) / $(line filesread)" "rc=0 / one "
check "the Mac's files are as they were" "$(cat "$tmp/outside/secret" "$tmp/ro/a" | tr '\n' ' ')$(ls "$tmp/files" | tr '\n' ' ')$(stat -f %Lp "$tmp/ro/a")" \
	"secret ro one two 644"

# ---- deleting what has been listed (rm -r): nothing is skipped ----
mkdir -p "$tmp/del"
got=$(L run --rm --no-cwd -v "$tmp/del:/s" alpine:3.21 sh -c '
	mk() { mkdir -p /s/$1/sub; for i in $(seq 1 400); do echo x >/s/$1/f$i; echo y >/s/$1/sub/g$i; done; }
	mk a; echo "count: $(ls /s/a | wc -l) $(find /s/a | wc -l)"
	echo "rm: $(rm -r /s/a 2>&1 && echo ok)"
	mk b; echo "delete: $(find /s/b -delete 2>&1 && echo ok)"' 2>&1)
check "a listing has every entry" "$(line count)" "401 802"
check "rm -r of 800 files in a share" "$(line rm)" "ok"
check "find -delete too" "$(line delete)" "ok"
check "and the Mac's folder is empty" "$(ls -A "$tmp/del")" ""

# ---- --root: the folder is read-only, whatever mounts it ----
mkdir -p "$tmp/root"
L run --rm --no-cwd -v "$tmp/root:/out" alpine:3.21 sh -c 'cp -a /bin /lib /sbin /usr /etc /out/' >/dev/null 2>&1
got=$(L run --no-cwd --no-net --root "$tmp/root" sh -c "$M"'
	m root '"$tmp/root"'; echo "rootwrite: $(echo x 2>/dev/null >/m/new && echo wrote)"
	m other '"$tmp/share"'' 2>&1)
check "--root DIR: read-only on the Mac's side" "$(line root) / $(line rootwrite)" "rc=0 bin etc lib sbin usr / "
check "--root DIR: nothing else reached" "$(line other)" "rc=255"

# ---- an environment: linoxs share while it runs ----
L environment new $P-env alpine:3.21 >/dev/null 2>&1
L env start $P-env >/dev/null 2>&1
got=$(L env exec $P-env sh -c "$M; m before $tmp/share")
check "before linoxs share: refused" "$(line before)" "rc=255"
L env share $P-env "$tmp/share"; st=$?
L env share $P-env "$tmp/share" >/dev/null 2>&1; st="$st $?"
check "linoxs share, twice" "$st" "0 0"
got=$(L env exec $P-env sh -c "echo \"a: \$(cat $tmp/share/a)\"; echo saved >$tmp/share/c.new && mv $tmp/share/c.new $tmp/share/c; $M; m out $tmp/outside")
check "it is at the same path; a file saved by renaming is the Mac's" "$(line a) $(cat "$tmp/share/c")" "shared saved"
check "what was not shared stays out" "$(line out)" "rc=255"
L env share --ro $P-env "$tmp/ro"; st=$?
check "linoxs share --ro: read-only" "$st $(L env exec $P-env sh -c "cat $tmp/ro/a; echo x 2>/dev/null >$tmp/ro/n && echo wrote || echo 'not written'")" "0 ro
not written"
check "a file is refused: only folders" "$(L env share $P-env "$tmp/share/a" 2>&1)" "linoxs: $tmp/share/a: not a folder"
L env stop $P-env >/dev/null 2>&1
L env start $P-env >/dev/null 2>&1
got=$(L env exec $P-env sh -c "echo \"ls: \$(ls $tmp/share 2>/dev/null)\"; $M; m after $tmp/share")
check "after a restart it is gone" "$(line ls) $(line after)" " rc=255"

# ---- --mac-files: the home folder and drives at their own paths (decision 0024) ----
me=$(id -un); mac_home=$(cd ~ && pwd -P)
L environment new $P-mac alpine:3.21 --mac-files >/dev/null 2>&1
check "--mac-files is saved, and ls --format json says so" \
	"$(L ls --format json | python3 -I -c 'import json,sys; print([e["MacFiles"] for e in json.load(sys.stdin) if e["Name"]==sys.argv[1]])' $P-mac)" "[True]"
got=$(L env run -u "$me" $P-mac sh -c "echo \"home: \$(ls -d $root)\"; echo \"link: \$(readlink ~/Mac)\"
	echo \"drives: \$(ls -A /Volumes | tr '\\n' '|')\"; echo \"volw: \$(touch /Volumes/x 2>/dev/null && echo wrote)\"")
check "the home folder is at its own path" "$(line home)" "$root"
check "~/Mac leads to it" "$(line link)" "$mac_home"
# What the Finder shows: no hidden names, no links (the startup disk's is one)
want=$(for v in /Volumes/*; do n=${v#/Volumes/}; [ -L "$v" ] && continue; [ -d "$v" ] || continue
	mount | grep -q " on $v (.*nobrowse" && continue; printf '%s|' "$n"; done)
check "/Volumes has the drives the Finder shows, no more" "$(line drives)" "$want"
check "nothing is made in /Volumes itself" "$(line volw)" ""
L env stop $P-mac >/dev/null 2>&1
L env update --no-mac-files $P-mac >/dev/null 2>&1
L env start $P-mac >/dev/null 2>&1
got=$(L env exec $P-mac sh -c "$M; m home $mac_home; m drives /Volumes")
check "--no-mac-files: from the next start, neither is there, nor may be mounted" "$(line home) $(line drives)" "rc=255 rc=255"
check "--mac-files is for environments" "$(L run --rm --mac-files alpine:3.21 true 2>&1 | head -c 34)" "linoxs: --mac-files is for environ"
"$X" env stop $P-mac >/dev/null 2>&1; "$X" env rm -f $P-mac >/dev/null 2>&1

# ---- Compose: its machine has only the binds ----
mkdir -p "$tmp/$P/data"; echo bound >"$tmp/$P/data/f"
printf 'services:\n  s:\n    image: alpine:3.21\n    command: sleep 600\n    volumes: [ "./data:/data" ]\n' >"$tmp/$P/compose.yaml"
(cd "$tmp/$P" && L compose up -d >/dev/null 2>&1)
got=$(cd "$tmp/$P" && L compose exec -T s sh -c "echo \"bind: \$(cat /data/f)\"; $M; m out $tmp/outside; m up $tmp/$P" 2>&1)
check "Compose: a bind is reached" "$(line bind)" "bound"
check "Compose: nothing else, not even the project's folder" "$(line out) $(line up)" "rc=255 rc=255"

[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }
