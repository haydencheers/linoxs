#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Builds build/m2/root.ext4: a small ext4 file system for the M2 exit test.
# M2 has no userspace backend, so init cannot run whatever it is; the image
# only has to be a valid ext4 root with the usual mount points. Made in a
# Debian container because macOS has no mkfs.ext4.
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
out="$root/build/m2"
mkdir -p "$out"
[ -f "$out/root.ext4" ] && [ "${FORCE:-0}" != 1 ] && { echo "exists: $out/root.ext4"; exit 0; }
container run --rm -v "$out:/out" debian:13 /bin/sh -c '
set -e
export DEBIAN_FRONTEND=noninteractive
command -v mkfs.ext4 >/dev/null || { apt-get update -qq && apt-get install -y -qq e2fsprogs >/dev/null; }
mkdir -p /tree/dev /tree/proc /tree/sys /tree/sbin /tree/etc /tree/tmp
mknod -m 600 /tree/dev/console c 5 1
mknod -m 666 /tree/dev/null c 1 3
printf "#!/bin/sh\necho hello from init\n" >/tree/sbin/init
chmod 755 /tree/sbin/init
echo linoxs >/tree/etc/hostname
rm -f /out/root.ext4
mkfs.ext4 -q -F -L linoxs-root -d /tree /out/root.ext4 64M
'
ls -l "$out/root.ext4"
