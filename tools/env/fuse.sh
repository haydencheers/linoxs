#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# In an environment, as an ordinary user: file systems that programs serve.
# Needs bindfs, squashfuse, squashfs-tools, python3. Prints one line per check.
cd "$(mktemp -d)" && mkdir a b sq sm && echo one >a/x || exit
bindfs --no-allow-other a b && echo two >>b/x && echo "written through: $(cat a/x | xargs)"
python3 - <<'P'
import mmap, os
b = os.urandom(40 << 20); open('b/big', 'wb').write(b)
print('40 MB:', open('b/big', 'rb').read() == b == open('a/big', 'rb').read())
f = open('b/big', 'r+b'); m = mmap.mmap(f.fileno(), 0); m[12345:12350] = b'hallo'; m.flush(); m.close(); f.close()
print('mapped:', open('a/big', 'rb').read()[12345:12350].decode())
P
cp /bin/echo b/prog && b/prog a program runs from it
fusermount3 -u b && echo "unmounted: $(ls b | wc -l)"
echo hi >sq/f && mksquashfs sq img -quiet -no-progress >/dev/null && squashfuse img sm && echo "squashfs: $(cat sm/f)"
fusermount3 -u sm
