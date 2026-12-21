# SPDX-License-Identifier: GPL-2.0
# Read a tree of files from the image: first time in this VM, then again.
. /t/sh.inc
set -o pipefail	# a tar that crashes must not look fast
read_tree() { tar -cf - /usr/lib/python3* /usr/lib/git-core /usr/include /usr/share/nodejs /usr/lib/jvm | wc -c; }
took image_read_first 1 read_tree
took image_read_again 3 read_tree
