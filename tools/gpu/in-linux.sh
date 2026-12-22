#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# gpu-test.sh runs this in the environment, as root
cd /opt/draw || exit 1
free() { echo 3 > /proc/sys/vm/drop_caches; awk '/MemFree/{print int($2/1024)}' /proc/meminfo; }
case $1 in
name) vulkaninfo --summary 2>/dev/null | grep deviceName;;
scenes) for s in read shade tris calls; do ./draw Apple $s 1 g-$s.ppm && ./draw llvmpipe $s 1 c-$s.ppm; done;;
rough)
	./draw Apple full 1 x	# how much there is, before and after
	./draw Apple read 1 k.ppm >/dev/null
	a=$(free)
	for i in 1 2 3 4 5 6 7 8; do
		./draw Apple shade 100000 k.ppm >/dev/null 2>&1 & p=$!
		sleep 0.4; kill -9 $p; wait $p 2>/dev/null
	done
	for i in $(seq 30); do ./draw Apple read 1 k.ppm >/dev/null || echo "run $i failed"; done
	for i in $(seq 50); do b=$(free); [ $((a - b)) -lt 100 ] && break; sleep 0.1; done
	echo "lost: $([ $((a - b)) -lt 100 ] && echo no || echo "$((a - b)) MB")"
	for i in 1 2 3 4 5 6; do ./draw Apple tris 50 p$i.ppm >/dev/null & done; wait
	n=0; for i in 2 3 4 5 6; do cmp -s p1.ppm p$i.ppm && n=$((n + 1)); done; echo "same: $n"
	./draw Apple full 1 x; ./draw Apple read 1 k.ppm >/dev/null; echo "after full: $?";;
own) ./draw Apple own 1 x; ./draw Apple read 1 k.ppm >/dev/null; echo "after own: $?";;
gl) eglinfo -B -p wayland 2>/dev/null | grep 'OpenGL ES profile renderer'; timeout 4 stdbuf -oL es2gears_wayland 2>&1 | grep -E 'rror|bort'; echo "ended $?";;
trap) gcc -O1 -w trap.c -o trap && ./trap;;
crash)
	./draw Apple shade 1000000 k.ppm >/dev/null 2>&1 & p=$!
	sleep 1; echo READY; wait $p 2>/dev/null; echo "ended: $(($? > 0))"
	./draw Apple read 1 k.ppm >/dev/null; echo "next: $?";;
cube) vkcube --wsi wayland --c 60 2>&1; echo "status $?";;
esac
