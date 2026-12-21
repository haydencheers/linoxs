// SPDX-License-Identifier: GPL-2.0
/*
 * Kernel types the macOS host layer needs, with the exact layout the UML
 * kernel uses (zalexdev/linux-um-arm64 32e5e10b, ARCH=um SUBARCH=arm64).
 * Host side only: the kernel has its own definitions, so a layout change
 * there must be mirrored here. The _Static_asserts catch drift in this file;
 * tools/hostabi checks the values against the kernel build.
 *
 * Sources:
 *   struct uml_stat, struct openflags, OS_*  arch/um/include/shared/os.h
 *   enum um_irq_type                         arch/um/include/shared/irq_user.h
 *   struct faultinfo                         arch/arm64/um/shared/sysdep/faultinfo.h
 *   struct uml_pt_regs                       arch/arm64/um/shared/sysdep/ptrace.h
 *   HOST_*, UM_MAX_REG_NR                    include/generated/user_constants.h
 *   struct linux_siginfo                     include/uapi/asm-generic/siginfo.h
 */
#ifndef LINOXS_UM_TYPES_H
#define LINOXS_UM_TYPES_H

#include <stddef.h>

/* ---- os.h ---- */
#define OS_TYPE_FILE		1
#define OS_TYPE_DIR		2
#define OS_TYPE_SYMLINK		3
#define OS_TYPE_CHARDEV		4
#define OS_TYPE_BLOCKDEV	5
#define OS_TYPE_FIFO		6
#define OS_TYPE_SOCK		7

#define OS_ACC_F_OK	0
#define OS_ACC_X_OK	1
#define OS_ACC_W_OK	2
#define OS_ACC_R_OK	4
#define OS_ACC_RW_OK	(OS_ACC_W_OK | OS_ACC_R_OK)

#define OS_SENDMSG_MAX_FDS 8

struct uml_stat {
	int                ust_dev;
	unsigned long long ust_ino;
	int                ust_mode;
	int                ust_nlink;
	int                ust_uid;
	int                ust_gid;
	unsigned long long ust_size;
	int                ust_blksize;
	unsigned long long ust_blocks;
	unsigned long      ust_atime;
	unsigned long      ust_mtime;
	unsigned long      ust_ctime;
};

struct openflags {
	unsigned int r : 1;
	unsigned int w : 1;
	unsigned int s : 1;	/* O_SYNC */
	unsigned int c : 1;	/* O_CREAT */
	unsigned int t : 1;	/* O_TRUNC */
	unsigned int a : 1;	/* O_APPEND */
	unsigned int e : 1;	/* O_EXCL */
	unsigned int cl : 1;	/* FD_CLOEXEC */
};

/* ---- irq_user.h ---- */
enum um_irq_type {
	IRQ_READ,
	IRQ_WRITE,
	NUM_IRQ_TYPES,
};

/* ---- arm64 registers (generated/user_constants.h) ---- */
#define HOST_X0		0
#define HOST_X29	29
#define HOST_X30	30
#define HOST_SP		31
#define HOST_PC		32
#define HOST_PSTATE	33
#define HOST_ORIG_X0	34
#define HOST_SYSCALL_NR	35
#define HOST_TLS	36
#define UM_MAX_REG_NR	37
#define UM_FRAME_SIZE	272

struct faultinfo {
	int is_write;
	unsigned long addr;
	unsigned int esr;
};

struct uml_pt_regs {
	unsigned long gp[UM_MAX_REG_NR];
	struct faultinfo faultinfo;
	long syscall;
	int is_user;
	unsigned long fp[];	/* dynamically sized FP state */
};

/* ---- Linux siginfo, as the kernel's handlers read it ---- */
struct linux_siginfo {
	int si_signo;
	int si_errno;
	int si_code;
	int _pad0;
	union {
		void *si_addr;		/* SIGSEGV, SIGBUS, SIGILL, SIGFPE */
		int _pad[28];
	} _sifields;
};

/* Linux signal numbers the kernel's handlers are called with. Darwin numbers
 * differ (SIGBUS 10 vs 7, SIGUSR1 30 vs 10, SIGCHLD 20 vs 17, SIGIO 23 vs 29,
 * SIGWINCH 28 is the same), so the host translates before every upcall. */
#define LINUX_SIGILL	4
#define LINUX_SIGTRAP	5
#define LINUX_SIGBUS	7
#define LINUX_SIGFPE	8
#define LINUX_SIGUSR1	10
#define LINUX_SIGUSR2	12
#define LINUX_SIGSEGV	11
#define LINUX_SIGALRM	14
#define LINUX_SIGCHLD	17
#define LINUX_SIGWINCH	28
#define LINUX_SIGIO	29

_Static_assert(sizeof(struct uml_stat) == 80, "uml_stat layout");
_Static_assert(offsetof(struct uml_stat, ust_size) == 32, "uml_stat layout");
_Static_assert(sizeof(struct openflags) == 4, "openflags layout");
_Static_assert(sizeof(struct faultinfo) == 24, "faultinfo layout");
_Static_assert(offsetof(struct uml_pt_regs, faultinfo) == 8 * UM_MAX_REG_NR, "uml_pt_regs layout");
_Static_assert(offsetof(struct uml_pt_regs, fp) == 8 * UM_MAX_REG_NR + 24 + 8 + 8, "uml_pt_regs layout");
_Static_assert(sizeof(struct linux_siginfo) == 128, "siginfo layout");
_Static_assert(offsetof(struct linux_siginfo, _sifields) == 16, "siginfo layout");


/* fs/hostfs/hostfs.h (kernel types spelled out: uid_t/gid_t are 32-bit,
 * loff_t 64-bit). kernel/overlay/arch/um/os-linoxs/layout.c asserts the
 * same offsets on the kernel side. */
struct hostfs_timespec {
	long long tv_sec;
	long long tv_nsec;
};

struct hostfs_iattr {
	unsigned int ia_valid;		/* Linux ATTR_* bits */
	unsigned short ia_mode;
	unsigned int ia_uid;
	unsigned int ia_gid;
	long long ia_size;
	struct hostfs_timespec ia_atime;
	struct hostfs_timespec ia_mtime;
	struct hostfs_timespec ia_ctime;
};

struct hostfs_stat {
	unsigned long long ino;
	unsigned int mode;
	unsigned int nlink;
	unsigned int uid;
	unsigned int gid;
	unsigned long long size;
	struct hostfs_timespec atime, mtime, ctime, btime;
	unsigned int blksize;
	unsigned long long blocks;
	struct {
		unsigned int maj;
		unsigned int min;
	} rdev, dev;
};

#define LINUX_ATTR_MODE		(1 << 0)
#define LINUX_ATTR_UID		(1 << 1)
#define LINUX_ATTR_GID		(1 << 2)
#define LINUX_ATTR_SIZE		(1 << 3)
#define LINUX_ATTR_ATIME	(1 << 4)
#define LINUX_ATTR_MTIME	(1 << 5)
#define LINUX_ATTR_ATIME_SET	(1 << 7)
#define LINUX_ATTR_MTIME_SET	(1 << 8)
#define LINUX_RENAME_NOREPLACE	(1 << 0)
#define LINUX_RENAME_EXCHANGE	(1 << 1)

_Static_assert(sizeof(struct hostfs_iattr) == 72, "hostfs_iattr layout");
_Static_assert(offsetof(struct hostfs_iattr, ia_size) == 16, "hostfs_iattr layout");
_Static_assert(sizeof(struct hostfs_stat) == 128, "hostfs_stat layout");
_Static_assert(offsetof(struct hostfs_stat, blksize) == 96, "hostfs_stat layout");
_Static_assert(offsetof(struct hostfs_stat, dev) == 120, "hostfs_stat layout");

#endif
