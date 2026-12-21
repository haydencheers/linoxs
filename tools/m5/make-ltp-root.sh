#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Builds LTP (release tag $LTP_TAG) in a Debian 13 container and exports the
# container as the root /Volumes/linoxs-cs/roots/debian13-ltp, with LTP
# installed in /opt/ltp. The source is cloned from
# github.com/linux-test-project/ltp (GPL-2.0-or-later; notices kept in
# /opt/ltp and in the source tree, which stays in /usr/src/ltp).
set -eu
LTP_TAG=${LTP_TAG:-20260930}
exec "$(dirname "$0")/make-root.sh" debian13-ltp debian:13 "
set -e
apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
	git ca-certificates gcc make autoconf automake pkg-config bison flex m4 \
	libc6-dev linux-libc-dev libaio-dev libacl1-dev libattr1-dev libcap-dev \
	libkeyutils-dev libnuma-dev libmnl-dev psmisc procps iproute2 kmod \
	file bc gawk xz-utils >/dev/null
git clone -q --depth 1 --branch $LTP_TAG https://github.com/linux-test-project/ltp.git /usr/src/ltp
cd /usr/src/ltp
git log -1 --format='LTP %H %cd'
make autotools >/dev/null
./configure --prefix=/opt/ltp >/dev/null
make -j8 >/tmp/ltp-build.log 2>&1 || { tail -30 /tmp/ltp-build.log; exit 1; }
make install >/dev/null 2>&1
cp COPYING /opt/ltp/
ls /opt/ltp/testcases/bin | wc -l
"
