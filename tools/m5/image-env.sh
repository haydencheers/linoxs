#!/bin/sh
# image-env.sh IMAGE ROOT
# Writes IMAGE's environment (its config's Env, arm64 variant) to
# ROOT/.linoxs/env, one NAME=VALUE per line, where `linoxs run --root
# ROOT` reads it. Images often set PATH to include their own directories
# (eclipse-temurin: /opt/java/openjdk/bin) and variables such as
# JAVA_HOME or LANG that programs expect.
set -eu
image=$1 root=$2
mkdir -p "$root/.linoxs"
container image inspect "$image" | python3 -I -c '
import json, sys
d = json.load(sys.stdin)
d = d[0] if isinstance(d, list) else d
vs = [v for v in d.get("variants", [])
      if v.get("platform", {}).get("architecture") == "arm64"] or d.get("variants", [])
env = (vs[0]["config"].get("config") or {}).get("Env") or [] if vs else []
for e in env:
    if "\n" in e:
        sys.exit("image-env: variable with a newline: %r" % e[:40])
    print(e)
' > "$root/.linoxs/env.tmp"
mv "$root/.linoxs/env.tmp" "$root/.linoxs/env"
cat "$root/.linoxs/env"
