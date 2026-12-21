#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# Stand-in for "container run ... IMAGE cmd..." used by run.sh selftest:
# drops any leading options and the image, then runs the command here.
while [ $# -gt 0 ]; do
	case "$1" in -*) shift ;; *) break ;; esac
done
shift # image
exec "$@"
