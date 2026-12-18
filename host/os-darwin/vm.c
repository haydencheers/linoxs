// SPDX-License-Identifier: GPL-2.0
/*
 * The userspace backend: Linux processes run at EL0 in one kernel-less
 * Hypervisor.framework VM (topology A), one vCPU, one shadow stage-1 address
 * space per UML mm (decision 0002, option (a)). Replaces the seccomp/ptrace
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
 * address space and in no user table.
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
#define SHIM_VA		0xffffffffffe00000ULL	/* TTBR1, EL1 only */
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
	shim_off_resume;

struct as {
	int in_use;
	uint16_t asid;
	s1pt pt;
};

static struct {
	int inited;
	hv_vcpu_t vcpu;
	hv_vcpu_exit_t *exit;
	volatile int running;	/* inside hv_vcpu_run (signal handlers look) */

	uint8_t *meta;		/* host view of the meta region */
	uint64_t bump;
	uint64_t *free_pages;
	uint64_t nfree, cap;

	uint8_t *phys;		/* host view of physmem (guest RAM) */
	uint64_t phys_size;

	uint64_t *mailbox;
	uint8_t *frame;
	uint64_t frame_va;
	s1pt shim_pt;

	struct as *as;		/* id - 2 indexes this */
	int nas;
	int last_ttbr_id;

	/* TLB invalidations to apply on the next entry */
	uint64_t tlbq[TLBQ_MAX][2];
	int ntlb;
	int tlb_all;
} vm;

static void vm_die(const char *what, long v)
{
	char msg[160];

	snprintf(msg, sizeof(msg), "linoxs vm: %s (%ld)", what, v);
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
	uint64_t pa;

	(void)ctx;
	if (vm.nfree)
		pa = vm.free_pages[--vm.nfree];
	else if (vm.bump + PAGE4K <= META_SIZE)
		pa = META_IPA + (vm.bump += PAGE4K) - PAGE4K;
	else
		return 0;
	memset(meta_ptr(NULL, pa), 0, PAGE4K);
	return pa;
}

static void meta_free(void *ctx, uint64_t pa)
{
	(void)ctx;
	if (vm.nfree == vm.cap) {
		vm.cap = vm.cap ? vm.cap * 2 : 1024;
		vm.free_pages = realloc(vm.free_pages,
					vm.cap * sizeof(*vm.free_pages));
	}
	vm.free_pages[vm.nfree++] = pa;
}

static const s1pt_mem meta_ops = { NULL, meta_ptr, meta_alloc, meta_free };

/* ---- vCPU setup (as in the M1 spike, IPS widened to 40 bits) ---- */

static uint64_t sysreg(hv_sys_reg_t r)
{
	uint64_t v;

	HV(hv_vcpu_get_sys_reg(vm.vcpu, r, &v));
	return v;
}

static void set_sysreg(hv_sys_reg_t r, uint64_t v)
{
	HV(hv_vcpu_set_sys_reg(vm.vcpu, r, v));
}

static void shim_install(void)
{
	size_t len = (size_t)(shim_blob_end - shim_blob);
	const uint64_t code = SHIM_CODE_PAGES * PAGE4K;
	uint64_t pa;

	if (len != SHIM_PAGES * PAGE4K)
		vm_die("shim blob size", (long)len);
	/* contiguous: the allocator is a fresh bump allocator here */
	pa = meta_alloc(NULL);
	for (int i = 1; i < SHIM_PAGES; i++)
		if (meta_alloc(NULL) != pa + i * PAGE4K)
			vm_die("shim pages not contiguous", i);
	memcpy(meta_ptr(NULL, pa), shim_blob, len);
	sys_icache_invalidate(meta_ptr(NULL, pa), code);
	vm.mailbox = (uint64_t *)((uint8_t *)meta_ptr(NULL, pa) + shim_off_mailbox);
	vm.frame_va = SHIM_VA + SHIM_PAGES * PAGE4K - FRAME_SIZE;
	vm.frame = (uint8_t *)meta_ptr(NULL, pa) + (vm.frame_va - SHIM_VA);
	if (s1pt_init(&vm.shim_pt, &meta_ops, 48) ||
	    s1pt_map(&vm.shim_pt, SHIM_VA, pa, code, S1_KERN_RX) ||
	    s1pt_map(&vm.shim_pt, SHIM_VA + code, pa + code,
		     SHIM_PAGES * PAGE4K - code, S1_KERN_RW))
		vm_die("shim mapping failed", 0);
}

static void vcpu_setup_el1(void)
{
	uint64_t mmfr0 = sysreg(HV_SYS_REG_ID_AA64MMFR0_EL1);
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
	set_sysreg(HV_SYS_REG_MAIR_EL1, mair);
	set_sysreg(HV_SYS_REG_TCR_EL1, tcr);
	set_sysreg(HV_SYS_REG_TTBR1_EL1, vm.shim_pt.root);
	set_sysreg(HV_SYS_REG_CPACR_EL1, 3ULL << 20);	/* no FP/SIMD traps */
	set_sysreg(HV_SYS_REG_SCTLR_EL1, sctlr);
	/* EL0VCTEN: EL0 may read CNTVCT_EL0 and CNTFRQ_EL0, as Linux allows
	 * (arch_counter_set_user_access). Programs time themselves with
	 * them directly (Abseil's cycle clock, gprofng, Rust timing crates);
	 * without it they die of SIGILL. The physical counter stays EL1-only,
	 * as on Linux. */
	set_sysreg(HV_SYS_REG_CNTKCTL_EL1, 1ULL << 1);
	/* CNTVCT_EL0 = mach_absolute_time(): the vDSO's clock and the
	 * kernel's (os_counter) must be the same counter. */
	HV(hv_vcpu_set_vtimer_offset(vm.vcpu, 0));
	set_sysreg(HV_SYS_REG_VBAR_EL1, SHIM_VA + shim_off_vectors_framed);
	set_sysreg(HV_SYS_REG_SP_EL1, vm.frame_va);
	*(uint64_t *)(vm.frame + F_SAVE_FP) = 1;
	HV(hv_vcpu_set_vtimer_mask(vm.vcpu, true));
}

int os_vm_init(int phys_fd, unsigned long long phys_size)
{
	hv_vm_config_t cfg;
	uint32_t max_ipa = 0;
	void *meta;
	hv_return_t r;

	if (vm.inited)
		return 0;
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
	/* hv_vm_create starts framework threads; they inherit this
	 * thread's mask, so let them start with the interrupt signals
	 * blocked (signal.c also forwards any that still land there). */
	sigset_t irqs, old;
	sigemptyset(&irqs);
	sigaddset(&irqs, SIGALRM);
	sigaddset(&irqs, SIGIO);
	sigaddset(&irqs, SIGWINCH);
	sigaddset(&irqs, SIGCHLD);
	sigaddset(&irqs, SIGUSR1);
	pthread_sigmask(SIG_BLOCK, &irqs, &old);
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

	/* The vCPU belongs to this thread: the kernel's, which runs it. */
	HV(hv_vcpu_create(&vm.vcpu, &vm.exit, NULL));
	shim_install();
	vcpu_setup_el1();
	vm.last_ttbr_id = -1;
	vm.inited = 1;
	return 0;
}

/* ---- address spaces ---- */

static struct as *as_get(int id)
{
	if (id < 2 || id - 2 >= vm.nas || !vm.as[id - 2].in_use)
		return NULL;
	return &vm.as[id - 2];
}

static void tlb_queue(uint64_t op, uint64_t arg)
{
	if (vm.tlb_all)
		return;
	if (vm.ntlb == TLBQ_MAX) {
		vm.tlb_all = 1;
		return;
	}
	vm.tlbq[vm.ntlb][0] = op;
	vm.tlbq[vm.ntlb][1] = arg;
	vm.ntlb++;
}

static void tlb_queue_page(void *arg, uint64_t va, uint64_t desc)
{
	const struct as *as = arg;

	(void)desc;
	tlb_queue(1, (uint64_t)as->asid << 48 | (va >> 12 & 0xfffffffffffULL));
}

int os_vm_as_create(void)
{
	int i;

	if (!vm.inited)
		return -LINUX_EINVAL;
	for (i = 0; i < vm.nas; i++)
		if (!vm.as[i].in_use)
			break;
	if (i == vm.nas) {
		if (vm.nas >= 65535)
			return -LINUX_ENOMEM;
		struct as *n = realloc(vm.as, (vm.nas + 64) * sizeof(*n));
		if (!n)
			return -LINUX_ENOMEM;
		memset(n + vm.nas, 0, 64 * sizeof(*n));
		vm.as = n;
		vm.nas += 64;
	}
	struct as *as = &vm.as[i];
	if (s1pt_init(&as->pt, &meta_ops, 48))
		return -LINUX_ENOMEM;
	as->asid = (uint16_t)(i + 1);
	as->in_use = 1;
	return i + 2;
}

/* os_kill_ptraced_process: under linoxs, "the stub" of an mm is its
 * address space (process.c). */
void linoxs_vm_as_destroy(int id)
{
	struct as *as = as_get(id);

	if (!as)
		return;
	s1pt_destroy(&as->pt);
	/* Stale translations die before the ASID is handed out again. */
	tlb_queue(2, (uint64_t)as->asid << 48);
	as->in_use = 0;
	if (vm.last_ttbr_id == id)
		vm.last_ttbr_id = -1;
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
	s1pt_unmap(&as->pt, virt, len, tlb_queue_page, as);
	return 0;
}

/* ---- running ---- */

/* From a signal handler on the kernel's thread (signal.c), or from
 * os_alarm_process: bring the vCPU back to the kernel. */
/* 1 while the vCPU runs (in practice, EL0 code): a timer tick that lands
 * now is user time (signal.c). */
int linoxs_vm_in_guest(void)
{
	return vm.running;
}

void linoxs_vm_kick(void)
{
	if (vm.running)
		hv_vcpus_exit(&vm.vcpu, 1);
}

#define FR(off) (*(uint64_t *)(vm.frame + (off)))

/* struct user_fpsimd_state: vregs[32] (16 bytes each), u32 fpsr, u32 fpcr */
#define FP_FPSR 512
#define FP_FPCR 516

static void frame_from_regs(const struct uml_pt_regs *regs)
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
	memcpy(vm.frame + F_Q(0), fp, 32 * 16);
	FR(F_FPSR) = *(const uint32_t *)(fp + FP_FPSR);
	FR(F_FPCR) = *(const uint32_t *)(fp + FP_FPCR);
}

static void regs_from_frame(struct uml_pt_regs *regs)
{
	uint8_t *fp = (uint8_t *)regs->fp;

	for (int i = 0; i < 31; i++)
		regs->gp[i] = FR(F_X(i));
	regs->gp[HOST_SP] = FR(F_SP);
	regs->gp[HOST_PC] = FR(F_PC);
	regs->gp[HOST_PSTATE] = FR(F_PSTATE);
	regs->gp[HOST_TLS] = FR(F_TPIDR);
	memcpy(fp, vm.frame + F_Q(0), 32 * 16);
	*(uint32_t *)(fp + FP_FPSR) = (uint32_t)FR(F_FPSR);
	*(uint32_t *)(fp + FP_FPCR) = (uint32_t)FR(F_FPCR);
}

/* After hv_vcpus_exit with the vCPU at EL0: its state is live in the vCPU. */
static void regs_from_vcpu(struct uml_pt_regs *regs)
{
	uint8_t *fp = (uint8_t *)regs->fp;
	uint64_t v;

	for (int i = 0; i < 31; i++) {
		HV(hv_vcpu_get_reg(vm.vcpu, HV_REG_X0 + i, &v));
		regs->gp[i] = v;
	}
	HV(hv_vcpu_get_reg(vm.vcpu, HV_REG_PC, &v));
	regs->gp[HOST_PC] = v;
	HV(hv_vcpu_get_reg(vm.vcpu, HV_REG_CPSR, &v));
	regs->gp[HOST_PSTATE] = v;
	regs->gp[HOST_SP] = sysreg(HV_SYS_REG_SP_EL0);
	regs->gp[HOST_TLS] = sysreg(HV_SYS_REG_TPIDR_EL0);
	for (int i = 0; i < 32; i++) {
		hv_simd_fp_uchar16_t q;
		HV(hv_vcpu_get_simd_fp_reg(vm.vcpu, HV_SIMD_FP_REG_Q0 + i, &q));
		memcpy(fp + 16 * i, &q, 16);
	}
	HV(hv_vcpu_get_reg(vm.vcpu, HV_REG_FPSR, &v));
	*(uint32_t *)(fp + FP_FPSR) = (uint32_t)v;
	HV(hv_vcpu_get_reg(vm.vcpu, HV_REG_FPCR, &v));
	*(uint32_t *)(fp + FP_FPCR) = (uint32_t)v;
}

static void apply_tlb_queue(void)
{
	uint64_t *mb = vm.mailbox;

	if (vm.tlb_all) {
		mb[0] = 1;
		mb[1] = 0;	/* vmalle1is */
		mb[2] = 0;
	} else {
		mb[0] = (uint64_t)vm.ntlb;
		memcpy(&mb[1], vm.tlbq, (size_t)vm.ntlb * 16);
	}
	vm.ntlb = 0;
	vm.tlb_all = 0;
}

/* Linux signal for a synchronous exception from EL0 (frame ESR). */
static int decode_el0_sync(struct uml_pt_regs *regs)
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

int os_vm_run(int id, struct uml_pt_regs *regs)
{
	struct as *as = as_get(id);
	uint64_t cpsr;

	if (!as)
		return -LINUX_EINVAL;

	frame_from_regs(regs);
	apply_tlb_queue();
	if (vm.last_ttbr_id != id) {
		set_sysreg(HV_SYS_REG_TTBR0_EL1, as->pt.root | (uint64_t)as->asid << 48);
		vm.last_ttbr_id = id;
	}
	HV(hv_vcpu_set_reg(vm.vcpu, HV_REG_PC, SHIM_VA + shim_off_resume));
	HV(hv_vcpu_set_reg(vm.vcpu, HV_REG_CPSR, 0x3c5));	/* EL1h, DAIF masked */

	for (;;) {
		vm.running = 1;
		__atomic_signal_fence(__ATOMIC_SEQ_CST);
		hv_return_t r = hv_vcpu_run(vm.vcpu);
		vm.running = 0;
		__atomic_signal_fence(__ATOMIC_SEQ_CST);
		if (r != HV_SUCCESS)
			vm_die("hv_vcpu_run", (long)r);

		switch (vm.exit->reason) {
		case HV_EXIT_REASON_CANCELED:
			HV(hv_vcpu_get_reg(vm.vcpu, HV_REG_CPSR, &cpsr));
			if (cpsr & 0xf)
				continue;	/* inside the shim: let it finish */
			regs_from_vcpu(regs);
			regs->gp[HOST_SYSCALL_NR] = (unsigned long)-1;
			return VM_INTR;
		case HV_EXIT_REASON_VTIMER_ACTIVATED:
			HV(hv_vcpu_set_vtimer_mask(vm.vcpu, true));
			continue;
		case HV_EXIT_REASON_EXCEPTION:
			break;
		default:
			vm_die("unexpected exit reason", vm.exit->reason);
		}

		uint64_t esr = vm.exit->exception.syndrome;
		unsigned ec = (esr >> 26) & 0x3f, imm = esr & 0xffff;
		if (ec == 0x16 && imm == 2) {		/* EL0 sync, frame saved */
			regs_from_frame(regs);
			return decode_el0_sync(regs);
		}
		if (ec == 0x16 && (imm == 0x19 || imm == 0x1a))
			continue;	/* EL0 irq/fiq: none expected; the shim erets */
		char msg[200];
		snprintf(msg, sizeof(msg),
			 "linoxs vm: unexpected exit: ESR_EL2 0x%llx (EC 0x%x imm 0x%x), "
			 "ELR_EL1 0x%llx, FAR_EL1 0x%llx, ESR_EL1 0x%llx, IPA 0x%llx",
			 esr, ec, imm, sysreg(HV_SYS_REG_ELR_EL1),
			 sysreg(HV_SYS_REG_FAR_EL1), sysreg(HV_SYS_REG_ESR_EL1),
			 vm.exit->exception.physical_address);
		linoxs_up->panic_str(msg);
	}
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
