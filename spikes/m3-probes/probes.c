// SPDX-License-Identifier: GPL-2.0
/*
 * M3 probes: two Hypervisor.framework facts the HVF backend depends on.
 *
 *  1. shm: can hv_vm_map map host memory that is a MAP_SHARED mapping of a
 *     POSIX shared-memory object (UML's physmem, host/os-darwin/mem.c), and
 *     do the guest and a second host alias of the same object see each
 *     other's writes?
 *  2. signals: what happens when a signal arrives at a thread that is inside
 *     hv_vcpu_run: does the handler run, does hv_vcpu_run return, and does
 *     hv_vcpus_exit called from the handler make it return?
 *
 * The guest runs at EL1 with the MMU off, so its addresses are IPAs.
 */
#include <Hypervisor/Hypervisor.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

#define HV(x) do { hv_return_t r_ = (x); if (r_) { fprintf(stderr, "%s: %d\n", #x, r_); exit(2); } } while (0)

static hv_vcpu_t vcpu;
static hv_vcpu_exit_t *vexit;
static volatile int handler_runs, handler_exits;
static volatile int exit_from_handler;

#define CODE_IPA 0x10000000ULL
#define SHM_IPA  0x20000000ULL
#define PG 16384

static void handler(int sig, siginfo_t *si, void *uc)
{
	(void)sig; (void)si; (void)uc;
	handler_runs++;
	if (exit_from_handler) {
		hv_return_t r = hv_vcpus_exit(&vcpu, 1);
		if (r == HV_SUCCESS)
			handler_exits++;
	}
}

static void *watchdog(void *arg)
{
	(void)arg;
	sleep(2);
	hv_vcpus_exit(&vcpu, 1);	/* never leave the probe hanging */
	return NULL;
}

int main(void)
{
	uint32_t *code;
	int fails = 0;

	HV(hv_vm_create(NULL));
	HV(hv_vm_allocate((void **)&code, PG, HV_ALLOCATE_DEFAULT));
	HV(hv_vm_map(code, CODE_IPA, PG, HV_MEMORY_READ | HV_MEMORY_EXEC));
	HV(hv_vcpu_create(&vcpu, &vexit, NULL));

	/* ---- 1. shm-backed memory in the guest ---- */
	char name[64];
	snprintf(name, sizeof(name), "/linoxs-probe.%d", getpid());
	int fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
	shm_unlink(name);
	if (fd < 0 || ftruncate(fd, 4 * PG)) { perror("shm"); return 2; }
	uint64_t *a = mmap(NULL, 4 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	uint64_t *b = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 2 * PG);
	hv_return_t mr = hv_vm_map(a, SHM_IPA, 4 * PG,
				   HV_MEMORY_READ | HV_MEMORY_WRITE);
	printf("hv_vm_map of a MAP_SHARED shm mapping: %s (%d)\n",
	       mr == HV_SUCCESS ? "OK" : "FAILED", mr);
	if (mr == HV_SUCCESS) {
		b[0] = 0x1234;	/* host writes through the alias at shm offset 2*PG */
		/* x1 = SHM_IPA + 2*PG; x0 = [x1]; [x1+8] = x0 + 1; hvc #0 */
		code[0] = 0xf9400020;	/* ldr x0, [x1] */
		code[1] = 0x91000402;	/* add x2, x0, #1 */
		code[2] = 0xf9000422;	/* str x2, [x1, #8] */
		code[3] = 0xd4000002;	/* hvc #0 */
		HV(hv_vcpu_set_reg(vcpu, HV_REG_PC, CODE_IPA));
		HV(hv_vcpu_set_reg(vcpu, HV_REG_CPSR, 0x3c5));	/* EL1h, DAIF masked */
		HV(hv_vcpu_set_reg(vcpu, HV_REG_X1, SHM_IPA + 2 * PG));
		HV(hv_vcpu_run(vcpu));
		uint64_t x0;
		HV(hv_vcpu_get_reg(vcpu, HV_REG_X0, &x0));
		int ok = vexit->reason == HV_EXIT_REASON_EXCEPTION && x0 == 0x1234 &&
			 b[1] == 0x1235 && a[2 * PG / 8 + 1] == 0x1235;
		printf("guest read the alias's write (x0=0x%llx) and both host views see "
		       "the guest's write (0x%llx, 0x%llx): %s\n", x0, b[1],
		       a[2 * PG / 8 + 1], ok ? "PASS" : "FAIL");
		fails += !ok;
		/* Replacing part of the host mapping under a live hv_vm_map: does the
		 * guest see the new page? (UML remaps physmem only at boot, but the
		 * answer decides whether the backend must ever re-map.) */
	} else
		fails++;

	/* ---- 2. signals during hv_vcpu_run ---- */
	struct sigaction sa = { 0 };
	sa.sa_sigaction = handler;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGALRM, &sa, NULL);
	code[4] = 0x14000000;	/* b . */
	pthread_t wd;

	for (exit_from_handler = 0; exit_from_handler <= 1; exit_from_handler++) {
		handler_runs = handler_exits = 0;
		HV(hv_vcpu_set_reg(vcpu, HV_REG_PC, CODE_IPA + 16));
		pthread_create(&wd, NULL, watchdog, NULL);
		struct itimerval it = { .it_value = { 0, 20000 } };
		setitimer(ITIMER_REAL, &it, NULL);
		struct timeval t0, t1;
		gettimeofday(&t0, NULL);
		hv_return_t rr = hv_vcpu_run(vcpu);
		gettimeofday(&t1, NULL);
		double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_usec - t0.tv_usec) / 1e3;
		printf("%s hv_vcpus_exit in the handler: hv_vcpu_run returned %d after "
		       "%.1f ms, exit reason %u (CANCELED=%u), handler ran %d time(s)%s\n",
		       exit_from_handler ? "with" : "without", rr, ms, vexit->reason,
		       HV_EXIT_REASON_CANCELED, handler_runs,
		       exit_from_handler ? (handler_exits ? ", its hv_vcpus_exit succeeded" : ", its hv_vcpus_exit FAILED") : "");
		pthread_cancel(wd);
		pthread_join(wd, NULL);
		if (exit_from_handler && !(ms < 500 && vexit->reason == HV_EXIT_REASON_CANCELED && handler_runs == 1))
			fails++;
	}
	printf("%s\n", fails ? "FAIL" : "PASS");
	return fails != 0;
}
