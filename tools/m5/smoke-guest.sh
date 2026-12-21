#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Runs inside a Linux root (under linoxs, or chrooted in a reference VM):
# a smoke test per program. Prints "PASS name", "FAIL name status" or
# "SKIP name" (program not installed); each test's output goes to
# $RES/name.log. TO: per-test timeout in seconds.
RES=${RES:-/results}
TO=${TO:-180}
export HOME=/tmp/home LANG=C.UTF-8
mkdir -p $HOME
cd /tmp

t() {	# t NAME PROGRAM 'SHELL COMMAND'
	if ! command -v "$2" >/dev/null 2>&1; then echo "SKIP $1"; return; fi
	timeout $TO sh -c "$3" >"$RES/$1.log" 2>&1 </dev/null
	s=$?
	if [ $s = 0 ]; then echo "PASS $1"; else echo "FAIL $1 $s"; fi
}
first() { for b; do command -v "$b" >/dev/null 2>&1 && { echo "$b"; return; }; done; echo none; }

t pagesize getconf 'getconf PAGESIZE'
t busybox busybox 'busybox ls / >/dev/null && echo $((6*7))'
t coreutils sort 'seq 100000 | sort -rn | head -1'
t procps ps 'ps aux | wc -l; top -bn1 | head -3'
t iproute2 ip 'ip addr show lo'
t bc bc 'echo "2^200" | bc | tail -1'
t gawk gawk 'gawk "BEGIN{print 2^10}"'
t jq jq 'echo "{\"a\":[1,2,3]}" | jq ".a|add"'
t ripgrep rg 'rg -c root /etc/passwd'
FD=$(first fdfind fd)
t fd $FD "$FD passwd /etc"
t file file 'file /bin/sh'
t less less 'echo x | less -FX'
t xz xz 'head -c 2000000 /dev/urandom >r; xz -T2 -k r && xz -t r.xz'
t zstd zstd 'head -c 2000000 /dev/urandom >z; zstd -q -T2 z && zstd -tq z.zst'
t rsync rsync 'rsync -a /etc/ /tmp/etc2/ && ls /tmp/etc2 | wc -l'
t git git 'git init -q g && cd g && echo hi >f && git add f && git -c user.email=a@b -c user.name=a commit -qm x && git log --oneline | wc -l && git gc -q'
t sqlite sqlite3 'sqlite3 /tmp/db "create table t(x); with recursive c(i) as (select 1 union all select i+1 from c limit 100000) insert into t select i from c; select sum(x) from t;"'
t python python3 'python3 -c "import json,sqlite3,ssl,hashlib,ctypes,mmap,multiprocessing as m; print(m.Pool(2).map(abs,[-1,-2])); print(mmap.PAGESIZE)"'
t perl perl 'perl -MPOSIX -MDigest::SHA=sha256_hex -e "print sysconf(_SC_PAGESIZE), q( ), substr(sha256_hex(q(x)),0,8), qq(\n)"'
t ruby ruby 'ruby -e "require %q(json); require %q(digest); puts JSON.dump([1,2]), Digest::SHA256.hexdigest(%q(x))[0,8]; puts (1..200000).map{|i| i.to_s}.size"'
t node node 'node -e "const c=require(\"crypto\");console.log(c.createHash(\"sha256\").update(\"x\").digest(\"hex\").slice(0,8)); let a=[]; for (let i=0;i<2e6;i++) a.push({i}); console.log(a.length)"'
PHP=$(first php php82 php83)
t php $PHP "$PHP -r 'echo json_encode([1,2]), PHP_EOL, count(range(1,1000000)), PHP_EOL;'"
LUA=$(first lua5.4 lua)
t lua $LUA "$LUA -e 'print(1+1)'"
t tcl tclsh 'echo "puts [expr 6*7]" | tclsh'
t vim vim 'vim -Nu NONE -Es -c "call writefile([\"vimok\"], \"/tmp/v\")" -c "qa!"; cat /tmp/v'
t emacs emacs 'emacs --batch --eval "(princ (+ 1 2))"'
t tmux tmux 'tmux -S /tmp/tm new-session -d "sleep 5" && tmux -S /tmp/tm ls && tmux -S /tmp/tm kill-server'
t htop htop 'htop --version'
t gpg gpg 'mkdir -m 700 -p /tmp/gh && gpg --batch --quiet --homedir /tmp/gh --passphrase "" --quick-gen-key test@example.invalid default default never && gpg --homedir /tmp/gh -k | grep -c test'
t ssh-keygen ssh-keygen 'ssh-keygen -q -t ed25519 -N "" -f /tmp/k && cut -c1-11 /tmp/k.pub'
t curl curl 'curl -sS -o /dev/null -w "%{http_code}\n" http://example.com/'
t wget wget 'wget -q -O /dev/null http://example.com/ && echo ok'
t gcc gcc 'printf "#include <stdio.h>\nint main(void){puts(\"cc ok\");return 0;}\n" >h.c && gcc -O2 -o hc h.c && ./hc'
t go go 'mkdir -p gp && cd gp && printf "package main\nimport (\"fmt\";\"runtime\")\nfunc main(){c:=make(chan int);for i:=0;i<100;i++{go func(i int){c<-i}(i)};s:=0;for i:=0;i<100;i++{s+=<-c};fmt.Println(s,runtime.Version())}\n" >h.go && GOCACHE=/tmp/gocache GOFLAGS=-mod=mod go run h.go'
t rust rustc 'printf "fn main(){let v:Vec<u64>=(1..=100).collect();println!(\"{}\",v.iter().sum::<u64>());}\n" >h.rs && rustc -O -o hr h.rs && ./hr'
t java java 'java -Xshare:auto -XX:+PrintFlagsFinal -version 2>&1 | grep -E "UseLargePages|version" | head -3'
t jemalloc ls 'for l in /usr/lib/aarch64-linux-gnu/libjemalloc.so.2 /usr/lib/libjemalloc.so.2; do [ -f $l ] && LD_PRELOAD=$l ls / >/dev/null && echo "jemalloc ok: $l" && exit 0; done; exit 1'
REDIS=$(first redis-server valkey-server)
t redis $REDIS "$REDIS --port 6390 --save '' --daemonize yes && sleep 1 && ${REDIS%-server}-cli -p 6390 set k v && ${REDIS%-server}-cli -p 6390 get k && ${REDIS%-server}-cli -p 6390 shutdown nosave"
t valkey valkey-server 'valkey-server --port 6391 --save "" --daemonize yes && sleep 1 && valkey-cli -p 6391 ping && valkey-cli -p 6391 shutdown nosave'
t memcached memcached 'memcached -u root -p 11299 -d && sleep 1 && (printf "set k 0 0 1\r\nv\r\nget k\r\nquit\r\n"; sleep 1) | busybox nc 127.0.0.1 11299 | grep -c VALUE'
t nginx nginx 'nginx -t'
t haproxy haproxy 'haproxy -vv | head -2'
t psql psql 'psql --version'
t gdb gdb 'gdb -batch -ex run -ex bt /bin/true'
t strace strace 'strace -f -o /dev/null /bin/true && echo traced'
echo DONE
