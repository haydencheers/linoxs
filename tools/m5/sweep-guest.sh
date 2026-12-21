#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Inside a Linux root: run every ELF program in /usr/bin and /bin with
# --version (stdin /dev/null, 5 s limit) and report the ones that die of a
# signal or print a page-size complaint:
#   CRASH name status    (status >= 128 other than the timeout's 124/137)
#   PAGE  name message   (jemalloc, glibc and similar page-size messages)
# then "SWEPT n". Shutdown-type programs are skipped.
RES=${RES:-/results}
export HOME=/tmp/home; mkdir -p $HOME; cd /tmp
skip=' reboot halt poweroff shutdown init telinit kill killall killall5 pkill sulogin login su sudo agetty getty runuser nologin chvt openvt yes '
n=0
for f in /usr/bin/* /bin/*; do
	[ -f "$f" ] && [ -x "$f" ] && [ ! -L "$f" ] || continue
	b=${f##*/}
	case "$skip" in *" $b "*) continue ;; esac
	[ "$(head -c 4 "$f" | od -An -c | tr -d ' ')" = '177ELF' ] || continue
	n=$((n + 1))
	timeout -s KILL 5 "$f" --version </dev/null >/tmp/sweep.out 2>&1
	s=$?
	if grep -q -i -E 'page size|pagesize|not page-aligned|ELF load command' /tmp/sweep.out; then
		echo "PAGE $b $(grep -i -m1 -E 'page size|pagesize|not page-aligned|ELF load command' /tmp/sweep.out)"
	elif [ $s -ge 128 ] && [ $s != 137 ]; then
		echo "CRASH $b $s"
	fi
done
echo "SWEPT $n"
