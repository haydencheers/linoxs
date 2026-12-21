#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# In debian:13, as root, with a new folder of the Mac's as the working
# directory: Linux's owners in shared folders (host/os-darwin/hostfs.c).
chmod 755 .
s() { stat -c '%n %u:%g %a' "$@" | xargs; }
echo 1 >a; chown 999:998 a; s a; chown 5 a; s a; chgrp 6 a; s a
mkdir d; chown 999:999 d; chmod 700 d; s d
echo 2 >ro; chmod 400 ro; chown 999:999 ro; s ro
ln -s a l; chown -h 7:7 l; s l a
chmod 4755 a; chown 8:8 a; s a
# what a user makes is theirs, also where nobody else may look
setpriv --reuid 999 --regid 999 --clear-groups sh -c '
	cd d && umask 077 && echo mine >f && mkdir sub && echo x >sub/g && cat f sub/g ../ro
	echo no 2>/dev/null >../a || echo not in that of others
	mkfifo p; chown 1 f 2>/dev/null || echo not given away
	stat -c "%n %u:%g %a" f sub sub/g p | xargs' 2>/dev/null
chown 501 a; s a
tar cf /tmp/t.tar d/f d/sub; mkdir x; tar xf /tmp/t.tar -C x; echo "tar $?"; s x/d/f x/d/sub/g
