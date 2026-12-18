#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""elfscan.py ROOT [--page 16384] [--json OUT]

Static 16 KiB page-size check of every arm64 ELF under ROOT (an extracted
Linux root). For each file's PT_LOAD segments:

  ok         every segment's p_vaddr and p_offset agree modulo the page
             size, and no two segments with different permissions share a
             page: loads as on a 4 KiB kernel.
  shared     loadable, but segments with different permissions share a
             page (the loader gives the page one protection; code can lose
             X or read-only data can become writable). p_align < page.
  misaligned p_vaddr and p_offset disagree modulo the page size: the
             kernel (binfmt_elf) or the dynamic loader cannot mmap it.

Owning package comes from dpkg's or apk's database when present.
"""
import json
import os
import struct
import sys

PT_LOAD = 1
EM_AARCH64 = 183


def segments(path):
    with open(path, 'rb') as f:
        h = f.read(64)
        if len(h) < 64 or h[:4] != b'\x7fELF' or h[4] != 2 or h[5] != 1:
            return None
        e_type, e_machine = struct.unpack_from('<HH', h, 16)
        if e_machine != EM_AARCH64 or e_type not in (2, 3):
            return None
        e_phoff, = struct.unpack_from('<Q', h, 32)
        e_phentsize, e_phnum = struct.unpack_from('<HH', h, 54)
        f.seek(e_phoff)
        ph = f.read(e_phentsize * e_phnum)
    segs = []
    for i in range(e_phnum):
        p_type, p_flags, p_offset, p_vaddr, _, p_filesz, p_memsz, p_align = \
            struct.unpack_from('<IIQQQQQQ', ph, i * e_phentsize)
        if p_type == PT_LOAD:
            segs.append((p_flags & 7, p_offset, p_vaddr, p_memsz, p_align))
    return e_type, segs


def classify(segs, page):
    if any((v - o) % page for _, o, v, _, _ in segs):
        return 'misaligned'
    pages = {}
    for flags, _, v, memsz, _ in segs:
        for pg in range(v // page, (v + max(memsz, 1) - 1) // page + 1):
            pages.setdefault(pg, set()).add(flags)
    if any(len(s) > 1 for s in pages.values()):
        return 'shared'
    return 'ok'


def owners(root):
    own = {}
    info = os.path.join(root, 'var/lib/dpkg/info')
    if os.path.isdir(info):
        for n in os.listdir(info):
            if n.endswith('.list'):
                pkg = n[:-5].split(':')[0]
                with open(os.path.join(info, n), errors='replace') as f:
                    for line in f:
                        own[line.strip()] = pkg
    apk = os.path.join(root, 'lib/apk/db/installed')
    if os.path.isfile(apk):
        pkg = d = None
        with open(apk, errors='replace') as f:
            for line in f:
                if line.startswith('P:'):
                    pkg = line[2:].strip()
                elif line.startswith('F:'):
                    d = line[2:].strip()
                elif line.startswith('R:') and pkg:
                    own['/' + d + '/' + line[2:].strip()] = pkg
    return own


def main():
    args = sys.argv[1:]
    page, out = 16384, None
    if '--page' in args:
        i = args.index('--page'); page = int(args[i + 1]); del args[i:i + 2]
    if '--json' in args:
        i = args.index('--json'); out = args[i + 1]; del args[i:i + 2]
    root = os.path.abspath(args[0])
    own = owners(root)
    res = []
    for d, dirs, files in os.walk(root):
        for n in files:
            p = os.path.join(d, n)
            if os.path.islink(p) or not os.path.isfile(p):
                continue
            try:
                r = segments(p)
            except OSError:
                continue
            if not r:
                continue
            e_type, segs = r
            rel = '/' + os.path.relpath(p, root)
            # usr-merge: dpkg lists /bin/x for /usr/bin/x and vice versa
            pkg = own.get(rel) or own.get(rel.replace('/usr/', '/', 1)) or '?'
            res.append({'path': rel, 'pkg': pkg,
                        'type': 'exec' if e_type == 2 else 'dyn',
                        'min_align': min((s[4] for s in segs), default=0),
                        'class': classify(segs, page)})
    counts = {}
    for r in res:
        counts[r['class']] = counts.get(r['class'], 0) + 1
    print(f'{root}: {len(res)} arm64 ELF files; page {page}')
    for k in ('ok', 'shared', 'misaligned'):
        print(f'  {k:10} {counts.get(k, 0)}')
    aligns = {}
    for r in res:
        aligns[r['min_align']] = aligns.get(r['min_align'], 0) + 1
    print('  smallest p_align per file: ' +
          ', '.join(f'{a}: {n}' for a, n in sorted(aligns.items())))
    for r in res:
        if r['class'] != 'ok':
            print(f"  {r['class']:10} {r['pkg']:24} {r['path']} (p_align {r['min_align']})")
    if out:
        with open(out, 'w') as f:
            json.dump(res, f, indent=1)


if __name__ == '__main__':
    main()
