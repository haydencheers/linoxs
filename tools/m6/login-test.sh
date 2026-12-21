#!/bin/bash
# SPDX-License-Identifier: GPL-2.0
# Logins to registries (plan 6.7), against registry.py on this Mac: one that
# gives tokens, as Docker Hub does, and one that wants the password each time.
# LINOXS_IMAGE: the program to test (default build/host/linoxs-image).
# The saved logins are in a file here, not in the keychain, but for one check
# that saves a made-up login in the keychain and removes it.
set -u
cd "$(dirname "$0")/../.." || exit 1
I=${LINOXS_IMAGE:-$PWD/build/host/linoxs-image}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/linoxs-login.XXXXXX"); fails=0
export LINOXS_HOME=$tmp/store LINOXS_LOGINS=$tmp/logins
python3 -I tools/m6/make-test-image.py build/m4/bin/busybox "$tmp/layout" >/dev/null || exit 1
python3 -I tools/m6/registry.py "$tmp/layout" "$tmp/port1" >"$tmp/log1" 2>&1 & r1=$!
BASIC=1 python3 -I tools/m6/registry.py "$tmp/layout" "$tmp/port2" >"$tmp/log2" 2>&1 & r2=$!
trap 'kill $r1 $r2; wait 2>/dev/null; rm -r "$tmp"' EXIT
until [ -s "$tmp/port1" ] && [ -s "$tmp/port2" ]; do kill -0 $r1 && kill -0 $r2 || exit 1; sleep .05; done
check() { # WHAT WANTED-STATUS WANTED-TEXT COMMAND...
	local what=$1 st=$2 text=$3 out got; shift 3
	out=$("$@" 2>&1); got=$?
	if [ $got = "$st" ] && [[ $out == *"$text"* ]]; then echo "PASS  $what"
	else echo "FAIL  $what: status $got, said: $out"; fails=$((fails + 1)); fi
}
login() { printf '%s\n' "$2" | "$I" login -u anna --password-stdin "$1"; }
for kind in token basic; do
	if [ $kind = token ]; then R=localhost:$(cat "$tmp/port1"); else R=localhost:$(cat "$tmp/port2"); fi
	rm -f "$LINOXS_LOGINS"
	check "$kind: private image without a login" 125 "linoxs login $R" "$I" pull "$R/test/private:1"
	check "$kind: wrong password" 125 "refused the user name or password" login "$R" wrong
	check "$kind: and it is not saved" 0 "not logged in" "$I" logout "$R"
	check "$kind: right password" 0 "logged in to $R as anna" login "$R" s3:cret
	check "$kind: only the owner can read the file" 0 600 stat -f %Lp "$LINOXS_LOGINS"
	check "$kind: private image" 0 "up to date" "$I" pull "$R/test/private:1"
	check "$kind: logout" 0 "logged out of $R" "$I" logout "$R"
	check "$kind: private image after the logout" 125 "linoxs login $R" "$I" pull "$R/test/private:1"
done
R=localhost:$(cat "$tmp/port1")
check "a public image needs no login" 0 "up to date" "$I" pull "$R/test/app:1"
echo "{\"$R\":{\"user\":\"anna\",\"password\":\"old\"}}" >"$LINOXS_LOGINS"
check "a saved login that is no longer good is named" 125 "refused the saved login" "$I" pull "$R/test/private:1"
check "no password without a terminal" 125 "--password-stdin" "$I" login -u anna "$R" </dev/null
check "an unknown option" 125 "usage" "$I" login --token x "$R"
unset LINOXS_LOGINS
check "keychain: login" 0 "logged in" login "$R" s3:cret
check "keychain: private image" 0 "up to date" "$I" pull "$R/test/private:1"
check "keychain: logout" 0 "logged out" "$I" logout "$R"
check "keychain: nothing left" 0 "not logged in" "$I" logout "$R"
if grep -q . "$tmp/log1" "$tmp/log2"; then echo "FAIL  registry said: $(cat "$tmp/log1" "$tmp/log2")"; fails=$((fails + 1))
else echo "PASS  redirects got neither token nor password"; fi
[ $fails = 0 ] && echo PASS || { echo FAIL; exit 1; }
