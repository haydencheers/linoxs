#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# linoxs build: Dockerfiles built by BuildKit in a container (decision 0026).
#
#   tools/build/build-test.sh [--measure]
#
# Fetches moby/buildkit and alpine:3.21 from Docker Hub, and Alpine's packages,
# the first time. Uses the caches linoxs-buildkit (and -2, for two builds at
# once) in LINOXS_HOME (default build/m6/store2). Prints PASS/FAIL per check,
# then PASS or FAIL; exit status 1 on any failure. --measure: a first build,
# and the same again from the cache, three times each.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
X="$root/build/host/linoxs"; P=lxbt$$; fails=0
tmp=$(cd "$(mktemp -d "${TMPDIR:-/tmp}/linoxs-build.XXXXXX")" && pwd -P)
L() { tools/lib/timeout.pl 600 "$X" "$@"; }
end() {
	L rmi $P-a $P-b $P-c $P-d $P-e $P-f $P-g $P-h:1 $P-h:2 $P-i $P-j $P-k >/dev/null 2>&1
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

# A context with a file to copy, one to leave out (.dockerignore), and two stages
c="$tmp/ctx"; mkdir -p "$c/sub"
echo kept >"$c/sub/kept.txt"; echo secret-left-out >"$c/left-out.txt"; echo left-out.txt >"$c/.dockerignore"
cat >"$c/Dockerfile" <<'EOF'
FROM alpine:3.21 AS base
RUN apk add --no-cache jq
ARG GREETING=default
RUN echo "$GREETING" >/greeting
COPY . /ctx/
FROM base AS final
RUN echo final >/stage
CMD ["sh", "-c", "cat /greeting /stage; ls /ctx | sort | tr '\\n' ' '; echo '{\"a\":1}' | jq -c ."]
EOF

out=$(L build -t $P-a "$c" 2>&1); st=$?
check "a Dockerfile builds (status)" "$st" 0
has "and BuildKit's progress is shown" "$out" "exporting"
check "the image runs: ARG's default, both stages, COPY without what .dockerignore leaves out" \
	"$(L run --rm $P-a 2>&1)" "default
final
Dockerfile sub {\"a\":1}"
check "it is in linoxs images" "$(L images | awk -v n=$P-a '$1 == n ":latest" { print "there" }')" there

out=$(L build -t $P-b --build-arg GREETING=hello --target base "$c" 2>&1)
check "--build-arg and --target: only the first stage, with the value" \
	"$(L run --rm $P-b sh -c 'cat /greeting; ls /stage 2>/dev/null || echo no-stage')" "hello
no-stage"
export GREETING=from-here
L build -q -t $P-c --build-arg GREETING "$c" >/dev/null 2>&1
check "--build-arg NAME takes its value from here" "$(L run --rm $P-c cat /greeting)" from-here
unset GREETING

out=$(L build -q -t $P-d "$c" 2>"$tmp/q.err")
check "-q: the name only, on standard output" "$out" "$P-d"
check "-q: nothing on standard error" "$(cat "$tmp/q.err")" ""

# -f: a Dockerfile outside the context; - : one from standard input
mkdir "$tmp/other"; printf 'FROM alpine:3.21\nCOPY sub/kept.txt /k\nLABEL made.by=linoxs-test\n' >"$tmp/other/Build.file"
L build -q -t $P-e -f "$tmp/other/Build.file" --label extra=yes "$c" >/dev/null 2>&1
check "-f: a Dockerfile elsewhere, with the context's files" "$(L run --rm $P-e cat /k)" kept
labels=$(L inspect $P-e 2>&1)
has "LABEL in the Dockerfile" "$labels" '"made.by": "linoxs-test"'
has "--label" "$labels" '"extra": "yes"'
printf 'FROM alpine:3.21\nRUN echo from-stdin >/s\n' | L build -q -t $P-f - >/dev/null 2>&1
check "a Dockerfile on standard input, without a context" "$(L run --rm $P-f cat /s)" from-stdin
printf 'FROM alpine:3.21\nCOPY sub/kept.txt /k\n' | L build -q -t $P-g -f - "$c" >/dev/null 2>&1
check "-f -: the Dockerfile on standard input, the context a folder" "$(L run --rm $P-g cat /k)" kept

L build -q -t $P-h:1 -t $P-h:2 "$c" >/dev/null 2>&1
check "two -t: both names" "$(L images | awk -v n=$P-h '$1 == n ":1" || $1 == n ":2" { print $2 }' | sort -u | wc -l | tr -d ' ')" 1

# Secrets: seen while building, not kept in the image
echo file-secret >"$tmp/s.txt"
cat >"$tmp/other/Secret.file" <<'EOF'
FROM alpine:3.21
RUN --mount=type=secret,id=one --mount=type=secret,id=two \
	cat /run/secrets/one /run/secrets/two | sha256sum | cut -c1-12 >/seen
EOF
export TOKEN=env-secret
L build -q -t $P-i -f "$tmp/other/Secret.file" --secret id=one,src="$tmp/s.txt" --secret id=two,env=TOKEN "$c" >/dev/null 2>&1
want=$(printf 'file-secret\nenv-secret' | shasum -a 256 | cut -c1-12)
check "--secret from a file and from a variable, while building" "$(L run --rm $P-i cat /seen)" "$want"
check "and not in the image" "$(L run --rm $P-i sh -c 'ls /run/secrets 2>/dev/null | wc -l' | tr -d ' ')" 0
unset TOKEN

# -o: the result's files, not an image
L build -q -o "$tmp/files" --target base "$c" >/dev/null 2>&1
check "-o DIR: the files of the result" "$(cat "$tmp/files/greeting" 2>&1)" default

# What goes wrong
printf 'FROM alpine:3.21\nRUN exit 3\n' >"$tmp/other/Fail.file"
out=$(L build -t $P-j -f "$tmp/other/Fail.file" "$c" 2>&1); st=$?
check "a failing RUN: status not 0, and no image" "$st:$(L images | grep -c "^$P-j:latest ")" "1:0"
has "with BuildKit's reason" "$out" "exit code: 3"
out=$(L build --platform linux/amd64 "$c" 2>&1)
has "--platform linux/amd64 is refused" "$out" "linux/arm64 only"
out=$(L build https://example.invalid/repo.git 2>&1)
has "a URL as context is refused" "$out" "does not fetch contexts"
out=$(L build "$tmp/other" 2>&1)
has "a folder without a Dockerfile" "$out" "has no Dockerfile"
out=$(L build --ssh default "$c" 2>&1)
has "an option it does not have" "$out" "is not an option linoxs has"

# docker's other words for it
L buildx build -q -t $P-k "$c" >/dev/null 2>&1
check "linoxs buildx build" "$(L images | grep -c "^$P-k:latest ")" 1
L rmi $P-k >/dev/null 2>&1
L image build -q -t $P-k "$c" >/dev/null 2>&1
check "linoxs image build" "$(L images | grep -c "^$P-k:latest ")" 1

# Two at once: each its own cache
printf 'FROM alpine:3.21\nRUN sleep 4; echo a >/a\n' >"$tmp/other/A.file"
printf 'FROM alpine:3.21\nRUN sleep 4; echo b >/b\n' >"$tmp/other/B.file"
L build -q -t $P-a -f "$tmp/other/A.file" "$c" >"$tmp/a" 2>&1 & sleep 1
L build -q -t $P-b -f "$tmp/other/B.file" "$c" >"$tmp/b" 2>&1; wait
check "two builds at once" "$(cat "$tmp/a" "$tmp/b")" "$P-a
$P-b"
check "no files of ours are left" "$(ls "$LINOXS_HOME/tmp" 2>/dev/null | grep -c '^build-')" 0

if [ "${1:-}" = --measure ]; then
	printf 'FROM alpine:3.21\nRUN apk add --no-cache python3\nRUN python3 -c "print(1)" >/one\n' >"$tmp/other/M.file"
	for i in 1 2 3; do
		s=$(perl -MTime::HiRes=time -e 'print time')
		L build -q --no-cache -t $P-c -f "$tmp/other/M.file" "$c" >/dev/null 2>&1
		m=$(perl -MTime::HiRes=time -e 'print time')
		L build -q -t $P-c -f "$tmp/other/M.file" "$c" >/dev/null 2>&1
		e=$(perl -MTime::HiRes=time -e 'print time')
		perl -e "printf \"measure: without cache %.2f s, from the cache %.2f s\n\", $m - $s, $e - $m"
	done
fi

[ $fails = 0 ] && echo PASS || echo FAIL
[ $fails = 0 ]
