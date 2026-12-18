#!/usr/bin/env python3
"""registry.py LAYOUT PORTFILE: a tiny container registry for tests. Serves an
OCI layout as HOST/test/app:1 the way Docker Hub does: 401 with a Bearer
challenge, a token service, and blobs through a redirect to another host name
(localhost -> 127.0.0.1), which must not receive the token. HOST/test/bad:1 is
the same image with one byte of its last layer changed. Prints "LEAK" if a
redirected request carries the token."""
import http.server
import json
import os
import sys

layout, portfile = sys.argv[1:3]
TOKEN = "test-token"


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def reply(self, code, body=b"", **headers):
        self.send_response(code)
        for k, v in headers.items():
            self.send_header(k.replace("_", "-"), v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        port = self.server.server_address[1]
        path, _, query = self.path.partition("?")
        part = path.strip("/").split("/")
        auth = self.headers.get("Authorization")
        if part[0] == "token":
            ok = "service=reg" in query and "scope=repository" in query
            return self.reply(200 if ok else 400, json.dumps({"token": TOKEN}).encode())
        if part[0] == "cdn":
            if auth:
                print("LEAK", flush=True)
            data = self.blob(part[2])
            if part[1] == "bad" and part[2] == self.last_layer():
                data = data[:-1] + bytes([data[-1] ^ 1])
            return self.reply(200, data)
        if len(part) != 5 or part[:2] != ["v2", "test"] or part[2] not in ("app", "bad"):
            return self.reply(404)
        if auth != "Bearer " + TOKEN:
            return self.reply(401, WWW_Authenticate='Bearer realm="http://localhost:%d/token",service="reg",'
                                                    'scope="repository:test/%s:pull"' % (port, part[2]))
        if part[3] == "manifests":
            if part[4] == "1":
                with open(os.path.join(layout, "index.json"), "rb") as f:
                    return self.reply(200, f.read(), Content_Type="application/vnd.oci.image.index.v1+json")
            if not part[4].startswith("sha256:"):
                return self.reply(404)
            return self.reply(200, self.blob(part[4][7:]), Content_Type="application/vnd.oci.image.manifest.v1+json")
        return self.reply(307, Location="http://127.0.0.1:%d/cdn/%s/%s" % (port, part[2], part[4][7:]))

    def blob(self, h):
        with open(os.path.join(layout, "blobs/sha256", os.path.basename(h)), "rb") as f:
            return f.read()

    def last_layer(self):
        with open(os.path.join(layout, "index.json")) as f:
            man = json.load(f)["manifests"][-1]["digest"][7:]
        return json.loads(self.blob(man))["layers"][-1]["digest"][7:]


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
with open(portfile, "w") as f:
    f.write(str(server.server_address[1]))
server.serve_forever()
