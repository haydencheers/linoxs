#!/bin/sh
# make-root.sh NAME IMAGE 'SETUP COMMAND'
# Runs SETUP in a container from IMAGE (e.g. package installs), exports the
# container's filesystem and unpacks it at /Volumes/linoxs-cs/roots/NAME
# (a case-sensitive volume). Used by the M5 16K-page compatibility survey.
set -eu
name=$1 image=$2 setup=$3
roots=${ROOTS:-/Volumes/linoxs-cs/roots}
c=linoxs-root-$name
container rm "$c" >/dev/null 2>&1 || true
container run --name "$c" --arch arm64 "$image" sh -c "$setup"
rm -rf "$roots/$name" "$roots/$name.tar"
container export "$c" -o "$roots/$name.tar"
container rm "$c" >/dev/null
mkdir -p "$roots/$name"
# device nodes and ownership need root; skip them
tar -xf "$roots/$name.tar" -C "$roots/$name" --exclude 'dev/*' 2>&1 | grep -v 'Can.t create\|Cannot\|Operation not permitted' || true
du -sh "$roots/$name"
