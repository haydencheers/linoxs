# SPDX-License-Identifier: GPL-2.0
# Runs in the docker:dind image (docker-test.sh): start dockerd, use it.
check() { if [ "$2" = "$3" ]; then echo "PASS  $1"; else echo "FAIL  $1: got '$2', want '$3'"; fi; }
# overlay2 cannot use an overlay as its upper layer: give it a tmpfs
mkdir -p /var/lib/docker && mount -t tmpfs none /var/lib/docker
dockerd >/tmp/d.log 2>&1 & d=$!
i=0
until docker version >/dev/null 2>&1; do
	i=$((i + 1))
	if [ $i = 240 ] || ! kill -0 $d 2>/dev/null; then echo "FAIL  dockerd starts"; tail -20 /tmp/d.log; exit 1; fi
	sleep 0.25
done
echo "PASS  dockerd starts"
for i in alpine:3 nginx:alpine; do docker pull -q $i >/dev/null || echo "FAIL  pull $i"; done
check "docker run" "$(docker run --rm alpine:3 echo ok 2>&1)" ok
check "own pid namespace and hostname" "$(docker run --rm -h box alpine:3 sh -c 'echo $$ $(hostname)' 2>&1)" "1 box"
docker run -d --name web -p 8080:80 --memory 64m --cpus 0.5 nginx:alpine >/dev/null 2>&1
i=0
until wget -qO /tmp/page http://127.0.0.1:8080/ 2>/dev/null || [ $i = 80 ]; do i=$((i + 1)); sleep 0.25; done
check "published port" "$(grep -c 'Welcome to nginx' /tmp/page)" 2
check "memory and cpu limits" "$(docker exec web sh -c 'cat /sys/fs/cgroup/memory.max /sys/fs/cgroup/cpu.max' | tr '\n' ' ')" "67108864 50000 100000 "
check "name lookup and HTTP out of a container" "$(docker run --rm alpine:3 wget -qO- http://example.com/ | grep -ci '<html')" 1
check "docker build with RUN" "$(printf 'FROM alpine:3\nRUN apk add --no-cache jq\nCMD echo "{}" | jq -c .\n' | docker build -q -t t - >/dev/null 2>&1; docker run --rm t 2>&1)" "{}"
check "stop" "$(docker stop web 2>&1; docker inspect -f '{{.State.ExitCode}}' web)" "web
0"
