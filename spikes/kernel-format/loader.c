// SPDX-License-Identifier: GPL-2.0
/*
 * The Mach-O side of spike 2.1, option (a): load a static-pie aarch64 ELF
 * into this process, relocate it, make its text executable, and call its
 * entry point with a table of host functions.
 *
 * Questions this answers on macOS 26 / Apple Silicon:
 *  - can a normally signed (ad-hoc, no hardened runtime) process write code
 *    into anonymous memory, mprotect it to R+X and run it, without MAP_JIT?
 *  - do calls cross the Apple/Linux ABI boundary cleanly both ways?
 *  - can a host signal handler call guest code, and can that guest code
 *    longjmp out of the handler?
 *
 * Usage: loader guest.elf
 */
#include "hostcall.h"

#include <errno.h>
#include <fcntl.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/ucontext.h>
#include <unistd.h>

/* ---- minimal ELF64 definitions (macOS has no <elf.h>) ---- */
typedef struct {
	unsigned char e_ident[16];
	uint16_t e_type, e_machine;
	uint32_t e_version;
	uint64_t e_entry, e_phoff, e_shoff;
	uint32_t e_flags;
	uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;
typedef struct {
	uint32_t p_type, p_flags;
	uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} Elf64_Phdr;
typedef struct { int64_t d_tag; uint64_t d_val; } Elf64_Dyn;
typedef struct { uint64_t r_offset, r_info; int64_t r_addend; } Elf64_Rela;
enum { PT_LOAD = 1, PT_DYNAMIC = 2, PF_X = 1, PF_W = 2, PF_R = 4,
       ET_DYN = 3, EM_AARCH64 = 183, DT_NULL = 0, DT_RELA = 7, DT_RELASZ = 8,
       DT_RELR = 36, R_AARCH64_RELATIVE = 1027 };

static void die(const char *what)
{
	fprintf(stderr, "loader: %s (errno %d: %s)\n", what, errno, strerror(errno));
	exit(2);
}

/* ---- host calls ---- */
static guest_sig_handler guest_handler;

static long hc_write(int fd, const void *buf, unsigned long len)
{
	ssize_t r = write(fd, buf, len);
	return r < 0 ? -errno : r;
}

static void *hc_map_anon(unsigned long len, int prot)
{
	int p = (prot & 1 ? PROT_READ : 0) | (prot & 2 ? PROT_WRITE : 0) |
		(prot & 4 ? PROT_EXEC : 0);
	void *m = mmap(NULL, len, p ? p : PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	return m == MAP_FAILED ? NULL : m;
}

static long hc_now_ns(void)
{
	return (long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static int hc_set_timer_ns(long period_ns)
{
	struct itimerval it = { 0 };
	it.it_interval.tv_sec = period_ns / 1000000000L;
	it.it_interval.tv_usec = (period_ns % 1000000000L) / 1000;
	it.it_value = it.it_interval;
	return setitimer(ITIMER_REAL, &it, NULL) ? -errno : 0;
}

static void host_signal(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;
	struct host_sigctx c = { .sig = sig };
	c.pc = uc->uc_mcontext->__ss.__pc;
	c.sp = uc->uc_mcontext->__ss.__sp;
	if (sig == SIGSEGV || sig == SIGBUS)
		c.fault_addr = (unsigned long)si->si_addr;
	if (guest_handler)
		guest_handler(&c); /* may longjmp out: UML does */
	uc->uc_mcontext->__ss.__pc = c.pc; /* or return to a fixup */
}

static void hc_set_sig_handler(guest_sig_handler h)
{
	static char altstack[64 * 1024];
	stack_t ss = { .ss_sp = altstack, .ss_size = sizeof(altstack) };
	if (sigaltstack(&ss, NULL))
		die("sigaltstack");
	guest_handler = h;
	struct sigaction sa = { 0 };
	sa.sa_sigaction = host_signal;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigemptyset(&sa.sa_mask);
	sigaddset(&sa.sa_mask, SIGALRM);
	for (int s = 0, sigs[] = { SIGALRM, SIGSEGV, SIGBUS }; s < 3; s++)
		if (sigaction(sigs[s], &sa, NULL))
			die("sigaction");
}

static void hc_unblock_signals(void)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGALRM);
	sigaddset(&set, SIGSEGV);
	sigaddset(&set, SIGBUS);
	sigprocmask(SIG_UNBLOCK, &set, NULL);
}

struct thread_arg { long (*fn)(void *); void *arg; long ret; };
static void *thread_tramp(void *p)
{
	struct thread_arg *t = p;
	t->ret = t->fn(t->arg);
	return NULL;
}
static long hc_run_on_thread(long (*fn)(void *), void *arg)
{
	pthread_t th;
	struct thread_arg t = { fn, arg, -1 };
	if (pthread_create(&th, NULL, thread_tramp, &t))
		return -1;
	pthread_join(th, NULL);
	return t.ret;
}

static const struct hostcalls table = {
	.version = HOSTCALL_VERSION,
	.write = hc_write,
	.map_anon = hc_map_anon,
	.now_ns = hc_now_ns,
	.set_timer_ns = hc_set_timer_ns,
	.set_sig_handler = hc_set_sig_handler,
	.unblock_signals = hc_unblock_signals,
	.run_on_thread = hc_run_on_thread,
};

/* ---- ELF loading ---- */
int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s guest.elf\n", argv[0]);
		return 2;
	}
	int fd = open(argv[1], O_RDONLY);
	struct stat st;
	if (fd < 0 || fstat(fd, &st))
		die("open guest");
	unsigned char *file = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (file == MAP_FAILED)
		die("mmap guest file");

	Elf64_Ehdr *eh = (Elf64_Ehdr *)file;
	if (memcmp(eh->e_ident, "\177ELF", 4) || eh->e_ident[4] != 2 ||
	    eh->e_type != ET_DYN || eh->e_machine != EM_AARCH64) {
		fprintf(stderr, "loader: not a 64-bit aarch64 static-pie ELF\n");
		return 2;
	}
	Elf64_Phdr *ph = (Elf64_Phdr *)(file + eh->e_phoff);
	uint64_t span = 0;
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > span)
			span = ph[i].p_vaddr + ph[i].p_memsz;
	long page = sysconf(_SC_PAGESIZE);
	span = (span + page - 1) & ~(uint64_t)(page - 1);

	unsigned char *base = mmap(NULL, span, PROT_READ | PROT_WRITE,
				   MAP_ANON | MAP_PRIVATE, -1, 0);
	if (base == MAP_FAILED)
		die("mmap image");
	for (int i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_type == PT_LOAD)
			memcpy(base + ph[i].p_vaddr, file + ph[i].p_offset, ph[i].p_filesz);

	/* relocations */
	unsigned long nrel = 0;
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_DYNAMIC)
			continue;
		uint64_t rela = 0, relasz = 0;
		for (Elf64_Dyn *d = (Elf64_Dyn *)(base + ph[i].p_vaddr); d->d_tag != DT_NULL; d++) {
			if (d->d_tag == DT_RELA) rela = d->d_val;
			if (d->d_tag == DT_RELASZ) relasz = d->d_val;
			if (d->d_tag == DT_RELR) {
				fprintf(stderr, "loader: DT_RELR not supported\n");
				return 2;
			}
		}
		for (Elf64_Rela *r = (Elf64_Rela *)(base + rela);
		     (unsigned char *)r < base + rela + relasz; r++) {
			if ((uint32_t)r->r_info != R_AARCH64_RELATIVE) {
				fprintf(stderr, "loader: unsupported relocation %u\n", (uint32_t)r->r_info);
				return 2;
			}
			*(uint64_t *)(base + r->r_offset) = (uint64_t)base + r->r_addend;
			nrel++;
		}
	}

	/* protections: W^X, text becomes R+X after it was written */
	for (int i = 0; i < eh->e_phnum; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		uint64_t lo = ph[i].p_vaddr & ~(uint64_t)(page - 1);
		uint64_t hi = (ph[i].p_vaddr + ph[i].p_memsz + page - 1) & ~(uint64_t)(page - 1);
		int prot = (ph[i].p_flags & PF_R ? PROT_READ : 0) |
			   (ph[i].p_flags & PF_W ? PROT_WRITE : 0) |
			   (ph[i].p_flags & PF_X ? PROT_EXEC : 0);
		if (mprotect(base + lo, hi - lo, prot))
			die(prot & PROT_EXEC ? "mprotect text to R+X (W^X refused?)" : "mprotect segment");
		if (prot & PROT_EXEC)
			sys_icache_invalidate(base + lo, hi - lo);
	}
	printf("loader: %s at %p, %llu KiB, %lu relocations, page %ld\n",
	       argv[1], (void *)base, (unsigned long long)span / 1024, nrel, page);
	fflush(stdout);

	if (nrel == 0) {
		fprintf(stderr, "loader: guest has no relocations; the relocation test would prove nothing\n");
		return 2;
	}
	guest_entry entry = (guest_entry)(base + eh->e_entry);
	long failures = entry(&table);
	printf("loader: guest returned %ld\n", failures);
	return failures ? 1 : 0;
}
