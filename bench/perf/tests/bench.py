# SPDX-License-Identifier: GPL-2.0
"""Python: interpreter, native libraries, processes, files, sockets."""
import http.client, http.server, json, multiprocessing, os, re, sqlite3, subprocess, sys, tempfile, threading, time


def metric(n, v, u, b):
    print(f"M python_{n} {v:.6g} {u} {b}", flush=True)


def ms(f):
    t = time.perf_counter()
    f()
    return (time.perf_counter() - t) * 1e3


def fib(n):
    return n if n < 2 else fib(n - 1) + fib(n - 2)


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    disable_nagle_algorithm = True

    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Length", "2")
        self.end_headers()
        self.wfile.write(b"ok")

    def log_message(self, *a):
        pass


if __name__ == "__main__":
    metric("startup", ms(lambda: [subprocess.run([sys.executable, "-c", "pass"], check=True) for _ in range(10)]) / 10, "ms", "down")
    metric("fib30", ms(lambda: fib(30)), "ms", "down")
    d = [{"id": i, "name": f"n{i}", "v": [i, i * 2, {"x": i / 3}]} for i in range(60000)]
    metric("json", ms(lambda: json.loads(json.dumps(d))), "ms", "down")
    txt = "the quick brown fox 12345 jumps over 678 lazy dogs\n" * 40000
    metric("regex", ms(lambda: re.findall(r"\b(\w+) (\d+)\b", txt)), "ms", "down")

    import numpy as np
    a = np.random.default_rng(1).random((900, 900))
    a @ a
    metric("numpy_matmul", ms(lambda: [a @ a for _ in range(5)]) / 5, "ms", "down")

    with tempfile.TemporaryDirectory() as t:
        c = sqlite3.connect(t + "/x.db")
        c.execute("create table t(a integer primary key, b text)")

        def ins():
            for i in range(300):
                c.execute("insert into t(b) values(?)", (str(i),))
                c.commit()
        metric("sqlite_300_commits", ms(ins), "ms", "down")
        c.executemany("insert into t(b) values(?)", ((str(i),) for i in range(300000)))
        c.commit()
        metric("sqlite_scan", ms(lambda: [c.execute("select count(*),sum(length(b)) from t where b like '%77%'").fetchone() for _ in range(5)]), "ms", "down")
        c.close()

    def pool():
        with multiprocessing.get_context("fork").Pool(4) as p:
            p.map(fib, [22] * 64, chunksize=1)
    status = 0
    try:
        metric("multiprocessing", ms(pool), "ms", "down")
    except Exception as e:
        print("multiprocessing failed:", e, file=sys.stderr)
        status = 1

    s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=s.serve_forever, daemon=True).start()
    c = http.client.HTTPConnection("127.0.0.1", s.server_address[1])

    def get():
        for _ in range(1500):
            c.request("GET", "/")
            c.getresponse().read()
    metric("http", 1500 / ms(get) * 1e3, "req/s", "up")
    sys.stdout.flush()
    os._exit(status)
