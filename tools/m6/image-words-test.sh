#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# docker's save, import, push and info (plan B.5): an archive that linoxs and
# real docker (docker:dind inside linoxs) both load, an image made of a tar of
# files, and a round trip through a registry:2 run by linoxs. Needs Docker Hub.
# Ports 21000-21099. PASS/FAIL per check.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
X=build/host/linoxs
P=iw$$
T=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-iw.XXXXXX")
bad=0
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; bad=1; fi; }
cleanup() {
	"$X" rm -f $P-src $P-reg >/dev/null 2>&1
	"$X" rmi $P/saved:1 $P/imp:1 $P/imp:2 localhost:21077/$P/imp:1 >/dev/null 2>&1
	rm -rf "$T"
}
trap cleanup EXIT
"$X" pull alpine:3 >/dev/null 2>&1

# save, and load back
"$X" save -o "$T/a.tar" alpine:3
check "save writes an archive" "$?" 0
check "save has docker's and OCI's index" "$(tar -tf "$T/a.tar" | grep -c -x -e manifest.json -e index.json -e oci-layout)" 3
"$X" load "$T/a.tar" $P/saved:1 >/dev/null 2>&1
check "linoxs load takes it" "$("$X" run --rm $P/saved:1 cat /etc/alpine-release)" "$("$X" run --rm alpine:3 cat /etc/alpine-release)"
check "save to a terminal is refused" "$(script -q /dev/null "$X" save alpine:3 </dev/null 2>&1 | grep -c 'cowardly refusing')" 1

# import: a container's files, with changes; also gzip and standard input
"$X" run --name $P-src alpine:3 sh -c 'echo hello > /greeting; adduser -D -u 1234 kim; touch /home/kim/f; chown kim /home/kim/f'
"$X" export -o "$T/fs.tar" $P-src
gzip -k "$T/fs.tar"
id=$("$X" import -c 'CMD ["cat","/greeting"]' -c 'ENV A=1' -c 'WORKDIR /home' -m note "$T/fs.tar.gz" $P/imp:1 2>/dev/null)
check "import prints the image's ID" "$(echo "$id" | grep -c '^sha256:[0-9a-f]\{64\}$')" 1
check "import: its default command" "$("$X" run --rm $P/imp:1)" hello
check "import: ENV, WORKDIR and owners" "$("$X" run --rm $P/imp:1 sh -c 'echo $A $(pwd) $(stat -c %u /home/kim/f)')" "1 /home 1234"
check "import: the message in history" "$("$X" history $P/imp:1 | grep -c note)" 1
cat "$T/fs.tar" | "$X" import - $P/imp:2 >/dev/null 2>&1
check "import from standard input" "$("$X" run --rm $P/imp:2 cat /greeting)" hello
check "import without a name is refused" "$("$X" import "$T/fs.tar" >/dev/null 2>&1; echo $?)" 125

# push to a registry run by linoxs, and pull it back
"$X" run -d --name $P-reg -p 127.0.0.1:21077:5000 registry:2 >/dev/null 2>&1
i=0; until curl -sf http://127.0.0.1:21077/v2/ >/dev/null || [ $i = 120 ]; do i=$((i + 1)); sleep 0.5; done
"$X" tag $P/imp:1 localhost:21077/$P/imp:1
check "push: docker's lines" "$("$X" push localhost:21077/$P/imp:1 | sed 's/^[0-9a-f]\{12\}:/L:/; s/digest: sha256:[0-9a-f]*/digest: D/; s/size: [0-9]*/size: N/')" \
	"The push refers to repository [localhost:21077/$P/imp]
L: Pushed
1: digest: D size: N"
check "push again: the layer is there" "$("$X" push localhost:21077/$P/imp:1 | grep -c 'Layer already exists')" 1
check "push -q" "$("$X" push -q localhost:21077/$P/imp:1)" "localhost:21077/$P/imp:1"
check "the registry has it" "$(curl -s http://127.0.0.1:21077/v2/$P/imp/tags/list)" "{\"name\":\"$P/imp\",\"tags\":[\"1\"]}"
"$X" rmi localhost:21077/$P/imp:1 >/dev/null 2>&1
check "pull it back and run it" "$("$X" run --rm localhost:21077/$P/imp:1 2>/dev/null)" hello

# info
check "info --format" "$("$X" info -f '{{.OSType}} {{.Architecture}}')" "linux aarch64"
check "info --format json" "$("$X" system info --format json | python3 -I -c 'import json,sys; print(json.load(sys.stdin)["OSType"])')" linux

# real docker loads what linoxs saved
out=$(tools/lib/timeout.pl 300 "$X" run -m 2G --image docker:dind -v "$T:/t:ro" --entrypoint sh -- -c '
	mkdir -p /var/lib/docker && mount -t tmpfs none /var/lib/docker
	dockerd >/tmp/d.log 2>&1 & i=0
	until docker version >/dev/null 2>&1; do i=$((i + 1)); [ $i = 240 ] && exit 1; sleep 0.25; done
	docker load -i /t/a.tar && docker run --rm alpine:3 cat /etc/alpine-release' </dev/null 2>&1)
check "docker load takes it" "$(echo "$out" | grep -c -e '^Loaded image: alpine:3$' -e '^3\.[0-9]*\.[0-9]*$')" 2
[ $bad = 0 ] && echo PASS || { echo FAIL; exit 1; }
