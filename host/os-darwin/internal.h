/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Private to host/os-darwin: helpers shared between the host's files.
 * Nothing here crosses the kernel boundary.
 */
#ifndef LINOXS_OS_DARWIN_INTERNAL_H
#define LINOXS_OS_DARWIN_INTERNAL_H

#include <errno.h>
#include <pthread.h>
#include <linoxs/hostabi.h>
#include <linoxs/os_host.h>

extern const struct linoxs_upcalls *linoxs_up;
extern const struct linoxs_downcalls linoxs_downcalls;

/* A failed libc call, as the kernel wants it: a negative Linux errno. */
#define NEG_ERRNO() (-linoxs_errno(errno))

/* Linux errno values the host returns on its own account. */
#define LINUX_EPERM	1
#define LINUX_ENOENT	2
#define LINUX_EIO	5
#define LINUX_ENOMEM	12
#define LINUX_EINVAL	22
#define LINUX_ENOSYS	38

/* signal.c: signal numbers cross the boundary as Linux values. */
int linoxs_sig_to_darwin(int linux_sig);	/* 0 if Darwin has none */
int linoxs_sig_from_darwin(int darwin_sig);	/* 0 if Linux has none */

/* signal.c: the thread that runs the kernel (the one CPU, CONFIG_SMP=n).
 * Every other host thread blocks the IRQ signals so the process-directed
 * ones (SIGALRM from setitimer, SIGWINCH) land here. */
extern pthread_t linoxs_cpu_thread;
void linoxs_block_irq_signals_this_thread(void);
int linoxs_timer_alarm_pending(void);
int linoxs_signals_pending(void);

/* vm.c: the HVF userspace backend. */
void linoxs_vm_kick(void);		/* bring a running vCPU back */
void linoxs_vm_as_destroy(int id);

/* signal.c: host SIGINT/SIGTERM/SIGHUP/SIGQUIT go to the guest once the
 * kernel asks (os_host_signal_fd); until then, and at the third SIGINT,
 * fatal(sig) runs. */
void linoxs_host_signals_init(void (*fatal)(int));

/* process.c: "quiet" on the kernel command line silences os_info, as in
 * os-Linux/util.c. */
extern int linoxs_quiet;

/* irq.c: started once by main before the kernel runs. */
int linoxs_irq_init(void);

/* vm.c: 1 while the vCPU runs */
int linoxs_vm_in_guest(void);

/* klog.c: SIGINFO prints the kernel's printk buffer (debugging aid) */
void linoxs_klog_init(const char *path, unsigned long base);

/* loader.c */
struct linoxs_image {
	unsigned long base;	/* start of the reserved range = image start */
	unsigned long image_end;	/* page-aligned end of the image (brk) */
	unsigned long top;	/* end of the reserved range */
	unsigned long entry;	/* address of linoxs_kernel_entry */
	unsigned long nrelocs;
};
int linoxs_load_kernel(const char *path, unsigned long reserve,
		       struct linoxs_image *out, char *err, int errlen);
extern struct linoxs_image linoxs_image;

#endif
