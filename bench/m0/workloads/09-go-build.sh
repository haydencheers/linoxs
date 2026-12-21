# SPDX-License-Identifier: GPL-2.0
# image: golang:1.23-bookworm
# kind: baseline
# privileged: no
#
# Developer loop: full rebuild (-a, so the standard library too) of a small
# module with an empty build cache. File- and process-heavy. The clone and
# module download are setup and are not timed.

cd /tmp || fail "no /tmp"
git clone -q --depth 1 --branch v1.8.1 https://github.com/spf13/cobra 2>/dev/null ||
	fail "git clone failed (network?)"
cd cobra && go mod download || fail "go mod download failed"

export GOCACHE=/tmp/gocache-empty
rm -rf "$GOCACHE"
core go build -a ./... || fail "go build failed"
pass "measured"
