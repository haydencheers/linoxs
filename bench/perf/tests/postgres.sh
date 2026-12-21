# SPDX-License-Identifier: GPL-2.0
. /t/sh.inc
P=(/usr/lib/postgresql/*/bin); mkdir -p /var/pg /var/run/postgresql; chown postgres /var/pg /var/run/postgresql
export HOME=/tmp
# not su, setpriv or chroot: each needs something Carrick does not have
pg() { perl -e '($u, $g) = (getpwnam("postgres"))[2, 3]; $( = $g; $) = "$g $g"; $< = $u; $> = $u; $< == $u && $> == $u or die "setuid: $!"; exec @ARGV or die "exec: $!"' "$@"; }
took postgres_initdb 1 pg $P/initdb -D /var/pg/d || { cat /tmp/err >&2; exit 1; }
pg $P/pg_ctl -D /var/pg/d -l /tmp/pg.log -w start >/dev/null || { cat /tmp/pg.log >&2; exit 1; }
took postgres_load 1 pg $P/pgbench -i -q -s 5 postgres
tps() { pg $P/pgbench -c 4 -T 2 "$@" postgres 2>/tmp/err | awk '/^tps/{print $3}'; }
m postgres_select "$(tps -S)" tx/s up
m postgres_tpcb "$(tps)" tx/s up
pg $P/pg_ctl -D /var/pg/d -m fast stop >/dev/null
