#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# make-root.sh NAME IMAGE 'SETUP COMMAND'
# Runs SETUP in a container from IMAGE (e.g. package installs), tars the
# container's filesystem and unpacks it at /Volumes/linoxs-cs/roots/NAME
# (a case-sensitive volume), with the parts of the image's config that
# linoxs run uses in NAME/.linoxs/ (image-config.sh). Used by the M5
# 16K-page compatibility survey.
# The image needs GNU tar (on Alpine: apk add tar in SETUP).
set -eu
name=$1 image=$2 setup=$3
roots=${ROOTS:-/Volumes/linoxs-cs/roots}
"$(dirname "$0")/../source-disk.sh" "$roots"
rm -rf "$roots/$name" "$roots/$name.tar"
# The tar is written by GNU tar inside the container, not by
# `container export`: export (container CLI 1.8.0, 19 Dec 2026) corrupts sparse
# files, e.g. freshly linked binaries -- data after a hole comes out
# shifted (docs/m5-16k-compat.md, LTP section).
container run --rm --arch arm64 -v "$roots:/out" "$image" sh -c "$setup
tar --one-file-system --numeric-owner -C / -cf /out/$name.tar \\
	--exclude=./out --exclude=./proc --exclude=./sys --exclude=./dev ."
mkdir -p "$roots/$name"
# device nodes and ownership need root; skip them
tar -xf "$roots/$name.tar" -C "$roots/$name" --exclude 'dev/*' 2>&1 | grep -v 'Can.t create\|Cannot\|Operation not permitted' || true
# the image's environment, working directory, user and command, for
# linoxs run --root
"$(dirname "$0")/image-config.sh" "$image" "$roots/$name" >/dev/null
du -sh "$roots/$name"
