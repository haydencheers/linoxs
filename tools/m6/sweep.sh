#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# sweep.sh pull|run|ref [IMAGE...]: popular images under linoxs's 16 KiB pages.
#
#   pull   fetch the images of sweep.txt (or those named), three at a time
#   run    run each one's test with linoxs run, one after the other
#   ref    the same under Apple's container (4 KiB pages), for comparison
#
# Results: build/m6/sweep/{linoxs,ref}/: results.tsv (image, status, seconds)
# and one log per image. Store: LINOXS_HOME (default build/m6/store2).
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
export LINOXS_HOME="${LINOXS_HOME:-$root/build/m6/store2}"
mode=${1:?pull, run or ref}; shift
list() { grep -v '^#' tools/m6/sweep.txt | while IFS= read -r l; do
	i=${l%% | *}
	[ $# = 0 ] || case " $* " in *" $i "*) ;; *) continue;; esac
	printf '%s\n' "$l"; done; }

if [ "$mode" = pull ]; then
	list "$@" | sed 's/ | .*//' | xargs -P 3 -I{} sh -c 'build/host/linoxs pull {} 2>&1 | tail -1'
	exit
fi
side=linoxs; [ "$mode" = ref ] && side=ref
out=build/m6/sweep/$side; mkdir -p $out
list "$@" | while IFS= read -r l; do
	i=${l%% | *} t=${l#* | }
	log=$out/$(echo "$i" | tr '/:' '__').log
	s=$(date +%s)
	if [ $side = linoxs ]; then
		tools/lib/timeout.pl 180 build/host/linoxs run -m 3G --image "$i" -u 0 --entrypoint sh -- -c "$t" </dev/null >"$log" 2>&1
	else
		tools/lib/timeout.pl 400 container run --rm -m 3G -u 0 --entrypoint sh "$i" -c "$t" </dev/null >"$log" 2>&1
	fi
	st=$?
	printf '%s\t%s\t%s\n' "$i" $st $(($(date +%s) - s)) | tee -a $out/results.tsv
done
