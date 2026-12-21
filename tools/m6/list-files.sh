# SPDX-License-Identifier: GPL-2.0
# list-files.sh OUTFILE: describe every file in this root, for comparing
# linoxs's unpacked image with the same image elsewhere. Run inside the image
# as root, with /cmp mounted: path|type|mode|uid:gid|link target|links|mtime,
# then a sha256 of every regular file.
cd / || exit 1
P='-xdev ( -path ./proc -o -path ./sys -o -path ./dev -o -path ./cmp -o -path ./etc/hosts -o -path ./etc/resolv.conf -o -path ./etc/hostname -o -path ./lost+found ) -prune -o'
set -f
{
	find . $P ! -path . -printf '%p|%y|%m|%U:%G|%l|%n|%T@\n' |
		awk -F'|' -v OFS='|' '{ if ($2 == "d") $6 = "-"; sub(/\..*/, "", $7); print }' | sort
	find . $P -type f -print0 | sort -z | xargs -0 sha256sum
} >"/cmp/$1"
