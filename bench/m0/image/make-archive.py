# SPDX-License-Identifier: GPL-2.0
"""Turn <work>/layer.tar into a one-layer image archive at <work>/linoxs-m0.tar.

The archive is in both formats at once, as Docker 25+ writes them: an OCI
layout (oci-layout, index.json, blobs/) for Apple container, and a
docker-archive manifest.json for Carrick that points at the same blobs.

    python3 -I make-archive.py <work> <tag>
"""
import hashlib
import json
import os
import shutil
import sys
import tarfile

work, tag = sys.argv[1], sys.argv[2]
blobs = os.path.join(work, "blobs", "sha256")
os.makedirs(blobs, exist_ok=True)


def put(data):
    digest = hashlib.sha256(data).hexdigest()
    with open(os.path.join(blobs, digest), "wb") as f:
        f.write(data)
    return digest, len(data)


layer = os.path.join(work, "layer.tar")
h = hashlib.sha256()
with open(layer, "rb") as f:
    for chunk in iter(lambda: f.read(1 << 20), b""):
        h.update(chunk)
layer_d, layer_n = h.hexdigest(), os.path.getsize(layer)
shutil.move(layer, os.path.join(blobs, layer_d))

config = {
    "architecture": "arm64",
    "os": "linux",
    "config": {
        "Env": ["PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"],
        "Cmd": ["/bin/bash"],
    },
    "rootfs": {"type": "layers", "diff_ids": ["sha256:" + layer_d]},
    "history": [{"created_by": "linoxs bench/m0/image/build.sh"}],
}
cfg_d, cfg_n = put(json.dumps(config).encode())

manifest = {
    "schemaVersion": 2,
    "mediaType": "application/vnd.oci.image.manifest.v1+json",
    "config": {
        "mediaType": "application/vnd.oci.image.config.v1+json",
        "digest": "sha256:" + cfg_d,
        "size": cfg_n,
    },
    "layers": [{
        "mediaType": "application/vnd.oci.image.layer.v1.tar",
        "digest": "sha256:" + layer_d,
        "size": layer_n,
    }],
}
man_d, man_n = put(json.dumps(manifest).encode())

full_name = tag if "/" in tag else "docker.io/library/" + tag
index = {
    "schemaVersion": 2,
    "mediaType": "application/vnd.oci.image.index.v1+json",
    "manifests": [{
        "mediaType": "application/vnd.oci.image.manifest.v1+json",
        "digest": "sha256:" + man_d,
        "size": man_n,
        "platform": {"architecture": "arm64", "os": "linux"},
        "annotations": {
            "io.containerd.image.name": full_name,
            "org.opencontainers.image.ref.name": tag.rsplit(":", 1)[-1],
        },
    }],
}
with open(os.path.join(work, "index.json"), "w") as f:
    json.dump(index, f)
with open(os.path.join(work, "oci-layout"), "w") as f:
    json.dump({"imageLayoutVersion": "1.0.0"}, f)
with open(os.path.join(work, "manifest.json"), "w") as f:
    json.dump([{
        "Config": "blobs/sha256/" + cfg_d,
        "RepoTags": [tag],
        "Layers": ["blobs/sha256/" + layer_d],
    }], f)

with tarfile.open(os.path.join(work, "linoxs-m0.tar"), "w") as t:
    for name in ("oci-layout", "index.json", "manifest.json", "blobs"):
        t.add(os.path.join(work, name), arcname=name)
shutil.rmtree(os.path.join(work, "blobs"))
print("image", full_name, "layer sha256:" + layer_d[:12])
