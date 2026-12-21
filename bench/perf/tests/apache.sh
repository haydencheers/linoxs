# SPDX-License-Identifier: GPL-2.0
# Apache with wrk, in the guest
. /t/sh.inc
mkdir -p /var/run/apache2 /var/log/apache2 /run/lock
sed -i 's/^Listen 80/Listen 9001/' /etc/apache2/ports.conf; sed -i 's/:80>/:9001>/' /etc/apache2/sites-enabled/*.conf
echo 'MaxKeepAliveRequests 0' >>/etc/apache2/apache2.conf; echo 'ServerName localhost' >>/etc/apache2/apache2.conf
apachectl start && up 9001
wrk_ apache_1k http://127.0.0.1:9001/1k
wrk_ apache_1k_new_conn -H 'Connection: close' http://127.0.0.1:9001/1k
apachectl stop
