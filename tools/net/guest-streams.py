# SPDX-License-Identifier: GPL-2.0
# In the guest: TCP server on 9000 (S n seed: send n bytes of the pattern;
# R n seed: receive and check them) and UDP echo on 9001. As a client
# (argv: HOST PORT): download and upload through outbound connections.
import socket, sys, threading, hashlib

def pattern(n, seed):
    block = hashlib.shake_128(str(seed).encode()).digest(1 << 20)
    while n > 0:
        yield block[:min(n, len(block))]
        n -= len(block)

def send(s, n, seed):
    for b in pattern(n, seed):
        s.sendall(b)

def check(s, n, seed):
    f = s.makefile("rb")
    for b in pattern(n, seed):
        if f.read(len(b)) != b:
            return b"BAD\n"
    return b"OK\n"

def one(c):
    c.settimeout(60)
    line = b""
    while not line.endswith(b"\n"):
        x = c.recv(1)
        if not x:
            return c.close()
        line += x
    op, n, seed = line.split()
    if op == b"S":
        send(c, int(n), int(seed))
    else:
        c.sendall(check(c, int(n), int(seed)))
    c.close()

def one_quiet(c):
    try:
        one(c)
    except (ConnectionError, ValueError):	# clients that leave half way are part of the test
        c.close()

def serve(addr, port):
    l = socket.create_server((addr, port), backlog=256)
    while True:
        threading.Thread(target=one_quiet, args=(l.accept()[0],), daemon=True).start()

def udp(addr, port):
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
    u.bind((addr, port))
    while True:
        d, a = u.recvfrom(65535)
        u.sendto(d, a)

if __name__ == "__main__":
    threading.Thread(target=udp, args=("0.0.0.0", 9001), daemon=True).start()
    if len(sys.argv) > 1:
        a = (sys.argv[1], int(sys.argv[2]))
        for n, seed in ((50_000_000, 1), (1, 2), (33_000, 3)):
            s = socket.create_connection(a); s.settimeout(30)
            s.sendall(b"S %d %d\n" % (n, seed)); print("down", n, check(s, n, seed).decode().strip(), flush=True); s.close()
            s = socket.create_connection(a); s.settimeout(30)
            s.sendall(b"R %d %d\n" % (n, seed)); send(s, n, seed); print("up", n, s.recv(10).decode().strip(), flush=True); s.close()
    serve("0.0.0.0", 9000)
