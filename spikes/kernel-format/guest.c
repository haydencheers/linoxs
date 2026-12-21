// SPDX-License-Identifier: GPL-2.0
/*
 * The ELF side of spike 2.1: stands in for the UML kernel. Freestanding,
 * static-pie, -ffixed-x18, no libc. Exercises what UML needs from its host:
 * calls into the host, its own setjmp/longjmp thread switching on its own
 * stacks, a timer signal handled in guest code, escaping a signal handler
 * with longjmp, a fault handler, and running on another host thread.
 */
#include "hostcall.h"

static const struct hostcalls *H;

/* The compiler may emit calls to these even in freestanding code. */
void *memset(void *d, int c, unsigned long n)
{
	unsigned char *p = d;
	while (n--) *p++ = (unsigned char)c;
	return d;
}
void *memcpy(void *d, const void *s, unsigned long n)
{
	unsigned char *p = d; const unsigned char *q = s;
	while (n--) *p++ = *q++;
	return d;
}

/* ---- tiny output, no varargs ---- */
static unsigned long slen(const char *s) { unsigned long n = 0; while (s[n]) n++; return n; }
static void puts_(const char *s) { H->write(1, s, slen(s)); }
static void putnum(unsigned long v)
{
	char b[24]; int i = 23; b[i] = 0;
	do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
	puts_(b + i);
}
static int failures;
static void check(int ok, const char *what)
{
	puts_(ok ? "PASS " : "FAIL "); puts_(what); puts_("\n");
	if (!ok) failures++;
}

/* ---- setjmp/longjmp, AAPCS64 callee-saved set, as UML's setjmp_aarch64.S ---- */
typedef unsigned long jmpbuf[22];
int g_setjmp(jmpbuf b);
void g_longjmp(jmpbuf b, int v) __attribute__((noreturn));
asm(".text\n"
    ".globl g_setjmp\n.type g_setjmp,%function\ng_setjmp:\n"
    " stp x19,x20,[x0,#0]\n stp x21,x22,[x0,#16]\n stp x23,x24,[x0,#32]\n"
    " stp x25,x26,[x0,#48]\n stp x27,x28,[x0,#64]\n stp x29,x30,[x0,#80]\n"
    " mov x2,sp\n str x2,[x0,#96]\n"
    " stp d8,d9,[x0,#104]\n stp d10,d11,[x0,#120]\n stp d12,d13,[x0,#136]\n stp d14,d15,[x0,#152]\n"
    " mov w0,#0\n ret\n.size g_setjmp,.-g_setjmp\n"
    ".globl g_longjmp\n.type g_longjmp,%function\ng_longjmp:\n"
    " ldp x19,x20,[x0,#0]\n ldp x21,x22,[x0,#16]\n ldp x23,x24,[x0,#32]\n"
    " ldp x25,x26,[x0,#48]\n ldp x27,x28,[x0,#64]\n ldp x29,x30,[x0,#80]\n"
    " ldr x2,[x0,#96]\n mov sp,x2\n"
    " ldp d8,d9,[x0,#104]\n ldp d10,d11,[x0,#120]\n ldp d12,d13,[x0,#136]\n ldp d14,d15,[x0,#152]\n"
    " cmp w1,#0\n csinc w0,w1,wzr,ne\n ret\n.size g_longjmp,.-g_longjmp\n");

/* ---- test 1: kernel-thread switching on guest-owned stacks ---- */
static jmpbuf main_ctx, thr_ctx;
static int pingpong;
static void thread_body(void) __attribute__((noreturn));
static void thread_body(void)
{
	for (;;) {
		pingpong++;
		if (g_setjmp(thr_ctx) == 0)
			g_longjmp(main_ctx, 1);
	}
}
static void test_switch(void)
{
	unsigned long *stack = H->map_anon(64 * 1024, 3);
	for (int i = 0; i < 22; i++) thr_ctx[i] = 0;
	thr_ctx[11] = (unsigned long)thread_body;             /* x30 */
	thr_ctx[12] = (unsigned long)stack + 64 * 1024 - 64;  /* sp */
	int rounds = 0;
	while (rounds < 1000) {
		if (g_setjmp(main_ctx) == 0)
			g_longjmp(thr_ctx, 1);
		rounds++;
	}
	check(pingpong == 1000, "1000 switches to and from a guest stack");
}

/* ---- tests 2-4: signals ---- */
static volatile unsigned long ticks, segvs, last_fault;
static jmpbuf escape;
static volatile int escape_armed;

/* A load that may fault, with a fixup, as copy_from_user is in the kernel. */
long probe_read(const unsigned long *p);
long probe_fixup(void);
asm(".text\n"
    ".globl probe_read\n.type probe_read,%function\nprobe_read:\n"
    " ldr x0,[x0]\n ret\n.size probe_read,.-probe_read\n"
    ".globl probe_fixup\n.type probe_fixup,%function\nprobe_fixup:\n"
    " mov x0,#-14\n ret\n.size probe_fixup,.-probe_fixup\n");
static volatile int fixups;

static void on_signal(struct host_sigctx *c)
{
	if (c->sig == 14) {           /* SIGALRM */
		ticks++;
		if (escape_armed && ticks >= 20) {
			escape_armed = 0;
			g_longjmp(escape, 1); /* UML switches threads from handlers */
		}
	} else if (c->pc == (unsigned long)probe_read) {
		fixups++;                 /* resume at the fixup, no longjmp */
		c->pc = (unsigned long)probe_fixup;
	} else {                      /* SIGSEGV / SIGBUS */
		segvs++;
		last_fault = c->fault_addr;
		g_longjmp(escape, 2);
	}
}

static void test_timer_and_escape(void)
{
	H->set_sig_handler(on_signal);
	escape_armed = 1;
	long t0 = H->now_ns();
	if (g_setjmp(escape) == 0) {
		H->set_timer_ns(1000000);   /* 1 ms */
		volatile unsigned long spin = 0;
		while (H->now_ns() - t0 < 2000000000L)
			spin++;             /* guest code interrupted by host SIGALRM */
		check(0, "escaped the timer loop by longjmp within 2 s");
	} else {
		H->set_timer_ns(0);
		H->unblock_signals();
		check(1, "escaped the timer loop by longjmp from a handler");
	}
	check(ticks >= 20, "timer ticks reached the guest handler");
	unsigned long before = ticks;
	H->set_timer_ns(1000000);
	long t1 = H->now_ns();
	while (H->now_ns() - t1 < 50000000L) {}
	H->set_timer_ns(0);
	check(ticks > before, "signals still delivered after the escape (mask restored)");
}

static void test_fault(void)
{
	volatile unsigned long *p = H->map_anon(16384, 0); /* PROT_NONE */
	if (g_setjmp(escape) == 0) {
		(void)*p;
		check(0, "read of PROT_NONE page faulted");
	} else {
		H->unblock_signals();
		check(segvs == 1 && last_fault == (unsigned long)p,
		      "fault reached the guest with the right address");
	}
}

static void test_fixup(void)
{
	unsigned long *bad = H->map_anon(16384, 0);
	unsigned long ok = 1234;
	long a = probe_read(&ok);
	long b = probe_read(bad);
	check(a == 1234 && b == -14 && fixups == 1,
	      "fault resumed at a fixup address written into the signal context");
}

/* ---- test 5: guest code on another host thread ---- */
static long on_thread(void *arg)
{
	unsigned long *v = arg;
	*v = 42;
	puts_("  (guest code running on a second host thread)\n");
	return 7;
}
static void test_thread(void)
{
	unsigned long v = 0;
	long r = H->run_on_thread(on_thread, &v);
	check(r == 7 && v == 42, "guest function ran on a new host thread");
}

/* ---- test 6: relocated data pointers ---- */
/* volatile: forces loads of stored pointers, which need relocations */
static const char *volatile table[] = { "relocated ", "pointers ", "work" };
static void (*volatile fnptr)(const char *) = 0;
static void test_relocs(void)
{
	puts_("  ");
	for (int i = 0; i < 3; i++) puts_(table[i]);
	puts_("\n");
	check(table[2][0] == 'w', "relocated data pointers are correct");
	fnptr = puts_;
	fnptr("  (call through a stored function pointer)\n");
}

long guest_main(const struct hostcalls *h)
{
	H = h;
	if (h->version != HOSTCALL_VERSION)
		return 100;
	puts_("hello from the ELF guest\n");
	test_relocs();
	test_switch();
	test_timer_and_escape();
	test_fault();
	test_fixup();
	test_thread();
	puts_("ticks: "); putnum(ticks); puts_("\n");
	return failures;
}
