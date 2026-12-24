#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Command lines from the documentation of 20 images of Docker Hub (the
# `docker run` lines of docker-library/docs, 20 Dec 2026), with linoxs for
# docker, and other ports and paths (plan B.5c). Each must do what it is for.
#   tools/m6/doc-commands.sh [IMAGE...]
# 4 at a time. Pulls what is not in LINOXS_HOME. Prints PASS/FAIL per image,
# then PASS or FAIL; exit status 1 on any failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd); cd "$root" || exit 1
X=$root/build/host/linoxs; T=$root/tools/lib/timeout.pl
S=${LINOXS_HOME:-$root/build/m6/store2}
tmp=$(cd "$(mktemp -d)" && pwd -P)
all="nginx httpd postgres mysql mariadb redis mongo memcached rabbitmq node python golang ruby php caddy haproxy mosquitto ghost adminer registry"
for i in nginx httpd:2.4 postgres:17 mysql:9 mariadb:11 redis:8 mongo:8 memcached rabbitmq:4 node:22 python:3.14-slim \
	golang:1.25-alpine ruby:3.4-slim php:8.4-cli caddy:2 haproxy:3.2 eclipse-mosquitto:2 ghost:6 adminer registry:3; do
	LINOXS_HOME=$S "$X" images | awk '{print $1}' | grep -qE "^$i(:latest)?\$" || LINOXS_HOME=$S "$X" pull "$i" >/dev/null || echo "FAIL  pull $i"
done
export LINOXS_HOME=$tmp/h; mkdir -p "$LINOXS_HOME/tmp"	# containers of its own
for d in images blobs refs; do ln -s "$S/$d" "$LINOXS_HOME/$d"; done
trap 'for e in $(ls "$LINOXS_HOME/envs" 2>/dev/null); do "$X" rm -f "$e" || "$X" env rm -f "$e"; done >/dev/null 2>&1; rm -r "$tmp"' EXIT

docker() { "$T" 120 "$X" "$@"; }
# until COMMAND prints PATTERN, for 90 s; prints yes, or what it said last
until_() { local p=$1 o i; shift; for i in $(seq 180); do o=$("$@" 2>&1 </dev/null); grep -q -- "$p" <<<"$o" && { echo yes; return; }; sleep 0.5; done; echo "no '$p': $(tail -3 <<<"$o")"; }
web() { curl -s -m 5 "http://127.0.0.1:$1"; }
is() { [ "$2" = yes ] && return; echo "$1: $2"; return 1; }
has() { grep -q -- "$2" <<<"$3" && return; echo "$1: $(tail -3 <<<"$3")"; return 1; }
P=$((24000 + $$ % 3900))

nginx() {
	echo mine >index.html
	docker run --name some-nginx -v "$PWD":/usr/share/nginx/html:ro -d nginx &&
	docker run --rm --entrypoint=cat nginx /etc/nginx/nginx.conf > nginx.conf &&
	docker run --name my-custom-nginx-container -v "$PWD"/nginx.conf:/etc/nginx/nginx.conf:ro -d -p $1:80 nginx &&
	is page "$(until_ 'Welcome to nginx' web $1/)" &&
	docker run -d -p $(($1 + 1)):80 --read-only -v $(pwd)/nginx-cache:/var/cache/nginx -v $(pwd)/nginx-pid:/var/run nginx &&
	is read-only "$(until_ 'Welcome to nginx' web $(($1 + 1))/)" &&
	docker run --name my-nginx -v "$PWD"/nginx.conf:/etc/nginx/nginx.conf:ro -d nginx nginx-debug -g 'daemon off;' &&
	is debug "$(until_ 'start worker process' docker logs my-nginx)" &&
	has exec mine "$(docker exec some-nginx curl -s http://localhost/)"
}
httpd() {
	echo '<p>It is mine' >index.html
	docker run -dit --name my-apache-app -p $1:80 -v "$PWD":/usr/local/apache2/htdocs/ httpd:2.4 &&
	is page "$(until_ mine web $1/)" &&
	docker run --rm httpd:2.4 cat /usr/local/apache2/conf/httpd.conf > my-httpd.conf && has conf ServerRoot "$(cat my-httpd.conf)"
}
postgres() {
	docker run -i --rm postgres:17 cat /usr/share/postgresql/postgresql.conf.sample > my-postgres.conf && has sample shared_buffers "$(cat my-postgres.conf)" &&
	echo "listen_addresses = '*'" >>my-postgres.conf &&
	docker run -d --name some-postgres -v "$PWD/my-postgres.conf":/etc/postgresql/postgresql.conf -e POSTGRES_PASSWORD=mysecretpassword -p $1:5432 postgres:17 -c 'config_file=/etc/postgresql/postgresql.conf' &&
	is ready "$(until_ 'ready for start up' docker logs some-postgres)" &&
	is query "$(until_ '^42$' docker exec some-postgres psql -U postgres -Atc 'select 6*7')" &&
	docker run --name own -v "$PWD/datadir":/var/lib/postgresql/data -e POSTGRES_PASSWORD=mysecretpassword -d postgres:17 -c shared_buffers=256MB -c max_connections=200 &&
	is "on the Mac's disk" "$(until_ '^200$' docker exec own psql -U postgres -Atc 'show max_connections')"
}
sql() { # IMAGE CLIENT DUMP VAR
	mkdir custom; printf '[mysqld]\nmax_connections = 77\n' >custom/my.cnf
	docker run --name some-$2 -v "$PWD/custom":/etc/mysql/conf.d -e $4=my-secret-pw -d $1 --character-set-server=utf8mb4 --collation-server=utf8mb4_unicode_ci &&
	is query "$(until_ '^77' docker exec some-$2 sh -c "exec $2 -h127.0.0.1 -uroot -p\"\$$4\" -Ne 'select @@max_connections'")" &&
	docker exec some-$2 sh -c "exec $3 --all-databases -uroot -p\"\$$4\"" > all.sql 2>/dev/null && has dump 'Dump completed' "$(tail -2 all.sql)" &&
	docker exec -i some-$2 sh -c "exec $2 -uroot -p\"\$$4\" -N" <<<'select 6*7' 2>/dev/null >out && has "a script from the Mac" '^42$' "$(cat out)"
}
mysql() { sql mysql:9 mysql mysqldump MYSQL_ROOT_PASSWORD && has help 'Usage: mysqld' "$(docker run --rm mysql:9 --verbose --help 2>&1 | grep Usage)"; }
mariadb() { sql mariadb:11 mariadb mariadb-dump MARIADB_ROOT_PASSWORD && has config max "$(docker run --name m2-conf -v "$PWD/custom":/etc/mysql/conf.d --rm mariadb:11 my_print_defaults --mariadbd)"; }
redis() {
	docker run --name some-redis -d redis:8 redis-server --save 60 1 --loglevel warning &&
	is ping "$(until_ PONG docker exec some-redis redis-cli ping)" &&
	mkdir conf data && echo 'maxclients 55' >conf/redis.conf && docker run --rm -v "$PWD/data":/data redis:8 chown -R redis:redis /data &&
	docker run -d -v "$PWD/conf":/usr/local/etc/redis --name myredis redis:8 redis-server /usr/local/etc/redis/redis.conf &&
	is conf "$(until_ '^55$' docker exec myredis redis-cli config get maxclients)"
}
mongo() {
	docker run -d --name some-mongo -e MONGO_INITDB_ROOT_USERNAME=mongoadmin -e MONGO_INITDB_ROOT_PASSWORD=secret -v "$PWD/datadir":/data/db mongo:8 &&
	is ready "$(until_ 'ready for start up\|MongoDB init process complete' docker logs some-mongo)" &&
	is query "$(until_ '^42$' docker exec some-mongo mongosh --quiet -u mongoadmin -p secret --authenticationDatabase admin --eval '6*7')" &&
	docker exec some-mongo sh -c 'exec mongodump -u mongoadmin -p secret --authenticationDatabase admin --archive' > all.archive 2>/dev/null && [ -s all.archive ] || { echo dump; return 1; }
	has help 'mongod' "$(docker run --rm mongo:8 --help)"
}
memcached() {
	docker run --name my-memcache -d -p $1:11211 memcached memcached --memory-limit=64 &&
	is stats "$(until_ 'limit_maxbytes 67108864' sh -c "{ echo stats; sleep 0.3; echo quit; } | nc -w 3 127.0.0.1 $1")" && has help 'memcached' "$(docker run --rm memcached -h)"
}
rabbitmq() {
	docker run -d --hostname my-rabbit --name some-rabbit -e RABBITMQ_DEFAULT_USER=user -e RABBITMQ_DEFAULT_PASS=password -e RABBITMQ_DEFAULT_VHOST=my_vhost rabbitmq:4 &&
	is started "$(until_ 'Server startup complete' docker logs some-rabbit)" && is "its host name" "$(until_ 'rabbit@my-rabbit' docker exec some-rabbit rabbitmqctl status)" &&
	has vhost my_vhost "$(docker exec some-rabbit rabbitmqctl list_vhosts)"
}
script() { # IMAGE PROGRAM FILE TEXT
	echo "$4" >"$3"; has script '^42$' "$(docker run -it --rm --name $2-script -v "$PWD":/usr/src/myapp -w /usr/src/myapp $1 $2 "$3" </dev/null | sed $'s/\r//; s/\x1b\\[[0-9]*m//g')"
}
node() { script node:22 node app.js 'console.log(6*7)'; }
python() { script python:3.14-slim python app.py 'print(6*7)'; }
ruby() { script ruby:3.4-slim ruby app.rb 'puts 6*7'; }
php() { script php:8.4-cli php app.php '<?php echo 6*7, "\n";'; }
golang() {
	printf 'module myapp\ngo 1.25\n' >go.mod; printf 'package main\nfunc main() { println(6 * 7) }\n' >main.go
	docker run --rm -v "$PWD":/usr/src/myapp -w /usr/src/myapp golang:1.25-alpine go build -buildvcs=false 2>/dev/null &&
	has runs '^42$' "$(docker run --rm -v "$PWD":/usr/src/myapp -w /usr/src/myapp golang:1.25-alpine ./myapp 2>&1)" &&
	docker run --rm -v "$PWD":/usr/src/myapp -w /usr/src/myapp -e GOOS=windows -e GOARCH=386 golang:1.25-alpine go build -v 2>/dev/null && has windows 'PE32' "$(file myapp.exe)"
}
caddy() {
	echo mine >index.html; mkdir conf; printf ':80 {\n respond "from conf"\n}\n' >conf/Caddyfile
	docker run -d -p $1:80 -v $PWD/index.html:/usr/share/caddy/index.html -v caddy_data_$$:/data caddy:2 && is page "$(until_ mine web $1/)" &&
	docker run -d --name two --cap-add=NET_ADMIN -p $(($1 + 1)):80 -p $(($1 + 2)):443 -p $(($1 + 2)):443/udp -v $PWD/conf:/etc/caddy -v caddy_data2_$$:/data caddy:2 &&
	is conf "$(until_ 'from conf' web $(($1 + 1))/)" && sed -i '' 's/from conf/changed/' conf/Caddyfile &&
	docker exec -w /etc/caddy two caddy reload 2>/dev/null && is reload "$(until_ changed web $(($1 + 1))/)"
}
haproxy() {
	mkdir h; printf 'defaults\n mode http\n timeout connect 5s\n timeout client 5s\n timeout server 5s\nfrontend f\n bind :80\n http-request return status 200 content-type text/plain string mine\n' >h/haproxy.cfg
	docker run -it --rm -v "$PWD/h":/usr/local/etc/haproxy:ro --name haproxy-syntax-check haproxy:3.2 haproxy -c -f /usr/local/etc/haproxy/haproxy.cfg </dev/null >/dev/null &&
	docker run -d --name my-running-haproxy -v "$PWD/h":/usr/local/etc/haproxy:ro -p $1:80 --sysctl net.ipv4.ip_unprivileged_port_start=0 haproxy:3.2 && is page "$(until_ mine web $1/)"
}
mosquitto() {
	mkdir -p mosquitto/config; printf 'listener 1883\nallow_anonymous true\npersistence true\npersistence_location /mosquitto/data/\n' >mosquitto/config/mosquitto.conf
	docker run -d --name mq -p $1:1883 -v "$PWD/mosquitto/config:/mosquitto/config" -v /mosquitto/data -v /mosquitto/log eclipse-mosquitto:2 &&
	is publish "$(until_ ok docker exec mq sh -c 'mosquitto_pub -r -t a -m mine && echo ok')" && has subscribe mine "$(docker exec mq mosquitto_sub -t a -C 1 -W 5)"
}
ghost() {
	docker run -d --name some-ghost -e NODE_ENV=development -e url=http://localhost:$1 -p $1:2368 ghost:6 && is page "$(until_ '<title>' web $1/)" &&
	has exec '^v' "$(docker exec some-ghost node --version)"
}
adminer() { docker run -d -p $1:8080 -e ADMINER_DEFAULT_SERVER=mysql -e ADMINER_DESIGN='nette' adminer && is page "$(until_ 'Login - Adminer' web $1/)"; }
registry() {
	docker run -d -p $1:5000 --name registry registry:3 && is api "$(until_ '"repositories"' web $1/v2/_catalog)" &&
	docker run -d --restart always --name reg-always-$1 registry:3 >/dev/null &&
	has "--restart always is kept (R.5)" always "$(docker inspect -f '{{.HostConfig.RestartPolicy.Name}}' reg-always-$1)" &&
	docker rm -f reg-always-$1 >/dev/null
}

one() { # IMAGE PORT
	local t=$SECONDS said st
	mkdir "$tmp/$1"; cd "$tmp/$1" || exit
	said=$($1 $2 2>"$tmp/$1.err" </dev/null); st=$?
	if [ $st = 0 ]; then echo "PASS  $1 ($((SECONDS - t)) s)"; else
		echo "FAIL  $1: $(grep -vE '^[0-9a-f]{64}$' <<<"$said" | head -4) $(grep -v 'made the directory' "$tmp/$1.err" | tail -3)"; echo >"$tmp/failed"; fi
	for e in $(docker ps -aq 2>/dev/null); do grep -q "^$e" <<<"$said" && docker rm -f "$e"; done >/dev/null 2>&1
}
n=0
for i in ${*:-$all}; do
	while [ "$(jobs -rp | wc -l)" -ge 4 ]; do sleep 0.2; done
	one "$i" $((P + n * 3)) & n=$((n + 1))
done
wait
if [ -e "$tmp/failed" ]; then echo FAIL; exit 1; fi
echo PASS
