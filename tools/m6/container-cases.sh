# The same command lines for docker and linoxs (container-test.sh compares).
# $D: the command. Prints "== CASE", then standard output and exit status.
# Messages on standard error differ and are not compared.
c() { echo "== $*"; "$@" 2>/dev/null; echo "status $?"; }
s() { printf '== %s\n' "$1" | sed "s/[0-9a-f]\{64\}/ID/g"; sh -c "$1" 2>/dev/null; echo "status $?"; }
until_up() { i=0; while [ $i -lt 100 ] && ! $D logs "$1" 2>/dev/null | grep -q "$2"; do sleep 0.1; i=$((i+1)); done; }
export D T
A=alpine:3
NAMES='{{.Names}} {{.State}}'

s '$D run --name c1 alpine:3 sh -c "echo out; echo err >&2; exit 3"'
c $D ps -a --format "$NAMES"
c $D ps --format "$NAMES"
s '$D ps -a --format "{{.Status}}" | cut -d" " -f1,2'
s '$D ps -a --format "table {{.Names}}\t{{.Image}}\t{{.Command}}"'
s '$D ps -a --no-trunc --format "{{.Command}}"'
c $D logs c1
s '$D logs c1 2>&1 >/dev/null'
s '$D logs -t c1 | sed "s/^[-0-9]*T[0-9:.]*Z /TIME /"'
c $D wait c1
c $D run --name c1 $A true
c $D start -a c1
# which of the two came last is not certain, in docker either
s '$D logs --tail 1 c1 2>&1 | wc -l | tr -d " "'
s '$D logs c1 | wc -l | tr -d " "'
c $D rm c1
c $D rm c1
c $D ps -a --format "$NAMES"

echo "== detached"; id=$($D run -d --name c2 -e V=1 -w /tmp -u 1000:1000 -h box $A sh -c 'echo up; cat; sleep 300'); echo ${#id}
until_up c2 up
s '[ "$($D ps -q)" = "$('"printf %.12s $id"')" ] && echo short id'
s '[ "$($D ps -q --no-trunc)" = '"$id"' ] && echo long id'
c $D exec c2 sh -c 'echo $V $PWD $(id -u):$(id -g) $(hostname)'
c $D exec -u 0 -w / -e V=2 c2 sh -c 'echo $V $PWD $(id -u)'
c $D exec c2 sh -c 'exit 7'
c $D exec c2 nosuchprogram
s 'echo text | $D exec c2 cat'
s 'echo text | $D exec -i c2 cat'
s 'printf "a\nb\n" | while read x; do $D exec c2 echo $x; done'
c $D exec -t c2 tty
c $D exec c2 tty
c $D exec -d c2 sh -c 'echo made >/tmp/f'
sleep 0.5
c $D exec c2 cat /tmp/f
c $D rm c2
c $D start c2
s '$D exec $(echo '$id' | cut -c1-12) echo by id'
c $D kill -s KILL c2
c $D kill c2
s '$D ps -a --format "{{.Status}}" | cut -d" " -f1,2'
c $D exec c2 true
c $D stop c2
c $D rm -f c2 nosuch
c $D rm nosuch

$D run -d --name c3 $A sh -c 'trap "echo got term; exit 5" TERM; echo up; while :; do sleep 0.1; done' >/dev/null 2>&1; until_up c3 up
c $D stop c3
c $D logs c3
c $D wait c3
c $D restart c3
until_up c3 'up.*' ; sleep 0.5
c $D ps --format "$NAMES"
c $D kill -s TERM c3
c $D wait c3
c $D rm c3
$D run -d --name c4 --stop-signal USR1 $A sh -c 'trap "echo got usr1; exit 6" USR1; echo up; while :; do sleep 0.1; done' >/dev/null 2>&1; until_up c4 up
c $D stop c4
c $D logs c4
c $D start c4
sleep 0.5
c $D stop -s TERM -t 1 c4
c $D rm c4
$D run -d --name c5 $A sh -c 'trap "" TERM; echo up; while :; do sleep 0.1; done' >/dev/null 2>&1; until_up c5 up
c $D stop -t 1 c5
c $D wait c5
c $D rm c5

c $D run --rm --name r1 $A sh -c 'echo x; exit 2'
c $D run --rm --name r1 $A true
$D run -d --rm --name r2 $A sleep 300 >/dev/null 2>&1
c $D stop -t 0 r2
sleep 0.5
$D run -d --rm --name r3 $A sleep 300 >/dev/null 2>&1
c $D kill r3
sleep 0.5
$D run -d --rm --name r4 $A sleep 0.5 >/dev/null 2>&1
sleep 2
s '$D run -d --rm --name r5 alpine:3 nosuchprogram | wc -l | tr -d " "'
c $D create --rm --name r6 nosuch:image:name
c $D ps -a --format "$NAMES"
s '$D create --rm --name r7 alpine:3 echo made | wc -c | tr -d " "'
c $D ps -a --format "$NAMES"
c $D start -a r7
sleep 0.5
c $D ps -a --format "$NAMES"

s '$D create --name k1 alpine:3 sh -c "echo n >>/n; wc -l </n" | wc -c | tr -d " "'
s '$D ps -a --format "{{.Status}}"'
c $D start -a k1
c $D start -a k1
c $D rename k1 k2
c $D ps -a --format "$NAMES"
c $D rm k2
$D run -d -i --name k3 $A cat >/dev/null 2>&1; sleep 0.5
c $D ps --format "$NAMES"
# input ends, but not the container's (it was started with -d): until rm
(echo through | $D attach k3 >$T/k3 2>/dev/null) & until_up k3 through; sleep 0.5
c $D ps --format "$NAMES"
c $D rm -f k3
wait $!	# docker may miss the output itself: not compared
$D run -d -t --name k4 $A sh >/dev/null 2>&1; sleep 0.5
c $D ps --format "$NAMES"
c $D rm -f k4
$D run -d --name k5 $A sh >/dev/null 2>&1; sleep 1
c $D ps -a --format "$NAMES"
$D run -d --name k6 -p 18391:80 -p 18392:53/udp $A sleep 300 >/dev/null 2>&1
s '$D port k6 80 | sed "s/.*://" | sort -u'
s '$D port k6 53/udp | sed "s/.*://" | sort -u'
c $D port k6 81
c $D container ls --filter name=k6 --format "$NAMES"
c $D ps -a --filter status=exited --format "$NAMES"
c $D ps -a --filter name=^k5 --format "$NAMES"
c $D ps -l --format "$NAMES"
s '$D container prune -f | head -1'
c $D ps -a --format "$NAMES"
s '$D rm -f $($D ps -aq) | wc -l | tr -d " "'
s '$D run --cidfile $T/cid --name k7 alpine:3 true; wc -c <$T/cid | tr -d " "'
s '$D run --entrypoint echo --name k8 alpine:3 a b; $D start -a k8'
s '$D run -d --name k9 alpine:3 seq 1 200000 >/dev/null; $D logs -f k9 | tail -1; $D logs -n 2 k9; $D logs k9 | wc -l | tr -d " "'
c $D rm k7 k8 k9
