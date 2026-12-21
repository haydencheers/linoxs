# SPDX-License-Identifier: GPL-2.0
. /t/sh.inc
redis-server --port 6400 --save '' --appendonly no --daemonize yes --ignore-warnings ARM64-COW-BUG --logfile /tmp/r.log >/dev/null; up 6400
r() { redis-benchmark -p 6400 -c 20 --csv "$@" | tr -d '"' | awk -F, -v p=$n 'NR>1{print "M redis_" tolower($1) p, $2, "req/s up"}'; }
n=; r -t set,get -n 40000
n=_pipelined; r -t set,get -n 400000 -P 16
redis-cli -p 6400 shutdown nosave 2>/dev/null; true
