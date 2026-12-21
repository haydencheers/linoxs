#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""image-layout.py ROOTFS.EXT4...: how much of an image's file data could be
shared with macOS's file cache in 16 KiB pages (plan B.1b)? A page can if its
16 KiB lie in one piece, starting at a multiple of 16 KiB of the disk file."""
import struct, sys
P = 16384
for path in sys.argv[1:]:
    f = open(path, "rb")
    def at(o, n): f.seek(o); return f.read(n)
    sb = at(1024, 1024)
    bs = 1024 << struct.unpack_from("<I", sb, 24)[0]
    inodes, = struct.unpack_from("<I", sb, 0); per, = struct.unpack_from("<I", sb, 40)
    isz, = struct.unpack_from("<H", sb, 88); incompat, = struct.unpack_from("<I", sb, 96)
    dsz = struct.unpack_from("<H", sb, 254)[0] if incompat & 0x80 else 32
    first = struct.unpack_from("<I", sb, 20)[0] + 1
    def extents(node, out):
        magic, n, _, depth = struct.unpack_from("<HHHH", node)
        if magic != 0xf30a: return
        for i in range(n):
            a, b, c, d = struct.unpack_from("<IHHI", node, 12 + 12 * i)
            if depth:
                lo, hi = struct.unpack_from("<IH", node, 12 + 12 * i + 4)
                extents(at((hi << 32 | lo) * bs, bs), out)
            elif b <= 32768: out.append((a, b, c << 32 | d))
    files = data = good = need = small = frags = 0
    for g in range((inodes + per - 1) // per):
        gd = at(first * bs + g * dsz, dsz)
        tab = struct.unpack_from("<I", gd, 8)[0] | (struct.unpack_from("<I", gd, 40)[0] << 32 if dsz >= 64 else 0)
        unused = struct.unpack_from("<H", gd, 28)[0]
        t = at(tab * bs, (per - unused) * isz)
        for k in range(len(t) // isz):
            i = t[k * isz:(k + 1) * isz]
            mode, = struct.unpack_from("<H", i); links, = struct.unpack_from("<H", i, 26); flags, = struct.unpack_from("<I", i, 32)
            size = struct.unpack_from("<I", i, 4)[0] | struct.unpack_from("<I", i, 108)[0] << 32
            if mode >> 12 != 8 or not links or not size or not flags & 0x80000 or g * per + k + 1 < 11: continue
            ex = []; extents(i[40:100], ex)
            files += 1; data += size; frags += len(ex)
            where = {a + j: d + j for a, n, d in ex for j in range(n)}
            r = P // bs
            for pg in range((size + P - 1) // P):
                last = min(r, (size - pg * P + bs - 1) // bs)	# the file's end may be a part
                b = [where.get(pg * r + j) for j in range(last)]
                need += 1
                if b[0] is not None and all(x == b[0] + j for j, x in enumerate(b)):
                    good += b[0] % r == 0; small += 1
    print(f"{path.split('/')[-2][:12]}: blocks of {bs}, {files} files, {data/1e6:.0f} MB, {frags/files:.2f} pieces a file; of their 16 KiB pages {100*small/need:.0f}% in one piece, {100*good/need:.0f}% usable as they lie")
