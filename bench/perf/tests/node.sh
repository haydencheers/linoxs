# SPDX-License-Identifier: GPL-2.0
. /t/sh.inc
took node_startup 10 node -e 0
node /t/bench.js
