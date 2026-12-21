# SPDX-License-Identifier: GPL-2.0
"""hog.py: the guest's side of exit-test.py. Commands on stdin:
  fill MB      allocate and write MB, answer "filled"
  free         let it go, answer "freed"
  cache        read the files of /usr, answer "cached MB SECONDS"
  idle SEC     let go of the file cache after SEC idle seconds (0: never)
  stress SEC   on every CPU: allocate, write, wait, check, free; answer "stress N blocks, B bad"
"""
import mmap, multiprocessing as mp, os, random, sys, time

def pages(m, n, tag, check=False):
    bad = 0
    for i in range(0, n, 16384):
        v = (tag * 1000003 + i).to_bytes(8, "little")
        if check:
            bad += m[i:i+8] != v or m[i+8184:i+8192] != v or m[i+16376:i+16384] != bytes(8)
        else:
            m[i:i+8] = v; m[i+8184:i+8192] = v
    return bad

def worker(k, until, q):
    r = random.Random(k); blocks = []; n = bad = 0
    while time.time() < until:
        while blocks and (len(blocks) > 6 or r.random() < .5):
            m, size, tag = blocks.pop(r.randrange(len(blocks))); bad += pages(m, size, tag, True); m.close(); n += 1
        size = 16384 * r.choice((1, 7, 64, 100, 640, 1024, 3000)); tag = r.randrange(1 << 40)
        m = mmap.mmap(-1, size); pages(m, size, tag); blocks.append((m, size, tag))
        if r.random() < .1:		# long enough for free memory to be given away
            if r.random() < .5:
                for m, size, tag in blocks:
                    bad += pages(m, size, tag, True); m.close(); n += 1
                blocks = []
            time.sleep(r.choice((.5, 3)))
    for m, size, tag in blocks:
        bad += pages(m, size, tag, True)
    q.put((n, bad))

if __name__ == "__main__":
    held = None
    print("ready", flush=True)
    for line in sys.stdin:
        w = line.split()
        if w[0] == "fill":
            n = int(w[1]) << 20; held = mmap.mmap(-1, n); t = time.time()
            for i in range(0, n, 16384):
                held[i] = 1
            print(f"filled {time.time()-t:.3f}", flush=True)
        elif w[0] == "free":
            held.close(); print("freed", flush=True)
        elif w[0] == "cache":
            t = time.time(); n = 0
            for d, _, files in os.walk("/usr"):
                for f in files:
                    p = os.path.join(d, f)
                    if os.path.isfile(p) and not os.path.islink(p):
                        with open(p, "rb") as h:
                            while b := h.read(1 << 20):
                                n += len(b)
            print(f"cached {n >> 20} {time.time()-t:.2f}", flush=True)
        elif w[0] == "idle":
            open("/sys/module/giveback/parameters/idle_seconds", "w").write(w[1])
            print("ok", flush=True)
        elif w[0] == "stress":
            q = mp.Queue(); P = [mp.Process(target=worker, args=(k, time.time() + float(w[1]), q)) for k in range(2 * os.cpu_count())]
            [p.start() for p in P]; R = [q.get() for _ in P]; [p.join() for p in P]
            print(f"stress {sum(r[0] for r in R)} blocks, {sum(r[1] for r in R)} bad", flush=True)
