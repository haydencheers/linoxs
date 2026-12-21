#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""minild: a tiny static linker for aarch64 Linux ELF test programs.

Why it exists: this Mac has no ld.lld (Xcode ships no ELF linker, Apple's ld
only writes Mach-O), but Apple clang can emit aarch64 ELF relocatable objects
with --target=aarch64-linux-gnu -c. minild links those into a static ET_EXEC.

Scope is deliberately small: non-PIC objects, no shared libraries, no TLS, no
GOT/PLT, no linker scripts. Output layout matches what ld.lld does by default
for aarch64 static executables in the ways a loader cares about:
  - base address 0x400000 (lld uses 0x200000 + headers; a loader does not care)
  - one R+X PT_LOAD (.text, .rodata) and one R+W PT_LOAD (.data, .bss)
  - segments aligned to 64 KiB (lld's default max-page-size on aarch64), with
    p_offset congruent to p_vaddr modulo the alignment
  - a PT_GNU_STACK header (non-executable stack)

Usage: minild.py -o out [-e _start] a.o b.o ...
"""
import argparse
import struct
import sys

BASE = 0x400000
ALIGN = 0x10000

# ELF constants
SHT_PROGBITS, SHT_SYMTAB, SHT_STRTAB, SHT_RELA, SHT_NOBITS = 1, 2, 3, 4, 8
SHT_INIT_ARRAY, SHT_FINI_ARRAY = 14, 15
SHF_WRITE, SHF_ALLOC, SHF_EXECINSTR = 1, 2, 4
SHN_UNDEF, SHN_ABS, SHN_COMMON = 0, 0xFFF1, 0xFFF2
STB_LOCAL, STB_GLOBAL, STB_WEAK = 0, 1, 2

R = {
    257: "ABS64", 258: "ABS32", 261: "PREL32", 260: "PREL64",
    273: "LD_PREL_LO19", 274: "ADR_PREL_LO21", 275: "ADR_PREL_PG_HI21",
    276: "ADR_PREL_PG_HI21_NC", 277: "ADD_ABS_LO12_NC", 278: "LDST8_ABS_LO12_NC",
    279: "TSTBR14", 280: "CONDBR19", 282: "JUMP26", 283: "CALL26",
    284: "LDST16_ABS_LO12_NC", 285: "LDST32_ABS_LO12_NC",
    286: "LDST64_ABS_LO12_NC", 299: "LDST128_ABS_LO12_NC",
    0: "NONE",
}


def die(msg):
    sys.exit("minild: " + msg)


class Obj:
    def __init__(self, path):
        self.path = path
        self.data = open(path, "rb").read()
        d = self.data
        if d[:4] != b"\x7fELF" or d[4] != 2 or d[5] != 1:
            die(f"{path}: not a 64-bit little-endian ELF")
        (e_type, e_machine) = struct.unpack_from("<HH", d, 16)
        if e_type != 1 or e_machine != 183:
            die(f"{path}: not an aarch64 relocatable object")
        e_shoff, = struct.unpack_from("<Q", d, 0x28)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 0x3A)
        self.sh = []
        for i in range(e_shnum):
            f = struct.unpack_from("<IIQQQQIIQQ", d, e_shoff + i * e_shentsize)
            self.sh.append(dict(name=f[0], type=f[1], flags=f[2], addr=f[3],
                                offset=f[4], size=f[5], link=f[6], info=f[7],
                                align=f[8], entsize=f[9]))
        shstr = self.sh[e_shstrndx]
        for s in self.sh:
            s["sname"] = self.cstr(shstr["offset"] + s["name"])
        self.syms = []
        for s in self.sh:
            if s["type"] == SHT_SYMTAB:
                strtab = self.sh[s["link"]]
                for j in range(s["size"] // 24):
                    n, info, other, shndx, val, size = struct.unpack_from(
                        "<IBBHQQ", d, s["offset"] + j * 24)
                    self.syms.append(dict(name=self.cstr(strtab["offset"] + n),
                                          bind=info >> 4, type=info & 15,
                                          shndx=shndx, value=val, size=size))
        self.addr = {}  # section index -> output address

    def cstr(self, off):
        end = self.data.index(b"\0", off)
        return self.data[off:end].decode()

    def contents(self, i):
        s = self.sh[i]
        return self.data[s["offset"]:s["offset"] + s["size"]]


def classify(s):
    if not (s["flags"] & SHF_ALLOC):
        return None
    if s["type"] in (SHT_INIT_ARRAY, SHT_FINI_ARRAY):
        die(f"section {s['sname']}: constructors are not supported")
    if s["flags"] & SHF_EXECINSTR:
        return "text"
    if s["flags"] & SHF_WRITE:
        return "bss" if s["type"] == SHT_NOBITS else "data"
    if s["type"] == SHT_NOBITS:
        return "bss"
    return "rodata"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-o", required=True)
    ap.add_argument("-e", default="_start")
    ap.add_argument("objs", nargs="+")
    a = ap.parse_args()
    objs = [Obj(p) for p in a.objs]

    # Lay out: [ELF hdr + phdrs][text][rodata] | 64K | [data][bss]
    groups = {"text": [], "rodata": [], "data": [], "bss": []}
    for o in objs:
        for i, s in enumerate(o.sh):
            g = classify(s)
            if g:
                groups[g].append((o, i))

    hdr_size = 64 + 56 * 3
    addr = BASE + hdr_size
    for g in ("text", "rodata"):
        for o, i in groups[g]:
            al = max(o.sh[i]["align"], 1)
            addr = (addr + al - 1) & -al
            o.addr[i] = addr
            addr += o.sh[i]["size"]
    rx_end = addr
    # RW segment: same offset modulo ALIGN as its address, like lld.
    rw_file_off = rx_end - BASE
    rw_start = ((rx_end + ALIGN - 1) & -ALIGN) + (rw_file_off % ALIGN)
    addr = rw_start
    for g in ("data", "bss"):
        if g == "bss":
            data_end = addr
        for o, i in groups[g]:
            al = max(o.sh[i]["align"], 1)
            addr = (addr + al - 1) & -al
            o.addr[i] = addr
            addr += o.sh[i]["size"]
    rw_end = addr

    # Global symbols.
    gsym = {}
    for o in objs:
        for s in o.syms:
            if s["bind"] == STB_LOCAL or s["shndx"] == SHN_UNDEF:
                continue
            if s["shndx"] == SHN_COMMON:
                die(f"{o.path}: common symbol {s['name']}: build with -fno-common")
            v = s["value"] if s["shndx"] == SHN_ABS else o.addr.get(s["shndx"])
            if v is None:
                continue
            if s["shndx"] != SHN_ABS:
                v += s["value"]
            if s["name"] in gsym and s["bind"] != STB_WEAK:
                if gsym[s["name"]][1] != STB_WEAK:
                    die(f"duplicate symbol {s['name']}")
            if s["name"] not in gsym or gsym[s["name"]][1] == STB_WEAK:
                gsym[s["name"]] = (v, s["bind"])

    def symaddr(o, idx):
        s = o.syms[idx]
        if s["shndx"] == SHN_UNDEF:
            if s["name"] in gsym:
                return gsym[s["name"]][0]
            if s["bind"] == STB_WEAK:
                return 0
            die(f"{o.path}: undefined symbol {s['name']}")
        if s["shndx"] == SHN_ABS:
            return s["value"]
        if s["shndx"] not in o.addr:
            die(f"{o.path}: symbol {s['name']} in a discarded section")
        return o.addr[s["shndx"]] + s["value"]

    # Section bytes, then relocations.
    image = {}
    for o in objs:
        for i in o.addr:
            if o.sh[i]["type"] != SHT_NOBITS:
                image[(id(o), i)] = bytearray(o.contents(i))

    def check(cond, what):
        if not cond:
            die("relocation out of range: " + what)

    for o in objs:
        for rs in o.sh:
            if rs["type"] != SHT_RELA or rs["info"] not in o.addr:
                continue
            tgt = rs["info"]
            buf = image[(id(o), tgt)]
            for j in range(rs["size"] // 24):
                off, info, addend = struct.unpack_from("<QQq", o.data, rs["offset"] + j * 24)
                typ, symi = info & 0xFFFFFFFF, info >> 32
                name = R.get(typ)
                if name is None:
                    die(f"{o.path}: unsupported relocation type {typ}")
                if name == "NONE":
                    continue
                S = symaddr(o, symi)
                A = addend
                P = o.addr[tgt] + off
                ins = struct.unpack_from("<I", buf, off)[0] if name not in ("ABS64", "PREL64") else 0
                what = f"{name} in {o.path}:{o.sh[tgt]['sname']}+{off:#x}"
                if name == "ABS64":
                    struct.pack_into("<Q", buf, off, (S + A) & (2**64 - 1))
                    continue
                if name == "PREL64":
                    struct.pack_into("<q", buf, off, S + A - P)
                    continue
                if name == "ABS32":
                    v = S + A
                    check(0 <= v < 2**32, what)
                    struct.pack_into("<I", buf, off, v)
                    continue
                if name == "PREL32":
                    v = S + A - P
                    check(-2**31 <= v < 2**31, what)
                    struct.pack_into("<i", buf, off, v)
                    continue
                if name in ("ADR_PREL_PG_HI21", "ADR_PREL_PG_HI21_NC"):
                    v = ((S + A) & ~0xFFF) - (P & ~0xFFF)
                    v >>= 12
                    check(-2**20 <= v < 2**20, what)
                    ins = (ins & 0x9F00001F) | ((v & 3) << 29) | (((v >> 2) & 0x7FFFF) << 5)
                elif name == "ADR_PREL_LO21":
                    v = S + A - P
                    check(-2**20 <= v < 2**20, what)
                    ins = (ins & 0x9F00001F) | ((v & 3) << 29) | (((v >> 2) & 0x7FFFF) << 5)
                elif name == "ADD_ABS_LO12_NC":
                    ins = (ins & ~(0xFFF << 10)) | (((S + A) & 0xFFF) << 10)
                elif name.startswith("LDST") and name.endswith("_ABS_LO12_NC"):
                    shift = {"LDST8": 0, "LDST16": 1, "LDST32": 2, "LDST64": 3, "LDST128": 4}[name.split("_")[0]]
                    lo = (S + A) & 0xFFF
                    check(lo % (1 << shift) == 0, what + " (misaligned)")
                    ins = (ins & ~(0xFFF << 10)) | ((lo >> shift) << 10)
                elif name in ("JUMP26", "CALL26"):
                    v = S + A - P
                    check(v % 4 == 0 and -2**27 <= v < 2**27, what)
                    ins = (ins & 0xFC000000) | ((v >> 2) & 0x3FFFFFF)
                elif name in ("CONDBR19", "LD_PREL_LO19"):
                    v = S + A - P
                    check(v % 4 == 0 and -2**20 <= v < 2**20, what)
                    ins = (ins & ~(0x7FFFF << 5)) | (((v >> 2) & 0x7FFFF) << 5)
                elif name == "TSTBR14":
                    v = S + A - P
                    check(v % 4 == 0 and -2**15 <= v < 2**15, what)
                    ins = (ins & ~(0x3FFF << 5)) | (((v >> 2) & 0x3FFF) << 5)
                struct.pack_into("<I", buf, off, ins)

    if a.e not in gsym:
        die(f"entry symbol {a.e} not defined")
    entry = gsym[a.e][0]

    # Write the file: file offset == vaddr - BASE for RX; RW follows RX.
    out = bytearray(rw_file_off + (data_end - rw_start))
    for o in objs:
        for i, v in o.addr.items():
            if o.sh[i]["type"] == SHT_NOBITS:
                continue
            fo = v - BASE if v < rw_start else rw_file_off + (v - rw_start)
            b = image[(id(o), i)]
            out[fo:fo + len(b)] = b

    ehdr = struct.pack("<4sBBBBB7xHHIQQQIHHHHHH", b"\x7fELF", 2, 1, 1, 0, 0,
                       2, 183, 1, entry, 64, 0, 0, 64, 56, 3, 64, 0, 0)
    PT_LOAD, PT_GNU_STACK = 1, 0x6474E551
    ph = struct.pack("<IIQQQQQQ", PT_LOAD, 5, 0, BASE, BASE, rx_end - BASE, rx_end - BASE, ALIGN)
    ph += struct.pack("<IIQQQQQQ", PT_LOAD, 6, rw_file_off, rw_start, rw_start,
                      data_end - rw_start, rw_end - rw_start, ALIGN)
    ph += struct.pack("<IIQQQQQQ", PT_GNU_STACK, 6, 0, 0, 0, 0, 0, 16)
    out[0:len(ehdr) + len(ph)] = ehdr + ph
    with open(a.o, "wb") as f:
        f.write(out)


if __name__ == "__main__":
    main()
