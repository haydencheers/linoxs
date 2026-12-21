#!/bin/sh
# SPDX-License-Identifier: GPL-2.0
# image-config.sh IMAGE ROOT
# Saves the parts of IMAGE's config (arm64 variant) that `linoxs run
# --root ROOT` uses, under ROOT/.linoxs/:
#   env         Env, one NAME=VALUE per line (images often put their own
#               directories on PATH, e.g. /opt/java/openjdk/bin, and set
#               JAVA_HOME, LANG, ...)
#   workdir     WorkingDir
#   user        User (NAME or UID, optionally :GROUP)
#   entrypoint  Entrypoint, each argument ending in a NUL byte
#   cmd         Cmd, the same way
# A part the image does not set is not written.
set -eu
image=$1 root=$2
dir=$root/.linoxs
mkdir -p "$dir"
rm -f "$dir/env" "$dir/workdir" "$dir/user" "$dir/entrypoint" "$dir/cmd"
container image inspect "$image" | python3 -I -c '
import json, os, sys
dir = sys.argv[1]
d = json.load(sys.stdin)
d = d[0] if isinstance(d, list) else d
vs = [v for v in d.get("variants", [])
      if v.get("platform", {}).get("architecture") == "arm64"] or d.get("variants", [])
c = (vs[0]["config"].get("config") or {}) if vs else {}
def put(name, text):
    with open(os.path.join(dir, name), "w") as f:
        f.write(text)
    print("%s: %r" % (name, text))
for k in ("Env", "WorkingDir", "User"):
    for s in [c.get(k)] if isinstance(c.get(k), str) else c.get(k) or []:
        if "\n" in s:
            sys.exit("image-config: %s with a newline: %r" % (k, s[:40]))
if c.get("Env"):
    put("env", "".join(e + "\n" for e in c["Env"]))
if c.get("WorkingDir"):
    put("workdir", c["WorkingDir"] + "\n")
if c.get("User"):
    put("user", c["User"] + "\n")
for k, name in (("Entrypoint", "entrypoint"), ("Cmd", "cmd")):
    if c.get(k):
        put(name, "".join(a + "\0" for a in c[k]))
' "$dir"
