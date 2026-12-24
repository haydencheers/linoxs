#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# copy, backup and restore of environments (plan D.5).
#
#   tools/env/backup-test.sh
#
# LINOXS: the CLI to test (default build/host/linoxs). LINOXS_HOME needs
# debian:13, or a network (default build/m6/store2). Prints PASS/FAIL per
# check, then PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME=${LINOXS_HOME:-$root/build/m6/store2}
X=${LINOXS:-$root/build/host/linoxs}; P=bt$$; fails=0
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-bk.XXXXXX")" && pwd -P)
L() { tools/lib/timeout.pl 120 "$X" "$@"; }
envs() { "$X" ls | awk -v p="^$P" '$1 ~ p {print $1}'; }
end() {
	for e in $(envs); do "$X" env stop "$e"; "$X" env rm "$e"; done >/dev/null 2>&1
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
sums='cd / && find usr etc root data -xdev -type f ! -path etc/hosts -print0 | sort -z | xargs -0 sha256sum | sha256sum'
left() { ls -A "$LINOXS_HOME/envs" | grep -c -e "-$1\$"; }	# of process $1

mkdir "$tmp/mac"
L environment new $P-a debian:13 -e SAVED=yes -v "$tmp/mac:/mac" </dev/null 2>"$tmp/err" || cat "$tmp/err"
want=$(L env run $P-a sh -c "mkdir /data; head -c 60000000 /dev/urandom >/data/big; ln -s big /data/link; chown 7:8 /data/big; $sums" </dev/null)
L env start $P-a </dev/null 2>/dev/null
out=$(L backup $P-a "$tmp/a.tar.gz" 2>&1); check "a running one is refused" "$? ${out##*: }" "125 $P-a is running (linoxs env stop $P-a first)"
L env stop $P-a >/dev/null 2>&1

out=$(L backup $P-a "$tmp/a.tar.gz" 2>&1); check "backup" "$?" 0
[ -s "$tmp/a.tar.gz" ] || { echo "$out"; echo "FAIL (no backup)"; exit 1; }
has "it names the folder that is not in it" "$out" "not in the backup: $tmp/mac:/mac"
out=$(L backup $P-a "$tmp/a.tar.gz" 2>&1); check "a file is not overwritten" "$? ${out##*: }" "125 $tmp/a.tar.gz already exists"
gunzip -t "$tmp/a.tar.gz"; check "gunzip accepts it" "$?" 0
check "and tar" "$(tar -tf "$tmp/a.tar.gz" | sed -n '1p;$p' | xargs)" "disk.ext4 image"

L restore "$tmp/a.tar.gz" $P-b 2>"$tmp/err" & L copy $P-a $P-c 2>/dev/null & wait
has "restore names the folder it uses" "$(cat "$tmp/err")" "$tmp/mac:/mac"
L env run $P-b sh -c "$sums" </dev/null >"$tmp/b" & L env run $P-c sh -c "$sums" </dev/null >"$tmp/c" & wait
check "restored: the same files" "$(cat "$tmp/b")" "$want"
check "copied: the same files" "$(cat "$tmp/c")" "$want"
check "each knows its own name only" "$(L env run $P-c grep -o "$P-." /etc/hosts </dev/null | xargs)" "$P-c"
check "owner, link, options" "$(L env run $P-b sh -c 'stat -c %u:%g /data/big; readlink /data/link; echo $SAVED; touch /mac/here' </dev/null | xargs) $(ls "$tmp/mac")" "7:8 big yes here"
L env run $P-c sh -c 'rm -r /data; echo new >/root/new' </dev/null
check "a copy's changes are its own" "$(L env run $P-a sh -c 'ls /data /root | xargs' </dev/null)" "/data: big link /root:"
L env stop $P-b >/dev/null 2>&1
disk=$LINOXS_HOME/envs/$P-b/disk.ext4
L run --no-net --no-cwd --root "$(dirname "$X")/../guest/unpack-root" --disk "$disk" e2fsck -fn /dev/ubda </dev/null >"$tmp/fsck" 2>&1
check "e2fsck finds nothing in the restored disk" "$?" 0
out=$(L restore "$tmp/a.tar.gz" $P-b 2>&1); check "an environment is not overwritten" "$? ${out##*: }" "125 $P-b already exists"
L env stop $P-a >/dev/null 2>&1
L backup $P-a - 2>/dev/null | L restore - $P-d 2>/dev/null
check "its ordinary user goes with it" "$(cat "$LINOXS_HOME/envs/$P-d/person")" "$(cat "$LINOXS_HOME/envs/$P-a/person")"
check "through a pipe" "$(L env run $P-d sh -c "$sums" </dev/null)" "$want"

# Damaged and foreign files: refused, and nothing is left.
python3 -I - "$tmp" <<'PY'
import io, sys, tarfile
t = sys.argv[1]; b = open(t + "/a.tar.gz", "rb").read(); n = len(b)
# The last two: the length and the checksum at the end. Just before them are
# bits that may change nothing in the contents, and are rightly accepted.
for i, at in enumerate((12, n // 5, n // 2, n - n // 9, n - 3, n - 6)):
    c = bytearray(b); c[at] ^= 4; open(f"{t}/bad-flip{i}", "wb").write(c)
at = b.find(b[:10], n // 2)
for k, v in {"cut1": b[:n // 2], "cut2": b[:n - 5], "cutmember": b[:at], "empty": b"", "text": b"hello" * 9999, "more": b + b"x"}.items():
    open(f"{t}/bad-{k}", "wb").write(v)
def make(name, *m):
    with tarfile.open(f"{t}/bad-{name}", "w:gz") as f:
        for n, kind, data in m:
            i = tarfile.TarInfo(n); i.type = kind; i.linkname = data if kind != tarfile.REGTYPE else ""
            d = data.encode() if kind == tarfile.REGTYPE else b""; i.size = len(d); f.addfile(i, io.BytesIO(d))
R, S = tarfile.REGTYPE, tarfile.SYMTYPE
make("link", ("disk.ext4", S, "/etc/passwd"), ("image", R, "x\n"))
make("escape", ("disk.ext4", R, "x"), ("image", R, "x\n"), ("../../escaped", R, "x"))
make("through", ("sub", S, t), ("sub/escaped", R, "x"), ("disk.ext4", R, "x"), ("image", R, "x\n"))
make("other", ("disk.ext4", R, "x"), ("image", R, "x\n"), ("d/e/f", R, "x"))
make("nodisk", ("image", R, "x\n"))
PY
for f in "$tmp"/bad-*; do
	( "$X" restore "$f" $P-x-${f##*bad-} >"$f.out" 2>&1 </dev/null & p=$!; wait $p; echo "$? $(left $p)" >"$f.st" ) &
	while [ "$(jobs -pr | wc -l)" -ge 4 ]; do wait -n 2>/dev/null || sleep .05; done
done; wait
for f in "$tmp"/bad-*.st; do f=${f%.st}; check "refused: ${f##*bad-} ($(tail -1 "$f.out" | sed "s|.*/||" | cut -c1-60))" "$(cat "$f.st")" "125 0"; done
check "none of them made an environment" "$(envs | grep -c -e -x-)" 0
check "nothing was written elsewhere" "$(ls "$tmp/escaped" "$LINOXS_HOME/escaped" "$LINOXS_HOME/../escaped" 2>/dev/null | wc -l | xargs)" 0

# Ended in the middle
"$X" backup $P-a "$tmp/k.gz" 2>/dev/null & p=$!
for i in $(seq 1000); do ls "$tmp"/k.gz.part* >/dev/null 2>&1 && break; sleep .01; done; kill -9 $p; wait $p 2>/dev/null
check "killed: no backup under the name" "$(ls "$tmp/k.gz" 2>/dev/null)" ""
L copy $P-a $P-e 2>/dev/null; check "the next command removes what it left" "$(left $p)" 0
python3 - "$X" $P-a "$tmp" >"$tmp/int" <<'PY'
import glob, os, signal, subprocess, sys, time
for _ in range(5):	# again if it was done before Ctrl-C could reach it
    p = subprocess.Popen([sys.argv[1], "backup", sys.argv[2], sys.argv[3] + "/i.gz"], start_new_session=True, stderr=subprocess.DEVNULL)
    while not glob.glob(sys.argv[3] + "/i.gz.part*") and p.poll() is None: time.sleep(.01)
    if p.poll() is None:
        os.killpg(p.pid, signal.SIGINT); r = p.wait()
        break
    r = p.wait()
    for f in glob.glob(sys.argv[3] + "/i.gz*"): os.unlink(f)
print(r, len(glob.glob(sys.argv[3] + "/i.gz*")), os.path.exists(f"{os.environ['LINOXS_HOME']}/envs/.new-{p.pid}"))
PY
check "Ctrl-C leaves nothing" "$(cat "$tmp/int")" "125 0 False"

[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }
