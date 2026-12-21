// SPDX-License-Identifier: GPL-2.0
/* Freestanding runtime for linoxs guest test programs (aarch64 Linux ABI). */
#ifndef RT_H
#define RT_H
typedef unsigned long size_t;
typedef unsigned long uintptr_t;
typedef unsigned long uint64_t;
typedef unsigned char uint8_t;

#define SYS_write 64
#define SYS_exit 93
#define SYS_exit_group 94
#define SYS_getppid 173
#define SYS_munmap 215
#define SYS_mmap 222
#define SYS_madvise 233

#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_PRIVATE 0x02
#define MAP_ANONYMOUS 0x20
#define MADV_DONTNEED 4
#define ENOSYS 38

static inline long sys6(long n, long a, long b, long c, long d, long e, long f)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	register long x5 __asm__("x5") = f;
	__asm__ volatile("svc #0"
			 : "+r"(x0)
			 : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
			 : "memory");
	return x0;
}
#define sys0(n) sys6(n, 0, 0, 0, 0, 0, 0)
#define sys1(n, a) sys6(n, (long)(a), 0, 0, 0, 0, 0)
#define sys3(n, a, b, c) sys6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)

void *memset(void *d, int c, size_t n);
void *memcpy(void *d, const void *s, size_t n);
size_t strlen(const char *s);
void puts_(const char *s);		/* no newline added */
void putu(unsigned long v);
void puthex(unsigned long v);
long atol_(const char *s);
__attribute__((noreturn)) void exit_(int code);
#endif
