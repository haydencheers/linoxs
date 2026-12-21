# SPDX-License-Identifier: GPL-2.0
# In linoxs-perf:1: each server of the performance tests, traced under load
. /b/sh.inc
load() { "$@" >/tmp/load 2>&1 & l=$!; nap; nap; nap; nap; nap; nap; }
see() { python3 /t/count.py "$@"; wait $l; }
web() { load wrk -t1 -c32 -d2s "$@"; }
nginx -c /t-bench/nginx.conf & p=$!; up 9000
web http://127.0.0.1:9000/1k; see "nginx, small page" nginx
web -H 'Connection: close' http://127.0.0.1:9000/1k; see "nginx, new connection each time" nginx
kill $p; wait $p
redis-server --port 6400 --save '' --appendonly no --daemonize yes --ignore-warnings ARM64-COW-BUG --logfile /tmp/r.log >/dev/null; up 6400
load redis-benchmark -p 6400 -c 20 -t get -n 150000; see "Redis, GET" redis-server
load redis-benchmark -p 6400 -c 20 -t get -n 3000000 -P 16; see "Redis, GET, 16 at a time" redis-server
redis-cli -p 6400 shutdown nosave 2>/dev/null
mkdir -p /var/run/apache2 /var/log/apache2 /run/lock
sed -i 's/^Listen 80/Listen 9001/' /etc/apache2/ports.conf; sed -i 's/:80>/:9001>/' /etc/apache2/sites-enabled/*.conf
echo 'MaxKeepAliveRequests 0' >>/etc/apache2/apache2.conf; echo 'ServerName localhost' >>/etc/apache2/apache2.conf
apachectl start; up 9001
web http://127.0.0.1:9001/1k; see "Apache, small page" apache2
apachectl stop
P=(/usr/lib/postgresql/*/bin); mkdir -p /var/pg /var/run/postgresql; chown postgres /var/pg /var/run/postgresql
pg() { setpriv --reuid postgres --regid postgres --clear-groups "$@"; }; cd /tmp
{ pg $P/initdb -D /var/pg/d && pg $P/pg_ctl -D /var/pg/d -l /tmp/pg.log -w start && pg $P/pgbench -i -q -s 5 postgres; } >/tmp/pgout 2>&1 || cat /tmp/pgout
load pg $P/pgbench -c 4 -T 2 -S postgres; see "PostgreSQL, SELECT" postgres
load pg $P/pgbench -c 4 -T 2 postgres; see "PostgreSQL, updates" postgres
pg $P/pg_ctl -D /var/pg/d -m fast stop >/dev/null
