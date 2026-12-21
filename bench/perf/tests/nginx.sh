# SPDX-License-Identifier: GPL-2.0
# nginx with wrk, in the guest
. /t/sh.inc
nginx -c /t/nginx.conf & p=$!; up 9000
wrk_ nginx_1k http://127.0.0.1:9000/1k
wrk_ nginx_1k_new_conn -H 'Connection: close' http://127.0.0.1:9000/1k
wrk_ nginx_1m http://127.0.0.1:9000/1m
kill $p; wait $p
