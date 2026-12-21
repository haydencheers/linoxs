# SPDX-License-Identifier: GPL-2.0
"""Each visit adds a row to the database and one to a counter in the cache."""
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import psycopg, redis

cache = redis.from_url(os.environ["CACHE"])
with psycopg.connect(os.environ["DATABASE"]) as db:
    db.execute("CREATE TABLE IF NOT EXISTS visits (at timestamptz DEFAULT now())")

class Page(BaseHTTPRequestHandler):
    def do_GET(self):
        with psycopg.connect(os.environ["DATABASE"]) as db:
            db.execute("INSERT INTO visits DEFAULT VALUES")
            rows = db.execute("SELECT count(*) FROM visits").fetchone()[0]
        body = f"visits: {rows} in the database, {cache.incr('visits')} in the cache\n".encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

ThreadingHTTPServer(("", 8080), Page).serve_forever()
