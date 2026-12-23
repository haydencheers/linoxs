# SPDX-License-Identifier: GPL-2.0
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

VERSION = 13  # 13: os_slept_fd; 12: os_vm_settle (P.8 spike); 2: os_vm_* (M3); 3: hostfs (M4); 4: os_fd_poll, os_host_signal_fd, os_winch_fd; 5: os_cpu_hwcap; 6: os_counter, os_counter_hz; 7: several CPUs; 8: os_evset_*, os_stream_* (published ports); 9: os_memory_give, os_memory_take; 10: os_memory_pressure_fd; 11: os_watch_*

# os.h classes from os-functions.tsv, and where each lives under decision 0004.
PLACE = {
    "host": "host (Darwin port of os-Linux)",
    "kernel": "kernel (already kernel code)",
    "smp": "omitted (the host records pending IPIs itself)",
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
     "generic_console_write: if fd is a tty, block SIGIO, turn output processing (OPOST) ON so \\n also returns the carriage, write, restore; bytes written or -errno"),
    ("os_poll_fd", "int os_poll_fd(int fd, int for_write, int timeout_ms);",
     "wait until fd is readable (for_write 0) or writable (1); timeout_ms -1 = forever; >0 ready, 0 timed out, -errno"),
    # Process and layout calls the kernel made directly to libc (exit, sbrk)
    # or derived from the host stack (get_top_address); the host loader owns
    # the answers.
    ("os_exit", "void os_exit(int code) __attribute__((noreturn));",
     "end the host process with this exit status (libc exit: flushes, runs atexit)"),
    ("os_brk_start", "unsigned long os_brk_start(void);",
     "replaces sbrk(0): first free address after the loaded kernel image, page aligned"),
    ("os_top_address", "unsigned long os_top_address(void);",
     "replaces get_top_address(envp): end of the address range reserved for the kernel (image, physmem, vmalloc)"),
    # The userspace backend (M3, decision 0002 option (a)): one HVF VM whose
    # RAM is UML's physmem file; one shadow stage-1 address space per mm_id.
    # mm_id->pid holds the address-space id, so os_kill_ptraced_process
    # destroys one and os_alarm_process kicks the running vCPU.
    ("os_vm_init", "int os_vm_init(int phys_fd, unsigned long long phys_size);",
     "create the VM (each CPU's vCPU is made on its own thread at first use), map the physmem file as guest RAM; 0 or -errno; idempotent"),
    ("os_vm_as_create", "int os_vm_as_create(void);",
     "new empty user address space; its id (>= 2) or -errno"),
    ("os_vm_map", "int os_vm_map(int id, unsigned long virt, unsigned long len, int prot, unsigned long long phys);",
     "map [virt, virt+len) to physmem offset phys with UM_PROT_* bits (0 = no access), replacing what was there; 0 or -errno"),
    ("os_vm_unmap", "int os_vm_unmap(int id, unsigned long virt, unsigned long len);",
     "remove mappings in [virt, virt+len); 0 or -errno"),
    ("os_vm_flush", "int os_vm_flush(int id, int others);",
     "after a batch of os_vm_map/os_vm_unmap: others = another CPU runs this address space now, so drop the old translations on every CPU before returning; else this CPU drops them on its next entry and the others when they next run it; 0 or -errno"),
    ("os_vm_run", "int os_vm_run(int id, struct uml_pt_regs *regs);",
     "run regs (gp, fp, TLS) at EL0 in address space id until it traps; regs and faultinfo updated; returns the Linux signal UML would have seen: 31 (SIGSYS) syscall, 11 SIGSEGV, 7 SIGBUS, 4 SIGILL, 5 SIGTRAP, 8 SIGFPE, 0 interrupted; or -errno"),
    ("os_vm_settle", "void os_vm_settle(struct uml_pt_regs *regs, int done);",
     "plan P.8 spike (LINOXS_QUEUE=1; else nothing): the guest of the thread with these regs may still run while Linux does a call it left in its queue; stop it there. done: the call has finished (its result in regs) and a signal or other work is next, so regs become the guest's real ones; 0: the thread is switched away from"),
    # hostfs (fs/hostfs/hostfs_user.c moved to the host, M4): the kernel
    # half, hostfs_kern.c, is unchanged and calls these by their own names.
    # Paths are host paths; fds and DIR streams are host ones.
    ("stat_file", "int stat_file(const char *path, struct hostfs_stat *p, int fd);",
     "hostfs: lstat(path), or fstat(fd) if fd >= 0; 0 or -errno"),
    ("access_file", "int access_file(char *path, int r, int w, int x);", "hostfs: access(2)"),
    ("open_file", "int open_file(char *path, int r, int w, int append);", "hostfs: open; host fd or -errno"),
    ("open_dir", "void *open_dir(char *path, int *err_out);", "hostfs: opendir; NULL and *err_out = Linux errno (positive) on failure"),
    ("seek_dir", "void seek_dir(void *stream, unsigned long long pos);", "hostfs: seek to a cookie read_dir returned (0 = start)"),
    ("read_dir", "char *read_dir(void *stream, unsigned long long *pos_out, unsigned long long *ino_out, int *len_out, unsigned int *type_out);",
     "hostfs: next entry's name (host memory, valid until the next call), its inode and DT_ type, and the cookie of the position after it; NULL at the end"),
    ("close_file", "void close_file(void *stream);", "hostfs: close(*(int *)stream)"),
    ("replace_file", "int replace_file(int oldfd, int fd);", "hostfs: dup2"),
    ("close_dir", "void close_dir(void *stream);", "hostfs: closedir"),
    ("read_file", "int read_file(int fd, unsigned long long *offset, char *buf, int len);", "hostfs: pread, advancing *offset"),
    ("write_file", "int write_file(int fd, unsigned long long *offset, const char *buf, int len);", "hostfs: pwrite, advancing *offset"),
    ("lseek_file", "int lseek_file(int fd, long long offset, int whence);", "hostfs: lseek; 0 or -errno"),
    ("fsync_file", "int fsync_file(int fd, int datasync);", "hostfs: fsync"),
    ("file_create", "int file_create(char *name, int mode);", "hostfs: open O_CREAT|O_RDWR"),
    ("set_attr", "int set_attr(const char *file, struct hostfs_iattr *attrs, int fd);", "hostfs: chmod/chown/truncate/utimes per ia_valid (Linux ATTR_* bits)"),
    ("make_symlink", "int make_symlink(const char *from, const char *to);", "hostfs: symlink(to, from)"),
    ("unlink_file", "int unlink_file(const char *file);", "hostfs: unlink"),
    ("do_mkdir", "int do_mkdir(const char *file, int mode);", "hostfs: mkdir"),
    ("hostfs_do_rmdir", "int hostfs_do_rmdir(const char *file);", "hostfs: rmdir"),
    ("do_mknod", "int do_mknod(const char *file, int mode, unsigned int major, unsigned int minor);", "hostfs: mknod"),
    ("link_file", "int link_file(const char *to, const char *from);", "hostfs: link"),
    ("hostfs_do_readlink", "int hostfs_do_readlink(char *file, char *buf, int size);", "hostfs: readlink, NUL-terminated if it fits"),
    ("rename_file", "int rename_file(char *from, char *to);", "hostfs: rename"),
    ("rename2_file", "int rename2_file(char *from, char *to, unsigned int flags);", "hostfs: renameat2 flags (RENAME_NOREPLACE, RENAME_EXCHANGE) via renamex_np"),
    ("do_statfs", "int do_statfs(char *root, long *bsize_out, long long *blocks_out, long long *bfree_out, long long *bavail_out, long long *files_out, long long *ffree_out, void *fsid_out, int fsid_size, long *namelen_out);",
     "hostfs: statfs"),
    # `linoxs run` stdio and signals (M4, kernel os-linoxs/hostfd.c)
    ("os_fd_poll", "int os_fd_poll(int fd, int events);",
     "poll(2) one fd without waiting; returned POLL* bits (the same values on both) or -errno"),
    ("os_host_signal_fd", "int os_host_signal_fd(void);",
     "read end of a pipe on which the host writes one byte, a Linux signal number, for each SIGINT/SIGTERM/SIGHUP/SIGQUIT it receives; -errno if none"),
    ("os_winch_fd", "int os_winch_fd(void);",
     "read end (non-blocking) of a pipe that gets a byte at each host SIGWINCH, for register_winch_irq; -errno if none"),
    ("os_cpu_hwcap", "unsigned long os_cpu_hwcap(void);",
     "Linux AT_HWCAP bits for what EL0 in the VM can execute, from the vCPU's ID registers (the kernel masks them with its allowlist)"),
    # The clock programs read without a system call (the vDSO)
    ("os_counter", "unsigned long long os_counter(void);",
     "the value CNTVCT_EL0 has at EL0 in the VM: mach_absolute_time, which stops while the machine sleeps"),
    ("os_counter_hz", "unsigned long long os_counter_hz(void);",
     "its frequency"),
    # Several CPUs (decision 0009)
    ("os_cpu_tsd_offset", "unsigned long os_cpu_tsd_offset(void);",
     "offset from TPIDRRO_EL0 (low 3 bits cleared) of the word holding the address of the calling thread's struct linoxs_cpu"),
    ("os_cpu_park", "void os_cpu_park(void) __attribute__((noreturn));",
     "stop this CPU's thread for good (machine stop)"),
    ("os_icache_sync", "void os_icache_sync(void *addr, unsigned long len);",
     "make code written at addr visible to instruction fetch on every CPU"),
    # Published TCP ports (kernel os-linoxs/hostport.c): many host sockets
    # behind one interrupt, which the kernel's own IRQ table has no room for
    ("os_evset_new", "int os_evset_new(void);",
     "a set of fds to watch, itself an fd that is readable while events wait; or -errno"),
    ("os_evset_add", "int os_evset_add(int set, int fd, void *data, int for_write);",
     "for_write 0: report under data (a multiple of 4) each time fd gets more to read or its end; 1: report once, when it is writable; 0 or -errno"),
    ("os_evset_del", "void os_evset_del(int set, int fd);",
     "stop watching fd"),
    ("os_evset_next", "int os_evset_next(int set, unsigned long *data, int n);",
     "take up to n waiting events without waiting: the address given to os_evset_add, plus 1 if it is writable, plus 2 if the end of its data has come; the number taken or -errno"),
    ("os_stream_accept", "int os_stream_accept(int fd);",
     "accept a connection on a listening socket: a non-blocking fd, no SIGPIPE, no Nagle delay; or -errno"),
    ("os_stream_writev", "long os_stream_writev(int fd, const struct linoxs_iov *iov, int n);",
     "writev; bytes written (maybe fewer) or -errno"),
    ("os_stream_abort", "void os_stream_abort(int fd);",
     "close a connection with a reset, so that the peer sees an error and not an end"),
    # Free memory back to macOS (kernel os-linoxs/giveback.c)
    ("os_memory_give", "int os_memory_give(void *addr, unsigned long len);",
     "macOS may take these pages of physmem, which then read as zero or as before; they no longer count as ours; 0 or -errno"),
    ("os_memory_take", "void os_memory_take(void *addr, unsigned long len);",
     "before pages given away are used again"),
    ("os_memory_pressure_fd", "int os_memory_pressure_fd(void);",
     "read end (non-blocking) of a pipe that gets a byte when macOS is short of memory, or at SIGUSR1; -errno if none"),
    ("os_slept_fd", "int os_slept_fd(void);",
     "a pipe that has a byte when the Mac has slept (time.c)"),
    # Changes to shared files (kernel fs/hostfs/hostfs_watch.c)
    ("os_watch_fd", "int os_watch_fd(void);",
     "a datagram socket (non-blocking) that gets a struct linoxs_file_event and the path, relative to the folder and with its NUL, for each change; or -errno"),
    ("os_watch_start", "int os_watch_start(const char *path, unsigned int id);",
     "report under id what others than this process change in the folder path; 0 or -errno"),
    ("os_watch_stop", "void os_watch_stop(unsigned int id);", "no more of that"),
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
        doc_down.append((name, "host (addition, decision 0004 addendum)", "-", "", proto + " /* " + what + " */"))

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

    hdr = f"""/* SPDX-License-Identifier: GPL-2.0 */
/*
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
struct hostfs_stat;
struct hostfs_iattr;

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

/*
 * One per CPU (a host thread), in host memory; a pthread key of the thread
 * holds its address, so both sides find it without a call (decision 0009).
 * Only the CPU's own thread and its signal handlers use it.
 */
struct linoxs_cpu {{
	int cpu;			/* the kernel's CPU number */
	int irqs_on;			/* UML's signals_enabled */
	unsigned int irqs_pending;	/* came while off; replayed by unblock_signals */
	int pad;
	unsigned long pcpu_offset;	/* the kernel's: __my_cpu_offset */
}};

/* What a change on the Mac did (os_watch_fd). Several can be merged. */
#define LINOXS_FILE_CREATED	1
#define LINOXS_FILE_REMOVED	2
#define LINOXS_FILE_MOVED	4	/* here or away: look */
#define LINOXS_FILE_MODIFIED	8
#define LINOXS_FILE_ATTRIB	16
#define LINOXS_FILE_IS_DIR	32
#define LINOXS_FILE_MISSED	64	/* changes below path were lost */
struct linoxs_file_event {{
	unsigned int id;
	unsigned int what;
}};

/* Both systems' struct iovec. */
struct linoxs_iov {{
	const void *base;
	unsigned long len;
}};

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

/* The kernel image exports this as the ELF entry symbol linoxs_kernel_entry:
 * the host passes its table and receives the
 * kernel's. Returns 0 on success. */
typedef int (*linoxs_kernel_entry_fn)(const struct linoxs_downcalls *down,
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
        attr = " __attribute__((noreturn))" if name in ("os_dump_core", "os_exit", "os_cpu_park") else ""
        host_funcs.append((name, f"{ret} {name}({args}){attr}"))
    gdir = os.path.join(root, "host", "os-darwin", "gen")
    os.makedirs(gdir, exist_ok=True)
    banner = "/* GENERATED by tools/hostabi/gen.py -- do not edit by hand. */\n"
    hbanner = "/* SPDX-License-Identifier: GPL-2.0 */\n" + banner	# host files
    with open(os.path.join(root, "host", "include", "linoxs", "os_host.h"), "w") as f:
        f.write(hbanner + "/* Prototypes of every downcall the host implements (os.h\n"
                " * signatures with libc typedefs spelled out; os_info/os_warn take a\n"
                " * finished string). Implementations live in host/os-darwin/. */\n"
                "#ifndef LINOXS_OS_HOST_H\n#define LINOXS_OS_HOST_H\n\n"
                "#include <linoxs/um_types.h>\n\n"
                "struct os_helper_thread;\n"
                "struct linoxs_upcalls;\n"
                "struct linoxs_iov;\n\n"
                "/* Darwin errno -> Linux errno. Every downcall that returns -errno\n"
                " * returns -linoxs_errno(errno): the kernel compares against Linux\n"
                " * values (host/os-darwin/gen/errno_map.c, tools/hostabi/gen_errno.py). */\n"
                "int linoxs_errno(int darwin_errno);\n\n"
                "/* The kernel's upcall table, set once the kernel has started\n"
                " * (host/os-darwin/upcalls.c). Tests may point it at a mock. */\n"
                "extern const struct linoxs_upcalls *linoxs_up;\n\n")
        for name, p in host_funcs:
            f.write(p + ";\n")
        f.write("\n#endif\n")
    with open(os.path.join(gdir, "table.c"), "w") as f:
        f.write(hbanner + "#include <linoxs/hostabi.h>\n#include <linoxs/os_host.h>\n\n"
                "const struct linoxs_downcalls linoxs_downcalls = {\n"
                "\t.version = LINOXS_HOSTABI_VERSION,\n")
        for name, _ in host_funcs:
            f.write(f"\t.{name} = {name},\n")
        f.write("};\n")
    with open(os.path.join(gdir, "stubs.c"), "w") as f:
        f.write(hbanner + "/* Weak definitions of every downcall. A real implementation in\n"
                " * host/os-darwin/ overrides its stub at link time (objects are linked\n"
                " * directly, not from an archive). Calling a stub aborts with its name, so\n"
                " * a boot shows exactly which host function is still missing. */\n"
                "#include <linoxs/os_host.h>\n#include <stdio.h>\n#include <stdlib.h>\n\n"
                "__attribute__((noreturn)) static void missing(const char *name)\n{\n"
                "\tfprintf(stderr, \"linoxs: host function %s is not implemented\\n\", name);\n"
                "\tabort();\n}\n\n"
                "#pragma clang diagnostic ignored \"-Wunused-parameter\"\n\n")
        for name, p in host_funcs:
            f.write(f"__attribute__((weak)) {p}\n{{\n\tmissing(\"{name}\");\n}}\n\n")

    # ---- kernel side: wrappers for every downcall, headers ----
    kdir = os.path.join(root, "kernel", "overlay", "arch", "um")
    kinc = os.path.join(kdir, "include", "shared", "linoxs")
    kos = os.path.join(kdir, "os-linoxs")
    os.makedirs(kinc, exist_ok=True)
    os.makedirs(kos, exist_ok=True)
    with open(os.path.join(kinc, "hostabi.h"), "w") as f:
        f.write(hdr)
    kbanner = "/* SPDX-License-Identifier: GPL-2.0 */\n" + banner
    with open(os.path.join(kinc, "os_linoxs.h"), "w") as f:
        f.write(kbanner + "/* Downcalls beyond os.h (linoxs decision 0004 addendum), for kernel\n"
                " * code. os.h itself declares the rest. */\n"
                "#ifndef __LINOXS_OS_LINOXS_H\n#define __LINOXS_OS_LINOXS_H\n\n"
                "#include <linoxs/hostabi.h>\n\n")
        for name, proto, what in EXTRA:
            f.write(f"/* {what} */\n{plain(proto)}\n")
        f.write("\n#endif\n")

    def arg_names(args):
        args = args.strip()
        if args in ("", "void"):
            return []
        out, depth, cur = [], 0, ""
        for ch in args:  # split on top-level commas only
            if ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
            if ch == "," and depth == 0:
                out.append(cur)
                cur = ""
            else:
                cur += ch
        out.append(cur)
        names = []
        for a in out:
            m = re.search(r"\(\s*\*\s*(\w+)\s*\)", a)
            names.append(m.group(1) if m else re.findall(r"\w+", a)[-1])
        return names

    wrappers = []
    for name, cls, where, issues, proto in funcs:
        if cls != "host" or name in REPLACED:
            continue
        p = re.sub(r"\s*__attribute__\s*\(\(.*?\)\)\s*", " ", proto).replace("extern ", "").strip().rstrip(";").strip()
        m = re.match(r"(.*?)(\b\w+)\s*\((.*)\)\s*$", p)
        ret, args = m.group(1).strip(), m.group(3)
        call = f"linoxs_down->{name}({', '.join(arg_names(args))})"
        if "noreturn" in proto:
            body = f"\t{call};\n\t__builtin_unreachable();"
        elif ret == "void":
            body = f"\t{call};"
        else:
            body = f"\treturn {call};"
        wrappers.append(f"{p}\n{{\n{body}\n}}\n")
    for name, proto, what in EXTRA:
        p = plain(proto)
        p2 = re.sub(r"\s*__attribute__\s*\(\(.*?\)\)\s*", " ", p).strip().rstrip(";").strip()
        m = re.match(r"(.*?)(\b\w+)\s*\((.*)\)\s*$", p2)
        ret, args = m.group(1).strip(), m.group(3)
        call = f"linoxs_down->{name}({', '.join(arg_names(args))})"
        body = (f"\t{call};\n\t__builtin_unreachable();" if "noreturn" in proto else
                f"\t{call};" if ret == "void" else f"\treturn {call};")
        wrappers.append(f"{p2}\n{{\n{body}\n}}\n")

    with open(os.path.join(kos, "gen_downcalls.c"), "w") as f:
        f.write("// SPDX-License-Identifier: GPL-2.0\n" + banner +
                "/* Kernel side of every downcall: each os.h function the host\n"
                " * implements forwards to the host's table. os_info/os_warn are\n"
                " * variadic, so they format here and pass the host a string. */\n"
                "#include <linux/kernel.h>\n#include <linux/stdarg.h>\n"
                "#include <os.h>\n#include <linoxs/os_linoxs.h>\n\n"
                "const struct linoxs_downcalls *linoxs_down;\n\n")
        f.write("\n".join(wrappers))
        for name in ("os_info", "os_warn"):
            f.write(f"\nvoid {name}(const char *fmt, ...)\n{{\n\tchar buf[1024];\n\tva_list ap;\n\n"
                    f"\tva_start(ap, fmt);\n\tvscnprintf(buf, sizeof(buf), fmt, ap);\n\tva_end(ap);\n"
                    f"\tlinoxs_down->{name}_str(buf);\n}}\n")

    # The kernel's upcall table. Declarations come from upcalls.tsv (the
    # kernel's own prototypes); members are cast to the table's types, which
    # spell some arguments differently (jmp_buf * as void *).
    decls, inits = [], []
    for sym, kind, group, proto in ups:
        if group != "m2" or proto.startswith("("):
            continue
        if sym == "_printk":
            inits.append("\t.printk_str = linoxs_printk_str,")
            continue
        if sym == "panic":
            inits.append("\t.panic_str = linoxs_panic_str,")
            continue
        if kind == "data":
            decls.append(proto if proto.startswith("extern") else "extern " + proto)
            inits.append(f"\t.{sym} = &{sym},")
            continue
        if sym not in ("kernel_setjmp", "kernel_longjmp", "kfree", "vfree", "vmalloc_noprof"):
            decls.append(re.sub(r"\s*__(acquires|releases)\(.*?\)\)", "", proto))
        inits.append(f"\t.{sym} = (__typeof__(((struct linoxs_upcalls *)0)->{sym})){sym},")
    with open(os.path.join(kos, "gen_upcalls.c"), "w") as f:
        f.write("// SPDX-License-Identifier: GPL-2.0\n" + banner +
                "/* The kernel's upcall table, handed to the host by\n"
                " * linoxs_kernel_entry (entry.c). */\n"
                "#include <linux/slab.h>\n#include <linux/vmalloc.h>\n"
                "#include <longjmp.h>\n#include <linoxs/hostabi.h>\n\n"
                "struct siginfo;\nstruct uml_pt_regs;\nstruct mm_id;\n\n"
                "void linoxs_printk_str(const char *msg);\n"
                "void linoxs_panic_str(const char *msg) __attribute__((noreturn));\n\n")
        f.write("\n".join(decls) + "\n\n")
        f.write("const struct linoxs_upcalls linoxs_upcalls = {\n"
                "\t.version = LINOXS_HOSTABI_VERSION,\n" + "\n".join(inits) + "\n};\n")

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
