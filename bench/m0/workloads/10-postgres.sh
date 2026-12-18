# image: postgres:17
# kind: baseline
# privileged: no
#
# pgbench TPC-B-like load, 8 clients for 30 s, over the Unix socket.
# Shared memory, fork-per-connection, fsync.

bin=$(dirname "$(command -v initdb)")
[ -x "$bin/initdb" ] || fail "initdb not found"
export PGDATA=/tmp/pgdata
mkdir -p $PGDATA && chown postgres $PGDATA
as_pg() { su postgres -s /bin/sh -c "$*"; }

as_pg "$bin/initdb -D $PGDATA" >/tmp/initdb.log 2>&1 || fail "initdb: $(tail -1 /tmp/initdb.log)"
as_pg "$bin/pg_ctl -D $PGDATA -l /tmp/pg.log -o \"-c listen_addresses=''\" -w start" >/dev/null ||
	fail "postgres start: $(tail -2 /tmp/pg.log)"
as_pg "$bin/pgbench -i -s 10 -q postgres" >/tmp/init.log 2>&1 || fail "pgbench init: $(tail -1 /tmp/init.log)"

core su postgres -s /bin/sh -c "$bin/pgbench -c 8 -j 4 -T 30 postgres" >/tmp/bench.log 2>&1 ||
	fail "pgbench: $(tail -1 /tmp/bench.log)"
cat /tmp/bench.log
tps=$(sed -n 's/^tps = \([0-9.]*\).*/\1/p' /tmp/bench.log | tail -1)
metric tps "${tps:-?}"
pass "measured"
