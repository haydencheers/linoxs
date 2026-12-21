# SPDX-License-Identifier: GPL-2.0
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

# --- cp
W=$T/cpw; mkdir -p $W/d/sub $W/o; cd $W || exit 1
echo one >f; echo two >d/b; ln -s b d/l; chmod 750 d/b; chmod 700 d/sub; printf '' >'d/a name [x]*'
touch -t 202001020304 f d/b
LONG=$(printf 'n%.0s' $(seq 1 120)); mkdir -p d/$LONG; echo long >d/$LONG/$LONG
export W LONG; LS='find /t /r -exec stat -c "%n %a %u:%g %F %s" {} + | sed "s/directory [0-9]*/directory/" | sort'
$D run -d --name box1 $A sh -c 'mkdir -p /t/ex /t/ex2; echo x >/t/file; ln -s /t/ex /t/lnk; ln -s file /t/lf; echo up; exec sleep 300' >/dev/null; until_up box1 up
for x in 'f box1:/t/' 'f box1:/t/new' 'f box1:/nosuch/' 'f box1:/nosuch/x' 'f box1:r' 'd box1:/t/d1' 'd box1:/t/d1' 'd/. box1:/t/d2' \
	'd/. box1:/t/ex' 'd box1:/t/file' 'f box1:/t/lnk' 'f box1:/t/d1' 'd/l box1:/t/link' '-L d/l box1:/t/followed' 'nosuch box1:/t' \
	'f nosuch:/t' 'f d' 'box1:/t box1:/r' 'f box1:/t/lf' 'd/ box1:/t/slash' '-q f box1:/t/quiet' '-a d box1:/t/ex2'; do c $D cp $x; done
s '$D exec box1 sh -c "'"$(echo "$LS" | sed 's/"/\\"/g')"'" | grep -v "/ex2/"'
s '$D exec box1 cat /t/d1/b /t/file /t/followed /t/d1/$LONG/$LONG'
s '$D exec box1 stat -c "%Y" /t/new /t/d1/b | sort -u | wc -l | tr -d " "'
s 'tar -cf - f d | $D cp - box1:/t/ex2; $D exec box1 sh -c "ls /t/ex2; cat /t/ex2/d/b"'
s 'echo no tar | $D cp - box1:/t'
s 'tar -cf - f | $D cp - box1:/t/none'
s '$D cp box1:/t/d1 - | tar -tf - | sort'
s '$D cp box1:/t/new - | tar -xOf - new'
$D exec box1 sh -c 'cd /t/d1; ln b hard; mkfifo p; rm p; chmod 751 b; dd if=/dev/urandom of=big bs=1M count=20 2>/dev/null'
for x in 'box1:/t/new o/' 'box1:/t/new o/as' 'box1:/t/d1 o/d1' 'box1:/t/d1 o/d1' 'box1:/t/d1/. o/d2' 'box1:/t/nosuch o' 'box1:/t/d1 o/as' \
	'box1:/t/d1/l o/l' '-L box1:/t/d1/l o/ll' 'box1:/t/new o/nodir/' 'box1:/t/new o/no/dir' 'box1:/t/lnk o/lnk' 'box1:/t/lnk/. o/in' 'box1:t/new o/rel'; do c $D cp $x; done
s 'find o | sort; cat o/as o/rel o/ll o/d1/$LONG/$LONG; ls -ld o/d1/b o/d1/sub | cut -c1-10; readlink o/l; readlink o/lnk'
s '[ "$($D exec box1 md5sum /t/d1/big | cut -c1-32)" = "$( (md5sum o/d1/big || md5 -q o/d1/big) 2>/dev/null | cut -c1-32)" ] && echo the same'
# of one that is stopped, or was never started
$D create --name box2 $A sh -c 'cat /early' >/dev/null
c $D cp f box2:/early
c $D start -a box2
c $D cp box2:/early o/early
c $D ps -a --filter name=box2 --format "$NAMES"
s 'cat o/early'

# --- diff: of the image's files, what was added, changed or deleted
c $D diff box2
$D run --name dif $A sh -c 'echo hi >/root/new; rm -rf /media; chmod 700 /srv; mkdir -p /opt/a/b; echo x >>/etc/motd; ln -s /x /usr/lnk; mv /bin/ls /sbin/ls2' >/dev/null
s '$D diff dif | sort'
c $D rm dif
c $D diff dif

# --- top
s '$D top box1 | tail -n +2 | awk "{print \$NF}"'
c $D top box2

# --- labels
$D run -d --name lab -l a=b --label only -l c=d=e $A sleep 300 >/dev/null
for x in label=a label=a=b label=a=x label=only label=zz label=c=d=e; do c $D ps --filter $x --format '{{.Names}}'; done
c $D ps --filter name=lab --format '{{.Labels}}'

# --- inspect
$D run -d --name ins -e 'Q=a "b"' -w /tmp -u 1000:1000 -h box -p 18393:80 -v $W:/m:ro -l a=b --tmpfs /scratch -m 512m \
	--add-host h:1.2.3.4 --stop-timeout 3 $A sleep 300 >/dev/null
c $D inspect nosuch1
for x in '{{.State.Status}} {{.State.Running}} {{.State.ExitCode}} {{.Name}} {{.Path}} {{.Args}}' '{{.Config.Env}}' '{{json .Config.Env}}' \
	'{{json .Config.Labels}} {{index .Config.Labels "a"}} [{{index .Config.Labels "zz"}}]' '{{.Nope}}' '{{.State.Nope}}' '{{nofunc .}}' '{{if' \
	'{{range .Config.Env}}<{{.}}>{{end}}' '{{range $i, $e := .Config.Env}}{{$i}}={{$e}};{{end}}' \
	'{{range $p, $c := .NetworkSettings.Ports}}{{$p}} -> {{(index $c 0).HostPort}}{{end}}' '{{(index (index .NetworkSettings.Ports "80/tcp") 0).HostPort}}' \
	'{{.Config.User}} {{.Config.WorkingDir}} {{.Config.Hostname}} {{.Config.Image}} {{.Config.Cmd}} {{json .Config.Entrypoint}}' \
	'{{json .HostConfig.PortBindings}} {{.HostConfig.Memory}} {{.HostConfig.AutoRemove}} {{.HostConfig.NetworkMode}} {{json .HostConfig.ExtraHosts}} {{.HostConfig.RestartPolicy.Name}}' \
	'{{range .Mounts}}{{.Type}} {{.Destination}} {{.RW}} {{.Mode}}{{println}}{{end}}' '{{json .HostConfig.Tmpfs}}' '{{.Config.StopTimeout}}' \
	'{{if .State.Running}}yes{{else}}no{{end}} {{if not .State.Paused}}a{{else if .State.Dead}}b{{end}}' \
	'{{if .State.Paused}}a{{else if .State.Running}}b{{else}}c{{end}}' '{{with .State}}{{.Status}}{{end}}' '{{len .Args}} {{len .Name}}' \
	'{{join .Args ","}} {{upper .Path}} {{.Path | printf "%s-%q"}}' '{{printf "%s:%d" .Path .State.ExitCode}}' '{{eq .State.Status "running"}} {{ne .Path "x"}}' \
	'{{- /* note */ -}} a {{- .Path -}} b' '{{$s := .State}}{{$s.Status}} {{$.Path}}' '{{and .State.Running .Path}} {{or .State.Dead "x"}}' \
	'{{range .HostConfig.Dns}}x{{else}}none{{end}}' '{{index .Args 5}}' '{{"}}"}}' '{{split .Name "s"}}'; do c $D inspect -f "$x" ins; done
s '$D inspect ins | grep -E "^        \"(Path|Name|Platform|RestartCount)\""'
s '$D inspect --type image ins; $D inspect --type container alpine:3'
s '$D inspect -f "{{.Name}}" ins nosuch1 box2'
s '$D inspect -f "{{.State.Status}} {{.State.StartedAt}}" box2 | cut -d" " -f1'
c $D container inspect -f '{{.State.Status}}' ins
c $D image inspect -f '{{.RepoTags}} {{.Os}}/{{.Architecture}} {{.Config.Cmd}} {{.Config.Env}} {{len .RootFS.Layers}}' $A
c $D image inspect nosuch1
s '$D inspect -f "{{.RootFS.Layers}}" alpine:3 | cut -c1-8'
$D volume create vins >/dev/null
c $D volume inspect -f '{{.Name}} {{.Driver}} {{.Scope}}' vins
c $D volume inspect nosuch1
c $D volume rm vins
# --- pause, update, published ports
$D run -d --name pa1 -m 128m --expose 81 --expose 82/udp $A sh -c 'i=0; while :; do i=$((i+1)); echo $i >/m; mv /m /n; sleep 0.05; done' >/dev/null
sleep 0.5
c $D unpause pa1
c $D pause pa1
c $D pause pa1
s '$D ps --filter name=pa1 --format "{{.Status}} {{.State}}" | sed "s/^Up .* (/Up (/"'
c $D ps --filter status=paused --format '{{.Names}}'
c $D ps --filter status=running --filter name=pa1 --format '{{.Names}}'
c $D inspect -f '{{.State.Status}} {{.State.Paused}} {{.State.Running}}' pa1
c $D inspect -f '{{json .Config.ExposedPorts}}' pa1
c $D exec pa1 true
c $D start pa1
c $D rm pa1
c $D unpause pa1
s 'a=$($D exec pa1 cat /n); sleep 0.5; b=$($D exec pa1 cat /n); [ "$b" -gt "$a" ] && echo goes on'
c $D pause pa1
c $D stop -t 1 pa1
s '$D ps -a --filter name=pa1 --format "{{.State}}"'
c $D pause pa1
c $D pause nosuch1
c $D start pa1
c $D pause pa1
c $D kill pa1
c $D wait pa1
c $D update
c $D update pa1
c $D update -m 3m pa1
c $D update --cpus x pa1
c $D update --cpus 2 nosuch1
# docker in linoxs adds a remark on the kernel it runs on
s '$D update --memory 256m --cpus 2 pa1 | grep -v "Your kernel"'
c $D inspect -f '{{.HostConfig.Memory}} {{.HostConfig.NanoCpus}}' pa1
c $D start pa1
c $D rm -f pa1
$D run -d --name pb1 -P --expose 81 --expose 83 -p 18394:83 $A sleep 100 >/dev/null
s '$D port pb1 | sed "s/ -> .*:/ /; s/ [3-6][0-9]*/ N/" | sort -u'
c $D rm -f pb1
c $D volume prune -f
# --- images, history, export
c $D images --format '{{.Repository}}:{{.Tag}}' alpine:3
c $D images --format 'table {{.Repository}} {{.Tag}}' --filter reference='alp*:3' --filter dangling=false
c $D images -q --filter dangling=true
s '$D images -q alpine:3 | wc -c | tr -d " "'
c $D images --format '{{.Repository}}' alpine:nosuch
c $D history --format '{{.CreatedBy}}|{{.Comment}}' alpine:3
c $D history --no-trunc --format '{{.CreatedBy}}' alpine:3
s '$D history -q alpine:3 | tail -n +2'
c $D history nosuch:1
c $D rmi nosuch:1
c $D rmi -f nosuch:1
c $D pull -q alpine:3
cd $W; echo mine >one
$D run --name ex1 -v $W/one:/mounted -v exv:/vol $A sh -c 'echo a >/new; ln /new /hard; ln -s new /soft; echo v >/vol/v; mkdir "/d d"; chown 12:34 /new; chmod 4755 /bin/busybox; rm /etc/motd' >/dev/null
s '$D export ex1 | tar tf - | grep -v "^dev/\|^.dockerenv\|^proc/\|^sys/" | sort'
s '$D export ex1 | tar xOf - new mounted'
c $D export -o ex1.tar ex1
s 'tar xOf ex1.tar new; ls ex1.tar*'
c $D export nosuch
c $D export
c $D export -o /nosuch/x ex1
c $D rm ex1
c $D volume rm exv
# --- options of logs and volume
$D run --name lg1 $A sh -c 'echo one; echo err >&2; sleep 2; echo two; sleep 2; echo three' >/dev/null 2>&1
s 't=$($D logs -t lg1 2>/dev/null | sed -n "s/ two//p"); $D logs --since "$t" lg1; echo; $D logs --until "$t" lg1 | head -1; $D logs --since "${t%.*}Z" lg1 | tail -2; TZ=UTC $D logs --since "${t%.*}" lg1 | tail -1'
c $D logs --since 1h lg1
c $D logs --until 1h lg1
c $D logs --since 2020-01-01 --until 2020-01-02T10:30 lg1
c $D logs --since 2020-01-01T10:30:15.5+02:00 -n 1 lg1
c $D logs --since 1577836800 lg1
c $D logs --since 99999999999 lg1
c $D logs --since yesterday lg1
c $D logs --details lg1
s '$D logs --details -t -n 1 lg1 | sed "s/^[-0-9]*T[0-9:.]*Z /TIME /"'
s '$D logs -f --until 1s lg1 | wc -l | tr -d " "'
c $D rm lg1
$D volume create va1 >/dev/null; $D volume create vb1 >/dev/null; $D create --name vu1 -v va1:/v $A true >/dev/null
c $D volume ls --filter name=va1 --format '{{.Name}} {{.Driver}} {{.Scope}}'
c $D volume ls -q -f name=va -f name=vb
c $D volume ls -q -f dangling=true -f name=v.1
c $D volume ls -q -f dangling=false
c $D volume ls -q -f driver=nosuch
c $D volume ls --format 'table {{.Name}} {{.Driver}}' -f name=vb1
c $D volume ls -f nosuch=1
c $D volume rm va1
c $D volume rm nosuch1
c $D volume rm -f nosuch1 vb1
c $D rm vu1
c $D volume rm va1
# --- label files, volumes of another, quotas, keys
printf '# a remark\na=1\n\n  b=two words\nc\na=3\n' >lf
$D run --name vf1 -v $W/d:/dd -v vfn:/vol --tmpfs /tt $A sh -c 'echo v >/vol/v' >/dev/null
$D create --name lf1 --label-file lf -l b=x -l d= $A true >/dev/null
c $D inspect -f '{{json .Config.Labels}}' lf1
c $D run --rm --volumes-from vf1 $A sh -c 'cat /vol/v; ls -d /dd /tt; echo w >/vol/w'
c $D run --rm --volumes-from vf1:ro $A sh -c 'cat /vol/w; touch /vol/x /dd/x 2>/dev/null; echo $?'
c $D run --rm --volumes-from vf1 --tmpfs /vol $A ls /vol
c $D run --rm --volumes-from nosuch1 $A true
c $D run --rm --volumes-from vf1:no $A true
c $D run --rm --label-file nosuch1 $A true
c $D run --rm --cpu-quota 150000 $A true
c $D run --rm --cpu-quota 50000 --cpu-period 20000 $A true
c $D run --rm --cpu-quota 100 $A true
c $D run --rm --cpu-quota 50000 --cpus 1 $A true
c $D run --rm --cpu-quota x $A true
c $D update --cpu-quota 200000 lf1
c $D update --cpu-quota 200000 --cpus 1 lf1
c $D run --rm --detach-keys nokey $A true
c $D run --rm --detach-keys ctrl-a,b $A echo keys
c $D attach --no-stdin nosuch1
c $D rm lf1 vf1
c $D volume rm vfn
# --- health checks, stats
H='{{.State.Health.Status}} {{.State.Health.FailingStreak}}'
until_health() { i=0; while [ $i -lt 200 ] && [ "$($D inspect -f '{{.State.Health.Status}}' "$1" 2>/dev/null)" != "$2" ]; do sleep 0.05; i=$((i+1)); done; echo "$1 is $2"; }
c $D run --rm --health-interval 1 $A true
c $D run --rm --health-interval 10us $A true
c $D run --rm --health-retries -1 $A true
c $D run --rm --no-healthcheck --health-cmd x $A true
$D run -d --name he1 --health-cmd 'echo looked; test -e /ok' --health-interval 500ms --health-retries 2 --health-timeout 1m30s $A sleep 300 >/dev/null
s '$D ps --filter name=he1 --format "{{.Status}}" | sed "s/.*(/(/"'
c $D inspect -f "$H" he1
c $D inspect -f '{{json .Config.Healthcheck}}' he1
until_health he1 unhealthy
s '$D ps --filter name=he1 --format "{{.Status}}" | sed "s/.*(/(/"'
c $D ps --filter health=unhealthy --format '{{.Names}}'
c $D ps --filter health=healthy --format '{{.Names}}'
c $D inspect -f '{{with index .State.Health.Log 0}}{{.ExitCode}} {{json .Output}}{{end}}' he1
$D exec he1 touch /ok; until_health he1 healthy
c $D inspect -f "$H" he1
c $D ps --filter health=healthy --format '{{.Names}}'
c $D kill he1
c $D wait he1
c $D inspect -f "$H" he1
s '$D ps -a --filter name=he1 --format "{{.Status}}" | cut -d" " -f1,2'
$D run -d --name he2 --health-cmd 'echo part; sleep 20' --health-interval 200ms --health-timeout 1s --health-retries 1 $A sleep 300 >/dev/null
until_health he2 unhealthy
c $D inspect -f '{{with index .State.Health.Log 0}}{{.ExitCode}} {{json .Output}}{{end}}' he2
# within the start period failures do not count
$D run -d --name he3 -u 1000 -w /tmp -e V=v --health-cmd 'echo $V $PWD $(id -u); false' --health-start-period 60s --health-start-interval 200ms --health-retries 1 $A sleep 300 >/dev/null
i=0; while [ $i -lt 200 ] && [ "$($D inspect -f '{{len .State.Health.Log}}' he3)" -lt 3 ]; do sleep 0.05; i=$((i+1)); done
c $D inspect -f "$H" he3
c $D inspect -f '{{with index .State.Health.Log 0}}{{.ExitCode}} {{json .Output}}{{end}}' he3
$D run -d --name he4 --no-healthcheck $A sleep 300 >/dev/null
c $D inspect -f '{{json .Config.Healthcheck}} {{json .State.Health}} {{if .State.Health}}has{{else}}has none{{end}}' he4
s '$D inspect he4 | grep -c "\"Health\""'
s '$D ps -a --filter health=none --format "{{.Names}}" | grep he'
s '$D stats --no-stream --format "table {{.Name}}\t{{.PIDs}}" he4'
c $D stats --no-stream --format '{{.Name}} {{.Container}} {{.PIDs}} {{.NetIO}}' he1
s '$D stats --no-stream --no-trunc --format "{{.ID}}" he4 | wc -c | tr -d " "'
s '$D stats --no-stream he4 | head -1 | tr -s " "'
s '$D stats --no-stream --format "{{.CPUPerc}} {{.MemUsage}} {{.MemPerc}}" he4 | sed "s/[0-9.][0-9.]*/N/g; s/[KMG]iB/B/g"'
c $D stats --no-stream nosuch1
c $D stats --no-stream --format '{{.Nope}}' he4
s '$D stats --no-stream --format "{{.Name}}" | grep -c he'
c $D rm -f he1 he2 he3 he4
cd /
c $D rm -f box1 box2 lab ins
