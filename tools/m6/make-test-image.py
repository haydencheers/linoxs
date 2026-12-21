#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""make-test-image.py BUSYBOX OUTDIR: an OCI layout whose layers exercise the
layer rules (whiteouts, opaque directories, replacement, hard links, hostile
names) for tools/m6/exit-test.sh. No network, no container tool."""
import gzip
import hashlib
import io
import json
import os
import sys
import tarfile

busybox, out = sys.argv[1:3]
blobs = os.path.join(out, "blobs/sha256")
os.makedirs(blobs, exist_ok=True)


def blob(data):
    h = hashlib.sha256(data).hexdigest()
    with open(os.path.join(blobs, h), "wb") as f:
        f.write(data)
    return {"digest": "sha256:" + h, "size": len(data)}


def layer(entries, gz):
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.PAX_FORMAT) as t:
        for name, kind, value, extra in entries:
            i = tarfile.TarInfo(name)
            i.mode = extra.get("mode", 0o755 if kind == "dir" else 0o644)
            i.uid, i.gid, i.mtime = extra.get("uid", 0), extra.get("gid", 0), 1000000000
            i.pax_headers = extra.get("pax", {})
            data = b""
            if kind == "dir":
                i.type = tarfile.DIRTYPE
            elif kind == "sym":
                i.type, i.linkname = tarfile.SYMTYPE, value
            elif kind == "hard":
                i.type, i.linkname = tarfile.LNKTYPE, value
            else:
                data = value if isinstance(value, bytes) else value.encode()
                i.size = len(data)
            t.addfile(i, io.BytesIO(data) if data else None)
    raw = buf.getvalue()
    d = blob(gzip.compress(raw, mtime=0) if gz else raw)
    d["mediaType"] = "application/vnd.oci.image.layer.v1.tar" + ("+gzip" if gz else "")
    return d, "sha256:" + hashlib.sha256(raw).hexdigest()


d, f, s, h = "dir", "file", "sym", "hard"
N = {}
# struct vfs_cap_data, revision 2: CAP_NET_RAW permitted and effective
NET_RAW = {"SCHILY.xattr.security.capability": "\x01\0\0\x02" + "\0\x20\0\0" + "\0" * 12}
layers = [
    layer([("bin/", d, None, N), ("bin/busybox", f, open(busybox, "rb").read(), {"mode": 0o755}),
           ("capped", f, open(busybox, "rb").read(), {"mode": 0o755, "pax": NET_RAW}),
           ("bin/sh", s, "busybox", N), ("etc/", d, None, N),
           ("etc/passwd", f, "root:x:0:0::/root:/bin/sh\napp:x:77:78::/srv:/bin/sh\n", N),
           ("gone", f, "x", N), ("gonedir/", d, None, N), ("gonedir/a", f, "x", N),
           ("opq/", d, None, N), ("opq/low", f, "x", N), ("opq/sub/", d, None, N), ("opq/sub/low", f, "x", N),
           ("file2dir", f, "x", N), ("dir2file/", d, None, N), ("dir2file/a", f, "x", N),
           ("link", s, "/etc", N), ("keep/", d, None, {"mode": 0o700}), ("keep/low", f, "low", N),
           ("Case", f, "upper", N), ("case", f, "lower", N),
           ("owned", f, "x", {"uid": 77, "gid": 78, "mode": 0o4750})], True),
    # whiteouts before, and an opaque marker after, what the layer itself adds
    layer([(".wh.gone", f, "", N), (".wh.gonedir", f, "", N),
           ("opq/", d, None, N), ("opq/new", f, "new", N), ("opq/sub/", d, None, N), ("opq/sub/new", f, "new", N),
           ("opq/.wh..wh..opq", f, "", N),
           ("file2dir/", d, None, N), ("file2dir/in", f, "in", N), ("dir2file", f, "now a file", N),
           ("keep/", d, None, {"mode": 0o711}), ("keep/high", f, "high", N),
           ("hard", h, "keep/high", N)], False),
    # names that try to leave the image: they must land inside it
    layer([("../../escape1", f, "1", N), ("/escape2", f, "2", N), ("out", s, "../../../../srv", N),
           ("srv/", d, None, N), ("out/escape3", f, "3", N), (".wh...", f, "", N)], True),
]
config = blob(json.dumps({
    "architecture": "arm64", "os": "linux",
    "config": {"Env": ["PATH=/bin", "CFG=a b"], "WorkingDir": "/srv", "User": "app",
               "Entrypoint": ["sh", "-c", "echo \"$CFG $HOME\"; pwd; busybox id -u; echo \"$@\"", "ep"],
               "Cmd": ["default", "cmd"],
               "Healthcheck": {"Test": ["CMD", "busybox", "id", "-u"], "Interval": 200000000}},
    "rootfs": {"type": "layers", "diff_ids": [x[1] for x in layers]}}).encode())
config["mediaType"] = "application/vnd.oci.image.config.v1+json"
man = blob(json.dumps({"schemaVersion": 2, "mediaType": "application/vnd.oci.image.manifest.v1+json",
                       "config": config, "layers": [x[0] for x in layers]}).encode())
man.update(mediaType="application/vnd.oci.image.manifest.v1+json", platform={"architecture": "arm64", "os": "linux"})
other = dict(man, digest="sha256:" + "0" * 64, platform={"architecture": "amd64", "os": "linux"})
with open(os.path.join(out, "index.json"), "w") as fp:
    json.dump({"schemaVersion": 2, "manifests": [other, man]}, fp)
with open(os.path.join(out, "oci-layout"), "w") as fp:
    json.dump({"imageLayoutVersion": "1.0.0"}, fp)
