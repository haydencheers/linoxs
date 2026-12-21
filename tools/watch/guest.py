# SPDX-License-Identifier: GPL-2.0
"""guest.py DIR: watches DIR and all below with inotify; prints each event as
"MASKS PATH" and obeys stdin: "watch PATH", "read PATH", "write PATH TEXT",
"mv A B", "rm PATH", "quiet SEC" (prints "quiet" after SEC without events)."""
import ctypes, os, select, struct, sys, time
l = ctypes.CDLL(None, use_errno=True); fd = l.inotify_init1(0)
N = {2: "MODIFY", 4: "ATTRIB", 8: "CLOSE_WRITE", 0x40: "MOVED_FROM", 0x80: "MOVED_TO", 0x100: "CREATE", 0x200: "DELETE", 0x400: "DELETE_SELF", 0x800: "MOVE_SELF", 0x4000: "OVERFLOW", 0x8000: "IGNORED"}
MASK = 0xfce; wd = {}
def watch(p):
    w = l.inotify_add_watch(fd, p.encode(), MASK)
    if w < 0: print("error", p, os.strerror(ctypes.get_errno()), flush=True)
    else: wd[w] = p
def tree(p):
    watch(p)
    for e in os.scandir(p):
        if e.is_dir(follow_symlinks=False): tree(e.path)
root = sys.argv[1]; t = time.time()
if root != "-": tree(root)
print(f"ready {len(wd)} {time.time()-t:.2f}", flush=True)
inp = b""; quiet = None; last = time.time()
while True:
    r = select.select([fd, 0], [], [], .05)[0]
    if fd in r:
        b = os.read(fd, 1 << 20); o = 0; out = []; last = time.time()
        while o < len(b):
            w, m, c, n = struct.unpack_from("iIII", b, o); name = b[o+16:o+16+n].rstrip(b"\0").decode(); o += 16 + n
            p = wd.get(w, "?") + ("/" + name if name else "")
            out.append("|".join(v for k, v in N.items() if m & k) + (" dir " if m & 0x40000000 else " ") + p)
            if m & 0x40000000 and m & 0x180 and os.path.isdir(p): tree(p)
        print("\n".join(out), flush=True)
    if 0 in r:
        d = os.read(0, 65536)
        if not d: sys.exit()
        inp += d
        while b"\n" in inp:
            x, inp = inp.split(b"\n", 1); x = x.decode().split(" ")
            if x[0] == "watch": watch(x[1]); print("ok", flush=True)
            elif x[0] == "read": print("text", open(x[1]).read().strip(), flush=True)
            elif x[0] == "write": open(x[1], "w").write(x[2]); print("ok", flush=True)
            elif x[0] == "append":	# and look at the file by name, which compares it with the Mac
                f = open(x[1], "ab", 0); bad = 0; others = []
                for _ in range(3):	# others look at it all the time
                    if not (c := os.fork()):
                        while True: os.stat(x[1])
                    others.append(c)
                for i in range(int(x[2])):
                    f.write(b"0123456789"); n = os.stat(x[1]).st_size
                    bad += n != 10 * (i + 1) or (i % 50 == 0 and open(x[1], "rb").read() != b"0123456789" * (i + 1))
                for c in others: os.kill(c, 9); os.waitpid(c, 0)
                print("bad", bad, flush=True)
            elif x[0] == "mv": os.rename(x[1], x[2]); print("ok", flush=True)
            elif x[0] == "rm": os.unlink(x[1]); print("ok", flush=True)
            elif x[0] == "lost":	# how often macOS said so: the kernel's log
                b = ctypes.create_string_buffer(1 << 20); n = l.klogctl(3, b, len(b))
                print("lost", b.raw[:max(n, 0)].count(b"macOS lost"), flush=True)
            elif x[0] == "quiet": quiet = float(x[1]); last = time.time()
    if quiet and time.time() - last > quiet: print("quiet", flush=True); quiet = None
