"""Generate the kernel <-> host contract for M2 (decision 0004).

Inputs (this directory):
  os.h.pinned      arch/um/include/shared/os.h at the pinned kernel commit
  os-functions.tsv every os.h function: name, class, defining file(s),
                   ABI issues, prototype (derived from the pinned tree)
  upcalls.tsv      kernel symbols the host layer uses: symbol, kind, group,
                   prototype (derived from llvm-nm on the built kernel)

Outputs:
  host/include/linoxs/hostabi.h   the two tables, shared by both sides
  docs/hostabi.md                 the same, as a reviewable table

    python3 -I tools/hostabi/gen.py
"""
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(os.path.dirname(here))

VERSION = 1

# os.h classes from os-functions.tsv, and where each lives under decision 0004.
PLACE = {
    "host": "host (Darwin port of os-Linux)",
    "kernel": "kernel (already kernel code)",
    "smp": "omitted (CONFIG_SMP=n)",
    "none": "omitted (declared, never defined)",
}
# skas functions split: kernel-thread mechanics stay in the kernel (they only
# use kernel_setjmp and one host call); the userspace backend is a stub in M2
# and the HVF backend in M3.
KTHREAD = {"new_thread", "switch_threads", "start_idle_thread",
           "initial_thread_cb_skas", "halt_skas", "reboot_skas"}
# Variadic os.h functions cannot cross the boundary (decision 0003, rule 1):
# the kernel formats, the host receives a string.
REPLACED = {
    "os_info": "void (*os_info_str)(const char *msg)",
    "os_warn": "void (*os_warn_str)(const char *msg)",
}


# Downcalls beyond os.h (decision 0004, addendum): host-side terminal
# operations the console drivers (arch/um/drivers/fd.c, chan_user.c) need,
# so those drivers can stay kernel code instead of moving to the host.
EXTRA = [
    ("os_isatty", "int os_isatty(int fd);",
     "1 if fd is a terminal, else 0"),
    ("os_window_size", "int os_window_size(int fd, int *rows_out, int *cols_out);",
     "TIOCGWINSZ; 0 or -errno"),
    ("os_tty_save", "int os_tty_save(int fd, void *buf, int len);",
     "save terminal state into an opaque buffer of OS_TTY_STATE_SIZE bytes; 0 or -errno"),
    ("os_tty_restore", "int os_tty_restore(int fd, const void *buf, int len);",
     "restore state saved by os_tty_save (TCSAFLUSH); 0 or -errno"),
    ("os_console_write", "int os_console_write(int fd, const char *buf, int n);",
     "generic_console_write: write with output processing (OPOST) off if fd is a tty; bytes written or -errno"),
]


def read_tsv(name):
    with open(os.path.join(here, name)) as f:
        lines = [l.rstrip("\n") for l in f if l.strip()]
    if lines and lines[0].startswith("symbol\t"):
        lines = lines[1:]
    return [l.split("\t") for l in lines]


# The header cannot include libc headers (the kernel side is freestanding), so
# library typedefs become the types they are on both LP64 ABIs.
PLAIN = [
    (r"\bssize_t\b", "long"),
    (r"\bsize_t\b", "unsigned long"),
    (r"\bpid_t\b", "int"),
    (r"\benum um_irq_type\b", "int"),          # enum: int-sized on both
    (r"\bjmp_buf\s*\*", "void *"),             # UML jmp_buf is struct __jmp_buf[1]
]


def plain(p):
    for pat, rep in PLAIN:
        p = re.sub(pat, rep, p)
    return p


def to_member(proto):
    """'extern int foo(int a, char *b);' -> 'int (*foo)(int a, char *b);'"""
    p = plain(proto)
    p = re.sub(r"__attribute__\s*\(\(.*?\)\)", "", p)
    p = re.sub(r"\b__(acquires|releases)\(.*?\)\)?", "", p)
    p = p.replace("extern ", "").strip().rstrip(";").strip()
    m = re.match(r"(.*?)(\b\w+)\s*\((.*)\)\s*$", p)
    if not m:
        raise ValueError("cannot parse: " + proto)
    ret, name, args = m.group(1).strip(), m.group(2), m.group(3).strip()
    return f"{ret} (*{name})({args or 'void'});"


def main():
    funcs = read_tsv("os-functions.tsv")
    ups = read_tsv("upcalls.tsv")

    down, doc_down = [], []
    for name, cls, where, issues, proto in funcs:
        if cls == "backend":
            place = "kernel (kernel-thread code)" if name in KTHREAD else \
                "kernel stub in M2, HVF backend in M3"
        else:
            place = PLACE[cls]
        doc_down.append((name, place, where, issues, proto))
        if cls != "host":
            continue
        if name in REPLACED:
            down.append(f"\t{REPLACED[name]};")
        else:
            down.append("\t" + to_member(proto))

    for name, proto, what in EXTRA:
        down.append("\t" + to_member(proto))
        doc_down.append((name, "host (addition for console drivers)", "-", "", proto + " /* " + what + " */"))

    up, doc_up = [], []
    for sym, kind, group, proto in ups:
        doc_up.append((sym, kind, group, proto))
        if group != "m2" or proto.startswith("("):
            continue
        if sym == "_printk":
            up.append("\tvoid (*printk_str)(const char *msg);")
        elif sym == "panic":
            up.append("\tvoid (*panic_str)(const char *msg) __attribute__((noreturn));")
        elif kind == "data":
            m = re.match(r"(?:extern\s+)?(.*?)\b(\w+)\s*(\[\])?;", proto)
            up.append(f"\t{m.group(1).strip()} *{m.group(2)};")
        else:
            up.append("\t" + to_member(proto))

    hdr = f"""/*
 * GENERATED by tools/hostabi/gen.py -- do not edit by hand.
 *
 * The contract between the UML kernel (an ELF image) and the linoxs macOS
 * host that loads it (decisions 0003 and 0004). Both sides include this.
 *
 *  - linoxs_downcalls: implemented by the host, called by the kernel. One
 *    member per os.h function the host provides (the Darwin port of
 *    arch/um/os-Linux), with os.h's own signature.
 *  - linoxs_upcalls: implemented by the kernel, called by the host. Kernel
 *    variables the host reads or writes are passed as pointers.
 *
 * Boundary rules (decision 0003): no variadic members, no char/short
 * arguments, at most 8 arguments, kernel built with -ffixed-x18. Signal
 * handlers receive a Linux-layout siginfo and uml_pt_regs built by the host,
 * and `mc` points to a struct linoxs_sigctx, never a Darwin ucontext.
 */
#ifndef LINOXS_HOSTABI_H
#define LINOXS_HOSTABI_H

#define LINOXS_HOSTABI_VERSION {VERSION}

/* Types from arch/um/include/shared; the host build provides the same
 * definitions (host/include/linoxs/um_types.h). */
struct uml_stat;
struct openflags;
struct uml_pt_regs;
struct siginfo;
struct mm_id;
struct os_helper_thread;
struct stub_syscall;

struct linoxs_sigctx {{
	unsigned long pc;
	unsigned long sp;
	unsigned long fault_addr;
	unsigned long esr;   /* exception syndrome, when the host has it */
	unsigned long regs[31];
	unsigned long pstate;
}};

/* Size of the opaque buffer for os_tty_save/os_tty_restore (Darwin's
 * struct termios is 72 bytes, Linux's 60). */
#define OS_TTY_STATE_SIZE 128

struct linoxs_downcalls {{
	long version;
{chr(10).join(down)}
}};

struct linoxs_upcalls {{
	long version;
{chr(10).join(up)}
}};

/* Both sides must agree on layout: every member is pointer-sized. */
_Static_assert(sizeof(struct linoxs_downcalls) == {8 * (1 + len(down))},
	       "linoxs_downcalls layout");
_Static_assert(sizeof(struct linoxs_upcalls) == {8 * (1 + len(up))},
	       "linoxs_upcalls layout");
_Static_assert(sizeof(struct linoxs_sigctx) == {8 * 36}, "linoxs_sigctx layout");

/* The kernel image's entry point: the host passes its table and receives the
 * kernel's. Returns 0 on success. */
typedef int (*linoxs_kernel_entry)(const struct linoxs_downcalls *down,
				   const struct linoxs_upcalls **up_out);

#endif
"""
    hpath = os.path.join(root, "host", "include", "linoxs", "hostabi.h")
    os.makedirs(os.path.dirname(hpath), exist_ok=True)
    with open(hpath, "w") as f:
        f.write(hdr)

    # ---- host-side helpers: prototypes, the table, weak aborting stubs ----
    host_funcs = []  # (name, prototype without trailing ';')
    for line in down:
        m = re.match(r"\t(.*?)\(\*(\w+)\)\((.*)\);", line)
        ret, name, args = m.group(1).strip(), m.group(2), m.group(3)
        attr = " __attribute__((noreturn))" if name == "os_dump_core" else ""
        host_funcs.append((name, f"{ret} {name}({args}){attr}"))
    gdir = os.path.join(root, "host", "os-darwin", "gen")
    os.makedirs(gdir, exist_ok=True)
    banner = "/* GENERATED by tools/hostabi/gen.py -- do not edit by hand. */\n"
    with open(os.path.join(root, "host", "include", "linoxs", "os_host.h"), "w") as f:
        f.write(banner + "/* Prototypes of every downcall the host implements (os.h\n"
                " * signatures with libc typedefs spelled out; os_info/os_warn take a\n"
                " * finished string). Implementations live in host/os-darwin/. */\n"
                "#ifndef LINOXS_OS_HOST_H\n#define LINOXS_OS_HOST_H\n\n"
                "#include <linoxs/um_types.h>\n\n"
                "struct os_helper_thread;\n"
                "struct linoxs_upcalls;\n\n"
                "/* The kernel's upcall table, set once the kernel has started\n"
                " * (host/os-darwin/upcalls.c). Tests may point it at a mock. */\n"
                "extern const struct linoxs_upcalls *linoxs_up;\n\n")
        for name, p in host_funcs:
            f.write(p + ";\n")
        f.write("\n#endif\n")
    with open(os.path.join(gdir, "table.c"), "w") as f:
        f.write(banner + "#include <linoxs/hostabi.h>\n#include <linoxs/os_host.h>\n\n"
                "const struct linoxs_downcalls linoxs_downcalls = {\n"
                "\t.version = LINOXS_HOSTABI_VERSION,\n")
        for name, _ in host_funcs:
            f.write(f"\t.{name} = {name},\n")
        f.write("};\n")
    with open(os.path.join(gdir, "stubs.c"), "w") as f:
        f.write(banner + "/* Weak definitions of every downcall. A real implementation in\n"
                " * host/os-darwin/ overrides its stub at link time (objects are linked\n"
                " * directly, not from an archive). Calling a stub aborts with its name, so\n"
                " * a boot shows exactly which host function is still missing. */\n"
                "#include <linoxs/os_host.h>\n#include <stdio.h>\n#include <stdlib.h>\n\n"
                "__attribute__((noreturn)) static void missing(const char *name)\n{\n"
                "\tfprintf(stderr, \"linoxs: host function %s is not implemented\\n\", name);\n"
                "\tabort();\n}\n\n"
                "#pragma clang diagnostic ignored \"-Wunused-parameter\"\n\n")
        for name, p in host_funcs:
            f.write(f"__attribute__((weak)) {p.replace(' __attribute__((noreturn))', '')}\n{{\n\tmissing(\"{name}\");\n}}\n\n")

    md = ["# Kernel <-> host contract (generated)", "",
          "Generated by `tools/hostabi/gen.py` from the pinned `os.h` and the "
          "built kernel. Decision: `docs/decisions/0004-host-boundary-at-os-h.md`. "
          "Header: `host/include/linoxs/hostabi.h`.", "",
          f"## Downcalls: os.h functions ({len(doc_down)})", "",
          "| Function | Lives in | Defined in (pinned tree) | ABI issue |",
          "|---|---|---|---|"]
    for name, place, where, issues, proto in doc_down:
        w = ", ".join(x.replace("arch/um/", "") for x in where.split())
        md.append(f"| `{name}` | {place} | {w} | {issues} |")
    md += ["", f"## Upcalls: kernel symbols the host layer uses ({len(doc_up)})", "",
           "Group `m2`: in the upcall table. `backend`: only the userspace "
           "backend uses it (M3). `libc`: the host uses macOS libc instead.", "",
           "| Symbol | Kind | Group | Prototype |", "|---|---|---|---|"]
    for sym, kind, group, proto in doc_up:
        md.append(f"| `{sym}` | {kind} | {group} | `{proto}` |")
    with open(os.path.join(root, "docs", "hostabi.md"), "w") as f:
        f.write("\n".join(md) + "\n")

    print(f"downcalls: {len(down)}  upcalls: {len(up)}  -> {os.path.relpath(hpath, root)}, docs/hostabi.md")


if __name__ == "__main__":
    sys.exit(main())
