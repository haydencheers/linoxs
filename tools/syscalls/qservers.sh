# SPDX-License-Identifier: GPL-2.0
# Inside linoxs-perf:1 (plan P.8, stage 3): one server under load, with or
# without the queue's preload. $1: none | rw | epoll; $2: redis | nginx |
# nginx2 (two workers). Prints M lines; "M requests N" counts all requests.
. /t/sh.inc
case $1 in
none) P= ;;
rw) P=/q/qpreload.so ;;
epoll) P=/q/qpreload.so; E=1 ;;
esac
total=0
case $2 in
redis)
	LD_PRELOAD=$P QPRELOAD_EPOLL=$E redis-server --port 6400 --save '' --appendonly no --daemonize yes \
		--ignore-warnings ARM64-COW-BUG --logfile /tmp/r.log >/dev/null; up 6400
	r() { redis-benchmark -p 6400 -c 20 --csv "$@" | tr -d '"' | awk -F, -v p=$n 'NR>1{print "M redis_" tolower($1) p, $2, "req/s up"}'; }
	n=; r -t set,get -n 200000
	n=_pipelined; r -t get -n 2000000 -P 16
	[ "$(redis-cli -p 6400 get key:__rand_int__)" = VXK ] && echo "M redis_value_ok 1 - up"
	redis-cli -p 6400 shutdown nosave 2>/dev/null
	total=2400000 ;;
nginx|nginx2)
	w=1; [ $2 = nginx2 ] && w=2
	sed "s/worker_processes auto/worker_processes $w/" /t/nginx.conf > /tmp/n.conf
	LD_PRELOAD=$P QPRELOAD_EPOLL=$E nginx -c /tmp/n.conf & p=$!; up 9000
	for k in keep close; do
		h=; [ $k = close ] && h='Connection: close'
		o=$(wrk -t1 -c32 -d5s ${h:+-H "$h"} http://127.0.0.1:9000/1k)
		echo "M nginx_1k_$k $(echo "$o" | awk '/Requests\/sec/{print $2}') req/s up"
		total=$((total + $(echo "$o" | awk '/requests in/{print $1}')))
	done
	exec 3<>/dev/tcp/127.0.0.1/9000; printf 'GET /1k HTTP/1.0\r\n\r\n' >&3
	[ "$(sed '1,/^\r$/d' <&3 | wc -c)" = "$(wc -c < /var/www/html/1k)" ] && echo "M nginx_page_ok 1 - up"; exec 3<&-
	kill $p; wait $p ;;
esac
echo "M requests $total - up"
true
