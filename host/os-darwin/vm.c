// SPDX-License-Identifier: GPL-2.0
/*
 * The userspace backend: Linux processes run at EL0 in one kernel-less
 * Hypervisor.framework VM (topology A), one vCPU per Linux CPU (decision
 * 0009), one shadow stage-1 address space per UML mm (decision 0002, option
 * (a)). Replaces the seccomp/ptrace
 * stub processes of arch/um/os-Linux/skas.
 *
 * Guest physical memory is UML's physmem file itself: the host maps the
 * whole file once more and hands that mapping to hv_vm_map at PHYS_IPA, so a
 * page's guest address is PHYS_IPA + its physmem offset and the kernel's
 * writes are the guest's memory (spikes/m3-probes: shm-backed memory works
 * in the guest and stays coherent with the other mappings).
 *
 * A second, small region ("meta") holds what only the backend uses: stage-1
 * table pages, and the EL1 shim with its vectors, TLB mailbox and register
 * frame (shim.S). The shim is mapped through TTBR1 only, so it is in every
 * address space and in no user table. Each vCPU has its own view of it at its
 * own address: the code pages are shared, mailbox and frame are private.
 *
 * Every entry to EL0 goes through the shim's resume_framed: the host fills
 * the frame with the complete EL0 state (general, FP/SIMD, TLS), queues TLB
 * invalidations in the mailbox, and starts the vCPU at EL1 there. Every
 * exception from EL0 comes back with the frame filled in by the shim. The
 * other way out is hv_vcpus_exit (an interrupt for the kernel: signal.c
 * calls linoxs_vm_kick); then EL0's state is read from the vCPU itself.
 */
#include <Hypervisor/Hypervisor.h>
#include <libkern/OSCacheControl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <os/lock.h>
#include <sys/mman.h>

#include "internal.h"
#include "s1pt.h"
#include "shim_abi.h"

#define PAGE4K		4096ULL
#define META_IPA	0x10000000ULL		/* 256 MiB */
/* Each process takes some 30 KiB of tables, so this limits how many can live
 * at once. Address space only: pages take memory when first used. */
#define META_SIZE	(2ULL << 30)
#define PHYS_IPA	(1ULL << 32)		/* 4 GiB */
#define SHIM_VA(cpu)	(0xffffffffffe00000ULL + (uint64_t)(cpu) * 0x10000)	/* TTBR1, EL1 only */
#define MAX_AS		65535			/* 16-bit ASIDs, 0 unused */
#define IPA_BITS	40

/* UM_PROT_* (arch/um/include/shared/os.h) */
#define UM_PROT_READ	1
#define UM_PROT_WRITE	2
#define UM_PROT_EXEC	4

/* Linux signal numbers os_vm_run returns, as UML's userspace() sees them */
#define VM_INTR		0
#define VM_SIGILL	4
#define VM_SIGTRAP	5
#define VM_SIGBUS	7
#define VM_SIGFPE	8
#define VM_SIGSEGV	11
#define VM_SIGSYS	31

extern const uint8_t shim_blob[], shim_blob_end[];
extern const uint64_t shim_off_mailbox, shim_off_vectors_framed,
	shim_off_resume, shim_off_flush, shim_off_flushed;

struct as {
	int in_use;
	uint16_t asid;
	s1pt pt;
	/*
	 * CPUs whose TLB can be trusted for this ASID: they have seen (or
	 * have queued) every invalidation since they were added. A CPU that
	 * is not in the set drops the whole ASID before it runs this address
	 * space (os_vm_run), which also makes reusing an ASID safe.
	 */
	_Atomic uint64_t cpus;
	int next_free;
	_Atomic uint64_t gen;	/* P.8 spike: counts map and unmap */
};

/* One per Linux CPU; used by that CPU's thread only, except where noted. */
struct vcpu {
	int created;
	hv_vcpu_t vcpu;
	hv_vcpu_exit_t *exit;
	volatile int running;	/* running EL0 code (signal handlers look) */
	volatile int kicked;	/* an interrupt came since the last return */

	uint64_t shim_va;
	uint64_t *mailbox;
	uint8_t *frame;
	uint64_t frame_va;

	/* Read by a CPU destroying an address space: */
	_Atomic int in_guest;	/* inside hv_vcpu_run, for whatever reason */
	_Atomic int ttbr_id;	/* address space in TTBR0, -1 = none */
	_Atomic int ttbr_dead;	/* it was destroyed: replace before entry */

	/* TLB invalidations to apply on the next entry */
	uint64_t tlbq[TLBQ_MAX][2];
	int ntlb;
	int tlb_all;

	int unknown;		/* HV_EXIT_REASON_UNKNOWN in a row */
} __attribute__((aligned(128)));

static struct vcpu vcpus[LINOXS_MAX_CPUS];

/* Plan P.8 spike (end of file) */
static int queue_mode;
static int runners_busy(int cpu);
static void q_counts(void);
struct runner;
static void runner_start(int cpu);
static int queue_run(struct vcpu *c, int id, struct uml_pt_regs *regs);
static void queue_flush(struct vcpu *c);
static void queue_mappings_changed(void);

static struct {
	int inited;

	os_unfair_lock lock;	/* bump, free_pages, as free list, shim_pt */
	uint8_t *meta;		/* host view of the meta region */
	uint64_t bump;
	uint64_t *free_pages;
	uint64_t nfree, cap;

	uint8_t *phys;		/* host view of physmem (guest RAM) */
	uint64_t phys_size;

	s1pt shim_pt;
	uint64_t shim_pa;	/* the shared code pages */
	uint64_t empty_root;	/* a table with nothing in it */

	struct as *as;		/* id - 2 indexes this; never moves */
	int nas, free_as;
} vm = { .lock = OS_UNFAIR_LOCK_INIT, .free_as = -1 };

/* With interrupts off: a handler on this thread may want the lock too. */
static int vm_lock(void)
{
	int irqs = um_get_signals();

	block_signals();
	os_unfair_lock_lock(&vm.lock);
	return irqs;
}

static void vm_unlock(int irqs)
{
	os_unfair_lock_unlock(&vm.lock);
	if (irqs)
		unblock_signals();
}

static void vm_die(const char *what, long v)
{
	char msg[160];

	snprintf(msg, sizeof(msg), "linoxs vm: %s (%ld)", what, v);
	dprintf(2, "%s\n", msg);	/* the kernel's console can be silent */
	linoxs_up->panic_str(msg);
}

#define HV(x) do {							\
		hv_return_t r_ = (x);					\
		if (r_ != HV_SUCCESS)					\
			vm_die(#x, (long)r_);				\
	} while (0)

/* ---- meta region: 4 KiB pages for tables and the shim ---- */

static void *meta_ptr(void *ctx, uint64_t pa)
{
	(void)ctx;
	if (pa < META_IPA || pa - META_IPA >= META_SIZE)
		vm_die("table address outside the meta region", (long)pa);
	return vm.meta + (pa - META_IPA);
}

static uint64_t meta_alloc(void *ctx)
{
	uint64_t pa = 0;
	int irqs = vm_lock();

	(void)ctx;
	if (vm.nfree)
		pa = vm.free_pages[--vm.nfree];
	else if (vm.bump + PAGE4K <= META_SIZE)
		pa = META_IPA + (vm.bump += PAGE4K) - PAGE4K;
	vm_unlock(irqs);
	if (!pa)
		return 0;
	memset(meta_ptr(NULL, pa), 0, PAGE4K);
	return pa;
}

static void meta_free(void *ctx, uint64_t pa)
{
	int irqs = vm_lock();

	(void)ctx;
	if (vm.nfree == vm.cap) {
		vm.cap = vm.cap ? vm.cap * 2 : 1024;
		vm.free_pages = realloc(vm.free_pages,
					vm.cap * sizeof(*vm.free_pages));
	}
	vm.free_pages[vm.nfree++] = pa;
	vm_unlock(irqs);
}

/*
 * A page whose address agrees with va in bits 12 and 13. The host writes the
 * mailbox and the frame through its 16 KiB pages and the guest reads them
 * through 4 KiB ones; the first-level cache is indexed with those bits, so
 * if they differ every line has to move on every entry.
 */
/* (After 8 tries it takes what it gets: slower, not wrong.) */
static uint64_t meta_alloc_like(uint64_t va)
{
	uint64_t pa, rest[8];
	int n = 0;

	while ((pa = meta_alloc(NULL)) && ((pa ^ va) & 0x3000) && n < 8)
		rest[n++] = pa;
	while (n)
		meta_free(NULL, rest[--n]);
	return pa;
}

static const s1pt_mem meta_ops = { NULL, meta_ptr, meta_alloc, meta_free };

/* ---- vCPU setup (as in the M1 spike, IPS widened to 40 bits) ---- */

static uint64_t sysreg(const struct vcpu *c, hv_sys_reg_t r)
{
	uint64_t v;

	HV(hv_vcpu_get_sys_reg(c->vcpu, r, &v));
	return v;
}

static void set_sysreg(const struct vcpu *c, hv_sys_reg_t r, uint64_t v)
{
	HV(hv_vcpu_set_sys_reg(c->vcpu, r, v));
}

static void shim_install(void)
{
	size_t len = (size_t)(shim_blob_end - shim_blob);

	if (len != SHIM_PAGES * PAGE4K)
		vm_die("shim blob size", (long)len);
	if (s1pt_init(&vm.shim_pt, &meta_ops, 48))
		vm_die("shim mapping failed", 0);
	/* contiguous: the allocator is a fresh bump allocator here */
	vm.shim_pa = meta_alloc(NULL);
	for (int i = 1; i < SHIM_CODE_PAGES; i++)
		if (meta_alloc(NULL) != vm.shim_pa + i * PAGE4K)
			vm_die("shim pages not contiguous", i);
	memcpy(meta_ptr(NULL, vm.shim_pa), shim_blob, SHIM_CODE_PAGES * PAGE4K);
	sys_icache_invalidate(meta_ptr(NULL, vm.shim_pa),
			      SHIM_CODE_PAGES * PAGE4K);
	vm.empty_root = meta_alloc(NULL);
}

/* This CPU's view of the shim. Different addresses per vCPU: two vCPUs may
 * take turns on one core, whose TLB does not tell them apart. */
static void shim_map_cpu(struct vcpu *c, int cpu)
{
	static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
	const uint64_t code = SHIM_CODE_PAGES * PAGE4K;
	uint64_t mbox, stack;
	int err;

	c->shim_va = SHIM_VA(cpu);
	mbox = meta_alloc_like(c->shim_va + code);
	stack = meta_alloc_like(c->shim_va + code + PAGE4K);
	os_unfair_lock_lock(&lock);	/* interrupts are off: cpu_vcpu */
	err = !mbox || !stack ||
	      s1pt_map(&vm.shim_pt, c->shim_va, vm.shim_pa, code, S1_KERN_RX) ||
	      s1pt_map(&vm.shim_pt, c->shim_va + code, mbox, PAGE4K, S1_KERN_RW) ||
	      s1pt_map(&vm.shim_pt, c->shim_va + code + PAGE4K, stack, PAGE4K,
		       S1_KERN_RW);
	os_unfair_lock_unlock(&lock);
	if (err)
		vm_die("shim mapping failed", cpu);
	if (shim_off_mailbox != code)
		vm_die("shim mailbox offset", (long)shim_off_mailbox);
	c->mailbox = meta_ptr(NULL, mbox);
	c->frame_va = c->shim_va + SHIM_PAGES * PAGE4K - FRAME_SIZE;
	c->frame = (uint8_t *)meta_ptr(NULL, stack) + PAGE4K - FRAME_SIZE;
}

static void vcpu_setup_el1(struct vcpu *c)
{
	uint64_t mmfr0 = sysreg(c, HV_SYS_REG_ID_AA64MMFR0_EL1);
	unsigned asidbits = (mmfr0 >> 4) & 0xf, tgran4 = (mmfr0 >> 28) & 0xf;

	if (tgran4 != 0 && tgran4 != 1)
		vm_die("no 4 KiB stage-1 granule", (long)mmfr0);
	if (asidbits != 2)
		vm_die("no 16-bit ASIDs", (long)mmfr0);

	uint64_t mair = 0xffULL << (8 * S1_MAIR_NORMAL) |
			0x00ULL << (8 * S1_MAIR_DEVICE);
	uint64_t tcr = 16ULL << 0		/* T0SZ: 48-bit user VA */
		     | 1ULL << 8 | 1ULL << 10	/* IRGN0, ORGN0: WB WA */
		     | 3ULL << 12		/* SH0 inner */
		     | 0ULL << 14		/* TG0 4 KiB */
		     | 16ULL << 16		/* T1SZ: 48-bit kernel VA */
		     | 1ULL << 24 | 1ULL << 26	/* IRGN1, ORGN1 */
		     | 3ULL << 28		/* SH1 */
		     | 2ULL << 30		/* TG1 4 KiB */
		     | 2ULL << 32		/* IPS 40 bits */
		     | 1ULL << 36		/* AS: 16-bit ASIDs */
		     | 1ULL << 37;		/* TBI0, as Linux sets for EL0 */
	uint64_t sctlr = 1ULL << 0		/* M */
		       | 1ULL << 2		/* C */
		       | 1ULL << 3 | 1ULL << 4	/* SA, SA0 */
		       | 1ULL << 12		/* I */
		       | 1ULL << 14		/* DZE: dc zva at EL0 */
		       | 1ULL << 15		/* UCT: CTR_EL0 at EL0 */
		       | 1ULL << 16 | 1ULL << 18	/* nTWI, nTWE */
		       | 1ULL << 26		/* UCI: cache maintenance at EL0 */
		       | 1ULL << 11 | 1ULL << 20 | 1ULL << 22 | 1ULL << 23
		       | 1ULL << 28 | 1ULL << 29;	/* RES1 in ARMv8.0 */
	set_sysreg(c, HV_SYS_REG_MAIR_EL1, mair);
	set_sysreg(c, HV_SYS_REG_TCR_EL1, tcr);
	set_sysreg(c, HV_SYS_REG_TTBR1_EL1, vm.shim_pt.root);
	set_sysreg(c, HV_SYS_REG_CPACR_EL1, 3ULL << 20);	/* no FP/SIMD traps */
	set_sysreg(c, HV_SYS_REG_SCTLR_EL1, sctlr);
	/* EL0VCTEN: EL0 may read CNTVCT_EL0 and CNTFRQ_EL0, as Linux allows
	 * (arch_counter_set_user_access). Programs time themselves with
	 * them directly (Abseil's cycle clock, gprofng, Rust timing crates);
	 * without it they die of SIGILL. The physical counter stays EL1-only,
	 * as on Linux. */
	set_sysreg(c, HV_SYS_REG_CNTKCTL_EL1, 1ULL << 1);
	/* CNTVCT_EL0 = mach_absolute_time(): the vDSO's clock and the
	 * kernel's (os_counter) must be the same counter. */
	HV(hv_vcpu_set_vtimer_offset(c->vcpu, 0));
	set_sysreg(c, HV_SYS_REG_VBAR_EL1, c->shim_va + shim_off_vectors_framed);
	set_sysreg(c, HV_SYS_REG_SP_EL1, c->frame_va);
	*(uint64_t *)(c->frame + F_SAVE_FP) = 1;
	HV(hv_vcpu_set_vtimer_mask(c->vcpu, true));
}

/* Block the interrupt signals around calls that start framework threads:
 * they inherit this thread's mask (signal.c also forwards any signal that
 * still lands there). */
static void irqs_masked(sigset_t *old)
{
	sigset_t irqs;

	sigemptyset(&irqs);
	sigaddset(&irqs, SIGALRM);
	sigaddset(&irqs, SIGIO);
	sigaddset(&irqs, SIGWINCH);
	sigaddset(&irqs, SIGCHLD);
	sigaddset(&irqs, SIGUSR1);
	sigaddset(&irqs, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &irqs, old);
}

/* The calling CPU's vCPU, created at first use: a vCPU belongs to the
 * thread that creates it. Interrupts off, or from os_vm_run. */
static struct vcpu *cpu_vcpu(void)
{
	struct vcpu *c;

	if (linoxs_this_cpu < 0)
		vm_die("not a CPU thread", 0);
	c = &vcpus[linoxs_this_cpu];
	if (!c->created && queue_mode) {
		int irqs = um_get_signals();
		sigset_t old;

		block_signals();
		irqs_masked(&old);
		shim_map_cpu(c, linoxs_this_cpu);
		runner_start(linoxs_this_cpu);
		pthread_sigmask(SIG_SETMASK, &old, NULL);
		if (irqs)
			unblock_signals();
	}
	if (!c->created) {
		int irqs = um_get_signals();
		sigset_t old;
		hv_return_t r;

		block_signals();
		irqs_masked(&old);
		r = hv_vcpu_create(&c->vcpu, &c->exit, NULL);
		pthread_sigmask(SIG_SETMASK, &old, NULL);
		if (r != HV_SUCCESS)
			vm_die("hv_vcpu_create", (long)r);
		c->ttbr_id = -1;
		c->ttbr_dead = 1;	/* TTBR0 has no table yet */
		shim_map_cpu(c, linoxs_this_cpu);
		vcpu_setup_el1(c);
		c->created = 1;
		if (irqs)
			unblock_signals();
	}
	return c;
}

int os_vm_init(int phys_fd, unsigned long long phys_size)
{
	hv_vm_config_t cfg;
	uint32_t max_ipa = 0;
	void *meta;
	hv_return_t r;

	if (vm.inited)
		return 0;
	queue_mode = getenv("LINOXS_QUEUE") && !strcmp(getenv("LINOXS_QUEUE"), "1");
	if (queue_mode) {
		os_info_str("linoxs: system calls through a queue (plan P.8 spike)\n");
		if (getenv("LINOXS_QUEUE_COUNTS"))
			atexit(q_counts);
	}
	if (phys_size & (16384 - 1))
		return -LINUX_EINVAL;

	cfg = hv_vm_config_create();
	if (hv_vm_config_get_max_ipa_size(&max_ipa) != HV_SUCCESS ||
	    max_ipa < IPA_BITS ||
	    hv_vm_config_set_ipa_size(cfg, IPA_BITS) != HV_SUCCESS) {
		os_release(cfg);
		os_warn_str("linoxs vm: 40-bit guest physical addresses unavailable\n");
		return -LINUX_ENOSYS;
	}
	if (PHYS_IPA + phys_size > (1ULL << IPA_BITS)) {
		os_release(cfg);
		return -LINUX_ENOMEM;
	}
	sigset_t old;
	irqs_masked(&old);
	r = hv_vm_create(cfg);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	os_release(cfg);
	if (r != HV_SUCCESS) {
		char msg[128];
		snprintf(msg, sizeof(msg), "linoxs vm: hv_vm_create failed (0x%x)%s\n",
			 (unsigned)r, r == HV_DENIED ?
			 ": the binary needs the com.apple.security.hypervisor entitlement" : "");
		os_warn_str(msg);
		return -LINUX_EPERM;
	}

	HV(hv_vm_allocate(&meta, META_SIZE, HV_ALLOCATE_DEFAULT));
	vm.meta = meta;
	HV(hv_vm_map(meta, META_IPA, META_SIZE,
		     HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));

	vm.phys = mmap(NULL, phys_size, PROT_READ | PROT_WRITE, MAP_SHARED,
		       phys_fd, 0);
	if (vm.phys == MAP_FAILED)
		return NEG_ERRNO();
	vm.phys_size = phys_size;
	HV(hv_vm_map(vm.phys, PHYS_IPA, phys_size,
		     HV_MEMORY_READ | HV_MEMORY_WRITE | HV_MEMORY_EXEC));

	vm.as = mmap(NULL, MAX_AS * sizeof(*vm.as), PROT_READ | PROT_WRITE,
		     MAP_PRIVATE | MAP_ANON, -1, 0);
	if (vm.as == MAP_FAILED)
		return NEG_ERRNO();
	shim_install();
	vm.inited = 1;
	return 0;
}

/* ---- address spaces ---- */

static struct as *as_get(int id)
{
	if (id < 2 || id - 2 >= MAX_AS || !vm.as || !vm.as[id - 2].in_use)
		return NULL;
	return &vm.as[id - 2];
}

static void tlb_queue(struct vcpu *c, uint64_t op, uint64_t arg)
{
	if (c->tlb_all)
		return;
	if (queue_mode)
		queue_mappings_changed();
	if (c->ntlb == TLBQ_MAX) {
		c->tlb_all = 1;
		return;
	}
	c->tlbq[c->ntlb][0] = op;
	c->tlbq[c->ntlb][1] = arg;
	c->ntlb++;
}

static void tlb_queue_page(void *arg, uint64_t va, uint64_t desc)
{
	const struct as *as = arg;

	(void)desc;
	tlb_queue(cpu_vcpu(), 1,
		  (uint64_t)as->asid << 48 | (va >> 12 & 0xfffffffffffULL));
}

int os_vm_as_create(void)
{
	struct as *as;
	int i, irqs;

	if (!vm.inited)
		return -LINUX_EINVAL;
	irqs = vm_lock();
	i = vm.free_as;
	if (i >= 0)
		vm.free_as = vm.as[i].next_free;
	else if (vm.nas < MAX_AS)
		i = vm.nas++;
	vm_unlock(irqs);
	if (i < 0)
		return -LINUX_ENOMEM;
	as = &vm.as[i];
	as->asid = (uint16_t)(i + 1);
	atomic_store(&as->cpus, 0);
	if (s1pt_init(&as->pt, &meta_ops, 48)) {
		irqs = vm_lock();
		as->next_free = vm.free_as;
		vm.free_as = i;
		vm_unlock(irqs);
		return -LINUX_ENOMEM;
	}
	as->in_use = 1;
	return i + 2;
}

/* os_kill_ptraced_process: under linoxs, "the stub" of an mm is its
 * address space (process.c). The kernel runs no program in it any more. */
void linoxs_vm_as_destroy(int id)
{
	struct as *as = as_get(id);
	int irqs;

	if (!as)
		return;
	as->in_use = 0;

	/* A vCPU may still have these tables in TTBR0, and may walk them on
	 * its own account (speculation) whenever it is in the guest. Tell
	 * such vCPUs to load another table before they enter again. One that
	 * is inside now is in shim_flush, for a moment. */
	for (int i = 0; i < LINOXS_MAX_CPUS; i++) {
		struct vcpu *c = &vcpus[i];

		if (atomic_load(&c->ttbr_id) != id || !c->created)
			continue;
		atomic_store(&c->ttbr_dead, 1);
		while (i != linoxs_this_cpu && atomic_load(&c->in_guest) &&
		       atomic_load(&c->ttbr_id) == id)
			__builtin_arm_yield();
	}
	s1pt_destroy(&as->pt);

	irqs = vm_lock();
	as->next_free = vm.free_as;
	vm.free_as = id - 2;
	vm_unlock(irqs);
}

static uint64_t attrs_for(int prot)
{
	if (prot & UM_PROT_EXEC)
		return (prot & UM_PROT_WRITE) ? S1_USER_RWX : S1_USER_RX;
	return (prot & UM_PROT_WRITE) ? S1_USER_RW : S1_USER_RO;
}

int os_vm_map(int id, unsigned long virt, unsigned long len, int prot,
	      unsigned long long phys)
{
	struct as *as = as_get(id);

	if (!as)
		return -LINUX_EINVAL;
	if (phys + len > vm.phys_size)
		return -LINUX_EINVAL;
	/* No access at all (UML maps a not-young PTE this way so the next
	 * touch faults): leave no entry. */
	if (!(prot & (UM_PROT_READ | UM_PROT_WRITE | UM_PROT_EXEC)))
		return os_vm_unmap(id, virt, len);
	atomic_fetch_add(&as->gen, 1);
	if (s1pt_remap(&as->pt, virt, PHYS_IPA + phys, len, attrs_for(prot),
		       tlb_queue_page, as))
		return -LINUX_ENOMEM;
	return 0;
}

int os_vm_unmap(int id, unsigned long virt, unsigned long len)
{
	struct as *as = as_get(id);

	if (!as)
		return -LINUX_EINVAL;
	atomic_fetch_add(&as->gen, 1);
	s1pt_unmap(&as->pt, virt, len, tlb_queue_page, as);
	return 0;
}

/* ---- running ---- */

/* 1 while this CPU runs EL0 code: a timer tick that lands now is user time
 * (signal.c). */
int linoxs_vm_in_guest(void)
{
	return linoxs_this_cpu >= 0 && vcpus[linoxs_this_cpu].running;
}

/* From a signal handler on a CPU's thread (signal.c), or from
 * os_alarm_process: bring this CPU back to the kernel. If it is on its way
 * into the guest, os_vm_run sees `kicked`. */
/*
 * hv_vcpus_exit with no signal able to land inside it: it takes a lock, and
 * the interrupt handlers call it too (linoxs_vm_kick), so a signal there
 * ends the whole process ("recursively lock an os_unfair_lock";
 * docs/upstream-bugs.md, 21). pthread_sigmask is safe in a handler.
 */
static void vcpu_exit(struct vcpu *c)
{
	sigset_t all, old;

	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, &old);
	hv_vcpus_exit(&c->vcpu, 1);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
}

void linoxs_vm_kick(void)
{
	struct vcpu *c;

	if (linoxs_this_cpu < 0)
		return;
	c = &vcpus[linoxs_this_cpu];
	c->kicked = 1;
	if (c->running)
		vcpu_exit(c);
}

#define FR(off) (*(uint64_t *)(c->frame + (off)))

/* struct user_fpsimd_state: vregs[32] (16 bytes each), u32 fpsr, u32 fpcr */
#define FP_FPSR 512
#define FP_FPCR 516

static void frame_from_regs(struct vcpu *c, const struct uml_pt_regs *regs)
{
	const uint8_t *fp = (const uint8_t *)regs->fp;

	for (int i = 0; i < 31; i++)
		FR(F_X(i)) = regs->gp[i];
	FR(F_SP) = regs->gp[HOST_SP];
	FR(F_PC) = regs->gp[HOST_PC];
	/* EL0t, interrupts unmasked; only the condition flags are the
	 * process's to choose. */
	FR(F_PSTATE) = regs->gp[HOST_PSTATE] & 0xf0000000UL;
	FR(F_TPIDR) = regs->gp[HOST_TLS];
	memcpy(c->frame + F_Q(0), fp, 32 * 16);
	FR(F_FPSR) = *(const uint32_t *)(fp + FP_FPSR);
	FR(F_FPCR) = *(const uint32_t *)(fp + FP_FPCR);
}

static void regs_from_frame(struct vcpu *c, struct uml_pt_regs *regs)
{
	uint8_t *fp = (uint8_t *)regs->fp;

	for (int i = 0; i < 31; i++)
		regs->gp[i] = FR(F_X(i));
	regs->gp[HOST_SP] = FR(F_SP);
	regs->gp[HOST_PC] = FR(F_PC);
	regs->gp[HOST_PSTATE] = FR(F_PSTATE);
	regs->gp[HOST_TLS] = FR(F_TPIDR);
	memcpy(fp, c->frame + F_Q(0), 32 * 16);
	*(uint32_t *)(fp + FP_FPSR) = (uint32_t)FR(F_FPSR);
	*(uint32_t *)(fp + FP_FPCR) = (uint32_t)FR(F_FPCR);
}

/* After hv_vcpus_exit with the vCPU at EL0: its state is live in the vCPU. */
static void regs_from_vcpu(struct vcpu *c, struct uml_pt_regs *regs)
{
	uint8_t *fp = (uint8_t *)regs->fp;
	uint64_t v;

	for (int i = 0; i < 31; i++) {
		HV(hv_vcpu_get_reg(c->vcpu, HV_REG_X0 + i, &v));
		regs->gp[i] = v;
	}
	HV(hv_vcpu_get_reg(c->vcpu, HV_REG_PC, &v));
	regs->gp[HOST_PC] = v;
	HV(hv_vcpu_get_reg(c->vcpu, HV_REG_CPSR, &v));
	regs->gp[HOST_PSTATE] = v;
	regs->gp[HOST_SP] = sysreg(c, HV_SYS_REG_SP_EL0);
	regs->gp[HOST_TLS] = sysreg(c, HV_SYS_REG_TPIDR_EL0);
	for (int i = 0; i < 32; i++) {
		hv_simd_fp_uchar16_t q;
		HV(hv_vcpu_get_simd_fp_reg(c->vcpu, HV_SIMD_FP_REG_Q0 + i, &q));
		memcpy(fp + 16 * i, &q, 16);
	}
	HV(hv_vcpu_get_reg(c->vcpu, HV_REG_FPSR, &v));
	*(uint32_t *)(fp + FP_FPSR) = (uint32_t)v;
	HV(hv_vcpu_get_reg(c->vcpu, HV_REG_FPCR, &v));
	*(uint32_t *)(fp + FP_FPCR) = (uint32_t)v;
}

static void apply_tlb_queue(struct vcpu *c)
{
	uint64_t *mb = c->mailbox;

	if (c->tlb_all) {
		mb[0] = 1;
		mb[1] = 0;	/* vmalle1is */
		mb[2] = 0;
	} else {
		mb[0] = (uint64_t)c->ntlb;
		memcpy(&mb[1], c->tlbq, (size_t)c->ntlb * 16);
	}
	c->ntlb = 0;
	c->tlb_all = 0;
}

/*
 * Before any entry to the guest: the mailbox, and a TTBR0 whose tables
 * exist. For id < 0 (no EL0 code will run) whatever is loaded will do unless
 * it was destroyed.
 */
static void enter_prepare(struct vcpu *c, int id)
{
	apply_tlb_queue(c);
	atomic_store(&c->in_guest, 1);
	if (atomic_load(&c->ttbr_dead) || (id >= 0 && c->ttbr_id != id)) {
		uint64_t ttbr = vm.empty_root;

		if (id >= 0) {
			const struct as *as = &vm.as[id - 2];
			ttbr = as->pt.root | (uint64_t)as->asid << 48;
		}
		set_sysreg(c, HV_SYS_REG_TTBR0_EL1, ttbr);
		atomic_store(&c->ttbr_dead, 0);
		atomic_store(&c->ttbr_id, id);
	}
	HV(hv_vcpu_set_reg(c->vcpu, HV_REG_CPSR, 0x3c5));	/* EL1h, DAIF masked */
}

static void unexpected_exit(struct vcpu *c)
{
	uint64_t esr = c->exit->exception.syndrome, pc = 0, cpsr = 0;
	char msg[300];

	hv_vcpu_get_reg(c->vcpu, HV_REG_PC, &pc);
	hv_vcpu_get_reg(c->vcpu, HV_REG_CPSR, &cpsr);
	if (c->exit->reason != HV_EXIT_REASON_EXCEPTION) {
		dprintf(2, "linoxs vm: CPU %d, PC 0x%llx (shim at 0x%llx), PSTATE 0x%llx, kicked %d, "
			"ESR_EL2 0x%llx, FAR_EL2 0x%llx, IPA 0x%llx, ELR_EL1 0x%llx, ESR_EL1 0x%llx, FAR_EL1 0x%llx\n",
			linoxs_this_cpu, (unsigned long long)pc, (unsigned long long)c->shim_va,
			(unsigned long long)cpsr, (int)c->kicked, (unsigned long long)esr,
			(unsigned long long)c->exit->exception.virtual_address,
			(unsigned long long)c->exit->exception.physical_address,
			sysreg(c, HV_SYS_REG_ELR_EL1), sysreg(c, HV_SYS_REG_ESR_EL1),
			sysreg(c, HV_SYS_REG_FAR_EL1));
		vm_die("unexpected exit reason", c->exit->reason);
	}
	snprintf(msg, sizeof(msg),
		 "linoxs vm: unexpected exit: ESR_EL2 0x%llx (EC 0x%x imm 0x%x), "
		 "ELR_EL1 0x%llx, FAR_EL1 0x%llx, ESR_EL1 0x%llx, IPA 0x%llx",
		 esr, (unsigned)(esr >> 26) & 0x3f, (unsigned)esr & 0xffff,
		 sysreg(c, HV_SYS_REG_ELR_EL1), sysreg(c, HV_SYS_REG_FAR_EL1),
		 sysreg(c, HV_SYS_REG_ESR_EL1),
		 c->exit->exception.physical_address);
	/* Here too: the kernel's console can be silent. */
	dprintf(2, "%s; CPU %d, PC 0x%llx, PSTATE 0x%llx, shim at 0x%llx\n", msg, linoxs_this_cpu,
		(unsigned long long)pc, (unsigned long long)cpsr, (unsigned long long)c->shim_va);
	linoxs_up->panic_str(msg);
}

/* The imm of an hvc exit, or -1. */
static int hvc_imm(const struct vcpu *c)
{
	uint64_t esr = c->exit->exception.syndrome;

	if (c->exit->reason != HV_EXIT_REASON_EXCEPTION ||
	    ((esr >> 26) & 0x3f) != 0x16)
		return -1;
	return (int)(esr & 0xffff);
}

/*
 * Under heavy load macOS (seen on 26.7.3) now and then returns
 * HV_EXIT_REASON_UNKNOWN where hv_vcpus_exit, or the signal that led to it,
 * stopped the vCPU. Its state is whole, so it is a stop like
 * HV_EXIT_REASON_CANCELED. But should it ever go on without end, say so.
 */
static void note_unknown_exit(struct vcpu *c)
{
	static atomic_int said;

	if (++c->unknown > 1000)
		unexpected_exit(c);
	if (!linoxs_quiet && !atomic_exchange(&said, 1))
		dprintf(2, "linoxs vm: macOS stopped a CPU for an unknown reason; continuing\n");
}

/* Run this CPU's queued TLB invalidations now, on every CPU. */
static void flush_now(struct vcpu *c)
{
	if (!c->ntlb && !c->tlb_all)
		return;
	if (atomic_load(&c->in_guest))
		vm_die("TLB flush inside a guest run", 0);
	enter_prepare(c, -1);
	HV(hv_vcpu_set_reg(c->vcpu, HV_REG_PC, c->shim_va + shim_off_flush));
	for (;;) {
		hv_return_t r = hv_vcpu_run(c->vcpu);

		if (r != HV_SUCCESS)
			vm_die("hv_vcpu_run (flush)", (long)r);
		if (c->exit->reason == HV_EXIT_REASON_VTIMER_ACTIVATED)
			HV(hv_vcpu_set_vtimer_mask(c->vcpu, true));
		else if (c->exit->reason == HV_EXIT_REASON_UNKNOWN) {
			uint64_t pc;

			note_unknown_exit(c);
			HV(hv_vcpu_get_reg(c->vcpu, HV_REG_PC, &pc));
			if (pc == c->shim_va + shim_off_flushed)
				break;	/* it was the hvc */
		} else if (hvc_imm(c) == 3)
			break;
		else if (c->exit->reason != HV_EXIT_REASON_CANCELED)
			unexpected_exit(c);
	}
	c->unknown = 0;
	atomic_store_explicit(&c->in_guest, 0, memory_order_release);
}

/* Interrupts off, and the kernel lets no CPU start running this address
 * space until we return (um_tlb_sync). */
int os_vm_flush(int id, int others)
{
	struct as *as = as_get(id);
	struct vcpu *c = cpu_vcpu();

	if (!as)
		return -LINUX_EINVAL;
	if (others && queue_mode)
		queue_flush(c);
	else if (others)
		flush_now(c);
	else
		atomic_fetch_and(&as->cpus, 1ULL << linoxs_this_cpu);
	return 0;
}

/* Linux signal for a synchronous exception from EL0 (frame ESR). */
static int decode_el0_sync(struct vcpu *c, struct uml_pt_regs *regs)
{
	uint64_t esr = FR(F_ESR);
	unsigned ec = (esr >> 26) & 0x3f;

	regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
	switch (ec) {
	case 0x15:		/* SVC from AArch64 */
		regs->gp[HOST_SYSCALL_NR] = regs->gp[8];
		regs->gp[HOST_ORIG_X0] = regs->gp[0];
		return VM_SIGSYS;
	case 0x20:		/* instruction abort, lower EL */
	case 0x24:		/* data abort, lower EL */
		regs->faultinfo.addr = FR(F_FAR);
		regs->faultinfo.esr = (unsigned int)esr;
		regs->faultinfo.is_write = ec == 0x24 && (esr & (1 << 6)) &&
					   !(esr & (1 << 8));	/* WnR, not CM */
		return VM_SIGSEGV;
	case 0x22:		/* PC alignment */
	case 0x26:		/* SP alignment */
		regs->faultinfo.addr = FR(F_FAR);
		regs->faultinfo.esr = (unsigned int)esr;
		return VM_SIGBUS;
	case 0x2c:		/* trapped floating-point exception */
		return VM_SIGFPE;
	case 0x30:		/* breakpoint, lower EL */
	case 0x32:		/* software step, lower EL */
	case 0x34:		/* watchpoint, lower EL */
	case 0x3c:		/* BRK */
		return VM_SIGTRAP;
	default:		/* 0x00 undefined, 0x0e illegal state, 0x18 MSR/MRS, ... */
		return VM_SIGILL;
	}
}

/* In the frame's ESR until the shim saves a trap: no exception has it. */
#define NO_TRAP (~0ULL)

static int vm_run(struct vcpu *c, int id, struct uml_pt_regs *regs)
{
	struct as *as = &vm.as[id - 2];
	const uint64_t me = 1ULL << linoxs_this_cpu;
	uint64_t cpsr, pc;

	if (!(atomic_load(&as->cpus) & me)) {
		tlb_queue(c, 2, (uint64_t)as->asid << 48);
		atomic_fetch_or(&as->cpus, me);
	}
	frame_from_regs(c, regs);
	FR(F_ESR) = NO_TRAP;
	enter_prepare(c, id);
	HV(hv_vcpu_set_reg(c->vcpu, HV_REG_PC, c->shim_va + shim_off_resume));

	for (;;) {
		hv_return_t r = hv_vcpu_run(c->vcpu);

		if (r != HV_SUCCESS)
			vm_die("hv_vcpu_run", (long)r);

		if (c->exit->reason == HV_EXIT_REASON_UNKNOWN)
			note_unknown_exit(c);
		else
			c->unknown = 0;

		switch (c->exit->reason) {
		case HV_EXIT_REASON_UNKNOWN:
		case HV_EXIT_REASON_CANCELED:
			HV(hv_vcpu_get_reg(c->vcpu, HV_REG_CPSR, &cpsr));
			if (!(cpsr & 0xf)) {
				regs_from_vcpu(c, regs);
				regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
				return VM_INTR;
			}
			HV(hv_vcpu_get_reg(c->vcpu, HV_REG_PC, &pc));
			if (pc < c->shim_va + shim_off_resume)
				continue;	/* leaving EL0: let it finish */
			if (pc == c->shim_va + shim_off_resume && FR(F_ESR) != NO_TRAP) {
				/* It had left, and the hvc was not reported. */
				regs_from_frame(c, regs);
				return decode_el0_sync(c, regs);
			}
			/* Not at EL0 yet, so regs still hold the state. The
			 * shim may have taken the TLB requests and not have
			 * finished them. */
			c->tlb_all = 1;
			return VM_INTR;
		case HV_EXIT_REASON_VTIMER_ACTIVATED:
			HV(hv_vcpu_set_vtimer_mask(c->vcpu, true));
			continue;
		default:
			break;
		}

		switch (hvc_imm(c)) {
		case 2:			/* EL0 sync, frame saved */
			regs_from_frame(c, regs);
			return decode_el0_sync(c, regs);
		case 0x19:
		case 0x1a:
			continue;	/* EL0 irq/fiq: none expected; the shim erets */
		default:
			unexpected_exit(c);
		}
	}
}

int os_vm_run(int id, struct uml_pt_regs *regs)
{
	struct vcpu *c = cpu_vcpu();
	int ret = VM_INTR;

	if (!as_get(id))
		return -LINUX_EINVAL;

	/* From here on an interrupt stops the vCPU. One that came earlier,
	 * perhaps after the kernel last looked for work, shows in `kicked`:
	 * go back and look again. */
	c->running = 1;
	atomic_signal_fence(memory_order_seq_cst);
	if (queue_mode) {
		ret = queue_run(c, id, regs);
		if (!runners_busy(linoxs_this_cpu)) {
			atomic_store_explicit(&c->in_guest, 0, memory_order_release);
			c->running = 0;
		}
		c->kicked = 0;
		atomic_signal_fence(memory_order_seq_cst);
		return ret;
	}
	if (!c->kicked)
		ret = vm_run(c, id, regs);
	else
		regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
	atomic_store_explicit(&c->in_guest, 0, memory_order_release);
	c->running = 0;
	/* The kernel looks for work after every return. */
	c->kicked = 0;
	atomic_signal_fence(memory_order_seq_cst);
	return ret;
}

void os_icache_sync(void *addr, unsigned long len)
{
	sys_icache_invalidate(addr, len);
}

/* ---- CPU features (AT_HWCAP) ---- */

/* Linux's AT_HWCAP bit numbers (arch/arm64/include/uapi/asm/hwcap.h) */
enum {
	LHW_FP = 0, LHW_ASIMD = 1, LHW_AES = 3, LHW_PMULL = 4, LHW_SHA1 = 5,
	LHW_SHA2 = 6, LHW_CRC32 = 7, LHW_ATOMICS = 8, LHW_FPHP = 9,
	LHW_ASIMDHP = 10, LHW_ASIMDRDM = 12, LHW_JSCVT = 13, LHW_FCMA = 14,
	LHW_LRCPC = 15, LHW_DCPOP = 16, LHW_SHA3 = 17, LHW_SM3 = 18,
	LHW_SM4 = 19, LHW_ASIMDDP = 20, LHW_SHA512 = 21, LHW_ASIMDFHM = 23,
	LHW_DIT = 24, LHW_USCAT = 25, LHW_ILRCPC = 26, LHW_FLAGM = 27,
	LHW_SSBS = 28, LHW_SB = 29,
};

static unsigned field(uint64_t reg, int lsb)
{
	return (unsigned)((reg >> lsb) & 0xf);
}

/*
 * What EL0 in our VM can execute, as Linux's AT_HWCAP, computed from the
 * vCPU's ID registers the way arch/arm64/kernel/cpufeature.c does
 * (arm64_elf_hwcaps). A VM may see fewer features than macOS reports for
 * the host, so the vCPU configuration is the source, not sysctl. The
 * kernel keeps only its allowlist of state-free features (cpuinfo.c).
 */
unsigned long os_cpu_hwcap(void)
{
	hv_vcpu_config_t cfg = hv_vcpu_config_create();
	uint64_t pfr0 = 0, pfr1 = 0, isar0 = 0, isar1 = 0, mmfr2 = 0;
	unsigned long h = 0;

	if (!cfg)
		return 0;
	if (hv_vcpu_config_get_feature_reg(cfg, HV_FEATURE_REG_ID_AA64PFR0_EL1, &pfr0) ||
	    hv_vcpu_config_get_feature_reg(cfg, HV_FEATURE_REG_ID_AA64PFR1_EL1, &pfr1) ||
	    hv_vcpu_config_get_feature_reg(cfg, HV_FEATURE_REG_ID_AA64ISAR0_EL1, &isar0) ||
	    hv_vcpu_config_get_feature_reg(cfg, HV_FEATURE_REG_ID_AA64ISAR1_EL1, &isar1) ||
	    hv_vcpu_config_get_feature_reg(cfg, HV_FEATURE_REG_ID_AA64MMFR2_EL1, &mmfr2)) {
		os_release(cfg);
		return 0;
	}
	os_release(cfg);

#define SET(cond, bit) do { if (cond) h |= 1UL << (bit); } while (0)
	/* PFR0.FP and .AdvSIMD are signed: 0xf means absent */
	SET(field(pfr0, 16) != 0xf, LHW_FP);
	SET(field(pfr0, 16) == 1, LHW_FPHP);
	SET(field(pfr0, 20) != 0xf, LHW_ASIMD);
	SET(field(pfr0, 20) == 1, LHW_ASIMDHP);
	SET(field(pfr0, 48) >= 1, LHW_DIT);
	SET(field(pfr1, 4) >= 2, LHW_SSBS);
	SET(field(isar0, 4) >= 1, LHW_AES);
	SET(field(isar0, 4) >= 2, LHW_PMULL);
	SET(field(isar0, 8) >= 1, LHW_SHA1);
	SET(field(isar0, 12) >= 1, LHW_SHA2);
	SET(field(isar0, 12) >= 2, LHW_SHA512);
	SET(field(isar0, 16) >= 1, LHW_CRC32);
	SET(field(isar0, 20) >= 2, LHW_ATOMICS);
	SET(field(isar0, 28) >= 1, LHW_ASIMDRDM);
	SET(field(isar0, 32) >= 1, LHW_SHA3);
	SET(field(isar0, 36) >= 1, LHW_SM3);
	SET(field(isar0, 40) >= 1, LHW_SM4);
	SET(field(isar0, 44) >= 1, LHW_ASIMDDP);
	SET(field(isar0, 48) >= 1, LHW_ASIMDFHM);
	SET(field(isar0, 52) >= 1, LHW_FLAGM);
	SET(field(isar1, 0) >= 1, LHW_DCPOP);
	SET(field(isar1, 12) >= 1, LHW_JSCVT);
	SET(field(isar1, 16) >= 1, LHW_FCMA);
	SET(field(isar1, 20) >= 1, LHW_LRCPC);
	SET(field(isar1, 20) >= 2, LHW_ILRCPC);
	SET(field(isar1, 36) >= 1, LHW_SB);
	SET(field(mmfr2, 32) >= 1, LHW_USCAT);
#undef SET
	return h;
}

/*
 * ---- Plan P.8, a spike: system calls through a queue (LINOXS_QUEUE=1) ----
 *
 * Off by default; throwaway. Each CPU gets a runner thread that owns its vCPU
 * and runs the guest, so that the CPU's own thread (the kernel) is free while
 * a program runs. A program that registered a line (svc with x8 = Q_MAGIC, x0
 * its address, 128 bytes, aligned) leaves a call in it and waits there; the
 * kernel's thread, spinning in os_vm_run meanwhile, takes it and hands it to
 * Linux as if the program had trapped (VM_SIGSYS, the arguments in place).
 * When Linux asks to go back, the answer goes into the line instead: the
 * guest never left the VM. Whenever the program's real registers matter (a
 * signal after the call, the call sleeping, mappings changed, an interrupt)
 * the runner is stopped first and the program resumes the ordinary way
 * ("parked"). Limits: only calls in q_allowed; a program whose other threads
 * unmap memory on other CPUs meanwhile is not safe.
 */
#include <os/os_sync_wait_on_address.h>

#define Q_MAGIC		0x4c51
#define Q_COOKIE	0x3151534f584e494cULL	/* "LINOXSQ1" */
#define QFP		528	/* the FP registers that frame_from_regs moves */
#define QTASKS		256
#define SPINS		20000	/* about 50 us, then sleep */

enum { Q_FREE, Q_POSTED, Q_TAKEN, Q_DONE };

struct qline {
	_Atomic uint32_t state;
	uint32_t pad;
	uint64_t cookie, nr, a[6];
	int64_t ret;
};

struct qtask {
	const struct uml_pt_regs *owner;	/* the thread, by its registers */
	int as;
	uint64_t va, gen;
	struct qline *line;
	int inflight, parked;
	struct uml_pt_regs *real;	/* where it stood when parked */
};

struct runner {
	pthread_t th;
	_Atomic uint32_t work, done, r_sleeps, k_sleeps;
	int id, ret, flush;
	struct uml_pt_regs *regs, *entry;	/* the runner's; at entry */
	struct qtask *cur;	/* its call is with the kernel, the guest runs on */
	int must_park;		/* mappings changed meanwhile */
};

static struct runner runners[LINOXS_MAX_CPUS];
static _Atomic uint64_t q_taken, q_parked, q_regs;	/* counts, shown at exit */

static void q_counts(void)
{
	dprintf(2, "linoxs queue: %llu calls taken, %llu stopped on the way, %llu lines registered\n",
		(unsigned long long)q_taken, (unsigned long long)q_parked, (unsigned long long)q_regs);
}
static struct qtask qtasks[QTASKS];

static struct uml_pt_regs *regs_new(void)
{
	struct uml_pt_regs *r = calloc(1, sizeof(*r) + QFP);

	if (!r)
		vm_die("no memory for the queue", 0);
	return r;
}

static void regs_copy(struct uml_pt_regs *to, const struct uml_pt_regs *from)
{
	memcpy(to, from, sizeof(*to));
	memcpy(to->fp, from->fp, QFP);
}

static inline void relax(void)
{
	__asm__ volatile("yield");
}

static void *runner_main(void *p)
{
	int cpu = (int)(intptr_t)p;
	struct vcpu *c = &vcpus[cpu];
	struct runner *r = &runners[cpu];
	sigset_t all;

	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, NULL);
	linoxs_this_cpu = cpu;
	if (hv_vcpu_create(&c->vcpu, &c->exit, NULL) != HV_SUCCESS)
		vm_die("hv_vcpu_create (runner)", 0);
	c->ttbr_id = -1;
	c->ttbr_dead = 1;
	vcpu_setup_el1(c);	/* shim_map_cpu ran on the kernel's thread */
	atomic_store(&r->done, 1);
	if (atomic_load(&r->k_sleeps))
		os_sync_wake_by_address_any((void *)&r->done, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
	for (;;) {
		for (int i = 0; !atomic_load(&r->work); i++) {
			if (i < SPINS) {
				relax();
				continue;
			}
			atomic_store(&r->r_sleeps, 1);
			if (!atomic_load(&r->work))
				os_sync_wait_on_address((void *)&r->work, 0, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE);
			atomic_store(&r->r_sleeps, 0);
		}
		atomic_store(&r->work, 0);
		if (r->flush)
			flush_now(c);
		else
			r->ret = vm_run(c, r->id, r->regs);
		atomic_store(&r->done, 1);
		if (atomic_load(&r->k_sleeps))
			os_sync_wake_by_address_any((void *)&r->done, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
	}
	return NULL;
}

static void runner_post(struct runner *r)
{
	atomic_store(&r->done, 0);
	atomic_store(&r->work, 1);
	if (atomic_load(&r->r_sleeps))
		os_sync_wake_by_address_any((void *)&r->work, 4, OS_SYNC_WAKE_BY_ADDRESS_NONE);
}

/* The kernel's thread waits; interrupts on it still run (and kick). */
static void runner_wait(struct runner *r)
{
	for (int i = 0; !atomic_load(&r->done); i++) {
		if (i < SPINS) {
			relax();
			continue;
		}
		atomic_store(&r->k_sleeps, 1);
		if (!atomic_load(&r->done))
			os_sync_wait_on_address((void *)&r->done, 0, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE);
		atomic_store(&r->k_sleeps, 0);
	}
}

static void runner_start(int cpu)
{
	struct runner *r = &runners[cpu];

	r->regs = regs_new();
	r->entry = regs_new();
	if (pthread_create(&r->th, NULL, runner_main, (void *)(intptr_t)cpu))
		vm_die("runner thread", 0);
	runner_wait(r);
	vcpus[cpu].created = 1;
}

/* Bring the guest back from the runner; its registers are then r->regs. */
static void runner_stop(struct vcpu *c, struct runner *r)
{
	for (int i = 0; !atomic_load(&r->done); i++) {
		if (!(i & 1023))
			vcpu_exit(c);
		relax();
	}
}

/* The call that the kernel has goes on without the guest: stop it there. */
static void park(struct vcpu *c, struct runner *r)
{
	struct qtask *t = r->cur;

	if (!t)
		return;
	runner_stop(c, r);
	if (r->ret != VM_INTR)
		vm_die("queue: the guest left its line while it waited", r->ret);
	if (!t->real)
		t->real = regs_new();
	regs_copy(t->real, r->regs);
	t->parked = 1;
	r->cur = NULL;
	atomic_fetch_add_explicit(&q_parked, 1, memory_order_relaxed);
	atomic_store_explicit(&c->in_guest, 0, memory_order_release);
}

static int q_allowed(uint64_t nr)
{
	switch (nr) {
	case 63: case 64: case 65: case 66: case 67: case 68:	/* read, write, readv, writev, pread64, pwrite64 */
	case 172: case 173: case 178:				/* getpid, getppid, gettid */
	case 206: case 207: case 211: case 212:			/* sendto, recvfrom, sendmsg, recvmsg */
	case 22: case 71:					/* epoll_pwait, sendfile */
		return 1;
	}
	return 0;
}

static struct qline *q_line(int id, uint64_t va)
{
	struct as *as = as_get(id);
	uint64_t desc = as ? s1pt_lookup(&as->pt, va) : 0;
	uint64_t ipa = desc & 0x0000fffffffff000ULL;

	if (!desc || (va & 127) || ipa < PHYS_IPA || ipa - PHYS_IPA >= vm.phys_size)
		return NULL;
	return (struct qline *)(vm.phys + (ipa - PHYS_IPA) + (va & 0xfff));
}

static struct qtask *q_slot(const struct uml_pt_regs *owner)
{
	size_t h = ((uintptr_t)owner >> 6) % QTASKS;

	for (size_t i = 0; i < QTASKS; i++) {
		struct qtask *t = &qtasks[(h + i) % QTASKS];
		if (t->owner == owner || !t->owner)
			return t;
	}
	return NULL;
}

static int64_t q_register(int id, const struct uml_pt_regs *owner, uint64_t va)
{
	struct qline *l = q_line(id, va);
	struct qtask *t = q_slot(owner);

	if (!l || !t)
		return -LINUX_EINVAL;
	if (t->inflight)
		return -LINUX_EINVAL;
	t->owner = owner;
	t->as = id;
	t->va = va;
	t->gen = atomic_load(&as_get(id)->gen);
	t->line = l;
	atomic_fetch_add_explicit(&q_regs, 1, memory_order_relaxed);
	return 0;
}

/* This thread's line, if it has one that is still where it said */
static struct qtask *q_find(const struct uml_pt_regs *owner, int id)
{
	struct qtask *t = q_slot(owner);
	struct as *as = as_get(id);

	if (!t || t->owner != owner || !as)
		return NULL;
	if (t->as != id) {
		t->owner = NULL;
		return NULL;
	}
	uint64_t g = atomic_load(&as->gen);
	if (t->gen != g) {
		t->line = q_line(id, t->va);
		t->gen = g;
	}
	if (!t->line || t->line->cookie != Q_COOKIE)
		return NULL;
	return t;
}

static int queue_run(struct vcpu *c, int id, struct uml_pt_regs *regs)
{
	struct runner *r = &runners[linoxs_this_cpu];
	struct qtask *t = r->cur, *mine;

	if (!t) {
		t = q_find(regs, id);
		if (t && !t->inflight)
			t = NULL;
	}
	if (!t && c->kicked) {
		regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
		return VM_INTR;
	}
	if (t) {		/* Linux has done the call: its result is in x0 */
		if (!t->parked && (r->must_park || c->kicked))
			park(c, r);
		t->line->ret = (int64_t)regs->gp[0];
		atomic_store(&t->line->state, Q_DONE);
		t->inflight = 0;
		r->must_park = 0;
		r->cur = NULL;
		if (!t->parked)
			goto wait;	/* it never stopped */
		t->parked = 0;
		regs_copy(regs, t->real);
		regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
		if (c->kicked)
			return VM_INTR;
	}
	regs_copy(r->regs, regs);
	regs_copy(r->entry, regs);
	r->id = id;
	r->flush = 0;
	runner_post(r);
wait:
	mine = q_find(regs, id);
	for (int i = 0;; i++) {
		if (atomic_load(&r->done)) {
			regs_copy(regs, r->regs);
			if (r->ret == VM_SIGSYS && regs->gp[8] == Q_MAGIC) {
				regs->gp[0] = (uint64_t)q_register(id, regs, regs->gp[0]);
				mine = q_find(regs, id);
				regs_copy(r->regs, regs);
				regs_copy(r->entry, regs);
				runner_post(r);
				i = 0;
				continue;
			}
			return r->ret;
		}
		if (c->kicked && !(i & 1023))
			vcpu_exit(c);
		if (mine && atomic_load_explicit(&mine->line->state, memory_order_relaxed) == Q_POSTED) {
			uint32_t want = Q_POSTED;
			if (atomic_compare_exchange_strong(&mine->line->state, &want, Q_TAKEN)) {
				struct qline *l = mine->line;
				if (!q_allowed(l->nr)) {
					l->ret = -LINUX_ENOSYS;
					atomic_store(&l->state, Q_DONE);
					continue;
				}
				atomic_fetch_add_explicit(&q_taken, 1, memory_order_relaxed);
				r->cur = mine;
				mine->inflight = 1;
				mine->parked = 0;
				regs_copy(regs, r->entry);
				for (int k = 0; k < 6; k++)
					regs->gp[k] = l->a[k];
				regs->gp[8] = l->nr;
				regs->gp[HOST_SYSCALL_NR] = l->nr;
				regs->gp[HOST_ORIG_X0] = l->a[0];
				return VM_SIGSYS;
			}
		}
		if (i < SPINS) {
			relax();
			continue;
		}
		/* Long without a call: sleep until the runner is back. A call
		 * left meanwhile is taken back by the program (it traps). */
		atomic_store(&r->k_sleeps, 1);
		if (!atomic_load(&r->done))
			os_sync_wait_on_address((void *)&r->done, 0, 4, OS_SYNC_WAIT_ON_ADDRESS_NONE);
		atomic_store(&r->k_sleeps, 0);
	}
}

/* The kernel: a signal is to be delivered after a call (done), or the thread
 * whose registers these are is switched away from, perhaps inside a call.
 * Either way the guest must stop where it is. */
void os_vm_settle(struct uml_pt_regs *regs, int done)
{
	struct vcpu *c;
	struct runner *r;
	struct qtask *t;

	if (!queue_mode || linoxs_this_cpu < 0)
		return;
	c = &vcpus[linoxs_this_cpu];
	r = &runners[linoxs_this_cpu];
	t = r->cur;
	if (!t || t->owner != regs) {
		t = q_slot(regs);
		if (!t || t->owner != regs || !t->inflight)
			return;
	}
	if (r->cur == t)
		park(c, r);
	c->running = 0;
	if (done) {
		int64_t ret = (int64_t)regs->gp[0];

		/* Linux's restart codes never reach a program. The handler
		 * runs first; a call that would restart is left posted again
		 * (ERESTARTNOINTR) or fails with EINTR (the others: the spike
		 * does not look at SA_RESTART). */
		if (ret == -513) {
			atomic_store(&t->line->state, Q_POSTED);
			goto real;
		}
		if (ret == -512 || ret == -514 || ret == -516)
			ret = -4;	/* EINTR */
		t->line->ret = ret;
		atomic_store(&t->line->state, Q_DONE);
real:
		t->inflight = 0;
		t->parked = 0;
		regs_copy(regs, t->real);
		regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
	}
}

/* The kernel's thread changed mappings while a call of its is out: the guest
 * must stop before it goes on, so that its next entry applies them. */
static void queue_mappings_changed(void)
{
	if (linoxs_this_cpu >= 0 && runners[linoxs_this_cpu].cur)
		runners[linoxs_this_cpu].must_park = 1;
}

static void queue_flush(struct vcpu *c)
{
	struct runner *r = &runners[linoxs_this_cpu];

	park(c, r);
	r->flush = 1;
	runner_post(r);
	runner_wait(r);
	r->flush = 0;
}

static int runners_busy(int cpu)
{
	return runners[cpu].cur != NULL;
}
