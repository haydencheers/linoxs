#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# linoxs up: a project's environment from its linoxs.conf (plan D.3).
#
#   tools/env/project-test.sh
#
# Offline. Needs alpine:3 in LINOXS_HOME (default build/m6/store2).
# Prints PASS/FAIL per check, then PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
X="$root/build/host/linoxs"; T="$root/tools/lib/timeout.pl"; N=proj-$$; fails=0
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-project.XXXXXX")" && pwd -P)
L() { "$T" 60 "$X" "$@"; }
end() {
	for e in $N $N-2 $N-named; do
		[ -d "$LINOXS_HOME/envs/$e" ] || continue
		L env stop "$e"; L env rm "$e"
	done >/dev/null 2>&1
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
ask() { # ANSWER: linoxs up at a terminal
	python3 -I - "$1" "$X" <<'PY'
import os, pty, select, sys, time
pid, fd = pty.fork()
if not pid: os.execv(sys.argv[2], [sys.argv[2], "up", "echo", "in it"])
out, told, end = b"", 0, time.time() + 60
while time.time() < end:
    if not select.select([fd], [], [], 1)[0]: continue
    try: b = os.read(fd, 4096)
    except OSError: break
    if not b: break
    out += b
    if not told and b"[y/N]" in out: os.write(fd, sys.argv[1].encode() + b"\n"); told = 1
print(out.decode().replace("\r", ""), "status", os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]))
PY
}

P="$tmp/$N"; mkdir -p "$P/src/deep" "$tmp/other/$N" "$tmp/secret"; cd "$P" || exit 1
check "without a file" "$(L up </dev/null 2>&1 | cut -c1-35)" "linoxs: no linoxs.conf here or abov"
ln -s "$tmp/secret" link
printf '# a test\nimage alpine:3\nenv GREET=a "b" $c\nvolume ./link:/link\nvolume ./src:/src\n\tmem  1G \nsetup echo one >>/count; echo $GREET >/greet\nsetup test -e /work/ok\n' >linoxs.conf; echo X=1 >"$tmp/secret/env"
out=$(L up </dev/null 2>&1); check "nobody to ask: refused" "$? ${out##*linoxs: }" "125 nobody to ask: read linoxs.conf, then linoxs up --yes"
has "it shows the commands" "$out" "    setup echo one >>/count"
has "and a link out of the project" "$out" "NOTE: shares a folder of this Mac outside the project: $tmp/secret"
check "but not folders in it" "$(echo "$out" | grep -c NOTE)" 1
out=$(ask n); has "no is no" "$out" "nothing was done"; has "(status)" "$out" "status 125"
check "and nothing was made" "$(ls "$LINOXS_HOME/envs" | grep -c "^$N")" 0

out=$(ask y); has "yes; a setup command fails" "$out" "linoxs: setup 2 failed (1)"
has "it says what next" "$out" "$N is not set up"
touch ok; out=$(L up cat /greet /count </dev/null 2>"$tmp/err"); check "again, not asked: set up, and the program runs" "$? $out" "0 a \"b\" \$c
one
one"
out=$(echo stdin | L up sh -c 'cat; cat /count; exit 7' 2>"$tmp/err"); check "the next time only the program" "$? $(echo $out) $(cat "$tmp/err")" "7 stdin one one "
check "from a directory below, and there" "$(cd src/deep && L up pwd </dev/null 2>&1)" "/work/src/deep"
check "as root; the project's files are the Mac user's" "$(L up sh -c 'id -u; touch made' </dev/null 2>&1) $(stat -f %u made)" "0 $(id -u)"
check "a shell" "$(echo 'echo $((6 * 7)) $PWD' | L up 2>&1)" "42 /work"
echo '# more' >>linoxs.conf; out=$(L up true </dev/null 2>&1); has "a changed file is noticed" "$out" "linoxs.conf has changed since $N was made"

cd "$tmp/other/$N" || exit 1; echo 'image alpine:3' >linoxs.conf
check "another project of that name" "$(L up --yes hostname </dev/null 2>/dev/null) $(cd "$P" && L up hostname </dev/null 2>/dev/null)" "$N-2 $N"
mkdir "$tmp/third"; cd "$tmp/third" || exit 1
no() { printf "$2" >linoxs.conf; out=$(L up --yes true </dev/null 2>&1); has "$1" "$? $out" "125 linoxs: $3"; }
no "name is taken" "image alpine:3\nname $N\n" "$N already exists, and is not this project's"
no "an unknown word" 'image alpine:3\nprivileged true\n' "linoxs.conf:2: privileged: not known here"
ln -s "$tmp/secret" in; printf 'image alpine:3\nenv-file in/env\nvolume ../secret:/a\nvolume data:/b\n' >linoxs.conf; out=$(L up </dev/null 2>&1)
check "a file and a folder outside, not a named volume" "$(echo "$out" | grep NOTE | sed "s,$tmp,,")" "NOTE: shares a folder of this Mac outside the project: /secret
NOTE: reads a file outside the project: /secret/env"
no "no image" 'mem 1G\n' "linoxs.conf: names no image"
no "no value" 'image\n' "linoxs.conf:1: image needs a value"
no "a hidden command (escape sequence)" 'image alpine:3\nsetup bad\033[2K\n' "linoxs.conf:2: has a character that cannot be seen"
no "a hidden command (text turned round)" 'image alpine:3\nsetup \342\200\256bad\n' "linoxs.conf:2: has a character that cannot be seen"
no "a hidden command (carriage return)" 'image alpine:3\nsetup bad\r# good\n' "linoxs.conf:2: has a character that cannot be seen"
no "a directory as --root" 'image alpine:3\nroot /\n' "linoxs.conf:2: root: not known here"
printf 'image alpine:3\nname %s-named\nworkdir /tmp\nno-net\n' $N >linoxs.conf
check "name, workdir, no-net" "$(L up --yes sh -c 'hostname; pwd; ls /sys/class/net | grep -c eth' </dev/null 2>/dev/null | xargs)" "$N-named /tmp 0"
[ $fails = 0 ] && echo PASS || { echo "FAIL ($fails)"; exit 1; }
