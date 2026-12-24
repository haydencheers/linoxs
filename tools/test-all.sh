#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Run every regression set at the same time (about 3 minutes; LTP is apart:
# tools/m5/ltp.sh). Prints one line for each; output in build/test-all/.
# Exit status 1 if one fails.
cd "$(dirname "$0")/.." || exit 1
make -s -C host || exit 1		# once, not by several at a time
L=build/test-all; mkdir -p $L; rm -f $L/*
S=${LINOXS_HOME:-$PWD/build/m6/store2}
# Each set takes its ports from a range of its own:
# flags 20000, images 24000, systemd 28000, env 32000, ssh 34000, m4 37000,
# net 40000, compose 46000, image-words 21000, auto-ports 18080,
# compose-machine 18181, compose-example 47000, amd64 49100, app-inside 49300.
t() { local n=$1; shift; { "$@" >$L/$n 2>&1; echo $? >$L/$n.status; } & }
t m2 tools/m2/boot-test.sh
t m3 env NCPUS=4 tools/m3/exit-test.sh
t m4 env -u LINOXS_HOME tools/m4/exit-test.sh
t m6 tools/m6/exit-test.sh
t env env LINOXS_HOME="$S" tools/env/exit-test.sh
t ssh env LINOXS_HOME="$S" tools/env/ssh-test.sh
t project env LINOXS_HOME="$S" tools/env/project-test.sh
t docker env -u LINOXS_HOME tools/m6/docker-test.sh
t containers env LINOXS_HOME="$S" tools/m6/container-test.sh
t host make -s -C host test
t net env LINOXS_HOME="$S" python3 tools/net/exit-test.py
t flags env LINOXS_HOME="$S" tools/m6/docker-flags-test.sh
t memory env LINOXS_HOME="$S" python3 tools/memory/exit-test.py
t memory-ls env LINOXS_HOME="$S" python3 tools/memory/ls-test.py
t kept env LINOXS_HOME="$S" tools/memory/kept-test.py
t login tools/m6/login-test.sh
t compose env LINOXS_HOME="$S" tools/m6/compose-test.sh
t compose-machine env LINOXS_HOME="$S" python3 tools/compose/compose-test.py
t compose-example env LINOXS_HOME="$S" tools/compose/example-test.sh
t build env LINOXS_HOME="$S" tools/build/build-test.sh
t amd64 env LINOXS_HOME="$S" python3 tools/amd64/amd64-test.py
t images env LINOXS_HOME="$S" tools/m6/doc-commands.sh
t image-words env LINOXS_HOME="$S" tools/m6/image-words-test.sh
t volume env LINOXS_HOME="$S" tools/env/volume-test.sh
t hostfs env LINOXS_HOME="$S" tools/env/hostfs-test.sh
t backup env LINOXS_HOME="$S" tools/env/backup-test.sh
t full env LINOXS_HOME="$S" tools/env/full-test.sh
t grow env LINOXS_HOME="$S" tools/env/grow-test.sh
t clock env LINOXS_HOME="$S" tools/env/clock-test.sh
t window env LINOXS_HOME="$S" python3 tools/window/window-test.py
t desktops env LINOXS_HOME="$S" python3 tools/window/desktop-test.py
t app env LINOXS_HOME="$S" tools/app/app-test.sh
t app-inside env LINOXS_HOME="$S" tools/app/inside-test.sh
t split env LINOXS_HOME="$S" python3 tools/window/split-test.py
t gpu env LINOXS_HOME="$S" tools/gpu/gpu-test.sh
t watch env LINOXS_HOME="$S" python3 tools/watch/exit-test.py
t watch-tools env LINOXS_HOME="$S" python3 tools/watch/tools-test.py
t sound env LINOXS_HOME="$S" python3 tools/env/sound-test.py
t drop env LINOXS_HOME="$S" python3 tools/window/drop-test.py
t auto-ports env LINOXS_HOME="$S" python3 tools/net/auto-ports-test.py
t restart env LINOXS_HOME="$S" python3 tools/restart-test.py
t osc52 env LINOXS_HOME="$S" python3 tools/osc52-test.py
t networks env LINOXS_HOME="$S" python3 tools/net/network-test.py
t options env LINOXS_HOME="$S" tools/m6/options-test.sh
# heavy, and watch counts what is reported within 0.3 s: one after the other
t systemd sh -c 'until [ -s "$1" ]; do sleep 0.5; done; LINOXS_HOME=$2 exec tools/env/systemd-test.sh' - $L/watch.status "$S"
# the same environment
t browser sh -c 'until [ -s "$1" ]; do sleep 0.5; done; LINOXS_HOME=$2 exec tools/gpu/browser-test.sh' - $L/gpu.status "$S"
t systemd-window sh -c 'until [ -s "$1" ]; do sleep 0.5; done; LINOXS_HOME=$2 exec python3 tools/window/window-test.py --systemd' - $L/window.status "$S"
wait
# every command against every kind of thing; then the app's buttons, which
# open its window, with nothing else running so that Stop All is tried too
t kinds env LINOXS_HOME="$S" python3 tools/env/kinds-test.py
wait
t ui env LINOXS_HOME="$S" python3 tools/app/ui-test.py
wait
bad=0
for f in $L/*.status; do
	n=${f%.status}
	if [ "$(cat "$f")" = 0 ]; then echo "PASS  ${n##*/}"; else
		echo "FAIL  ${n##*/} (see $n)"; grep -E '^FAIL' -A3 "$n" | head -12; bad=1; fi
done
exit $bad
