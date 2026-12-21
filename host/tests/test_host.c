// SPDX-License-Identifier: GPL-2.0
/*
 * The Darwin host layer without the kernel: a mock upcall table stands in
 * for it, and each check drives the same downcalls the kernel would.
 *
 *  - errno and signal numbers cross as Linux values;
 *  - the physmem file can be mapped twice inside a reservation (UML's
 *    physmem + vmalloc aliasing) at 16K granularity, and unmapping keeps
 *    the range reserved;
 *  - an fd made ready raises SIGIO on the kernel's thread through the
 *    kqueue and irq thread, and the handler finds it with a zero-timeout
 *    "epoll_wait";
 *  - an interrupt that arrives while interrupts are off is held and replayed
 *    by unblock_signals;
 *  - the one-shot timer raises the timer interrupt, and idle sleep wakes
 *    for it.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>

#include "../os-darwin/internal.h"

static int failures;

#define CHECK(cond, ...) do {						\
	if (cond) {							\
		printf("PASS  ");					\
	} else {							\
		printf("FAIL  ");					\
		failures++;						\
	}								\
	printf(__VA_ARGS__);						\
	printf("\n");							\
} while (0)

/* ---- mock kernel ---- */

static volatile int sigio_calls, sigio_events, timer_calls;
static void *sigio_data_seen;

static void m_block_trace(void) { block_signals(); }
static void m_unblock_trace(void) { unblock_signals(); }
static void m_nop(void) { }
static int m_need_resched(void) { return 0; }
static void __attribute__((noreturn)) m_panic(const char *msg) { fprintf(stderr, "panic: %s\n", msg); abort(); }

static void m_sigio(int sig, struct siginfo *si, struct uml_pt_regs *r, void *mc)
{
	(void)si; (void)r; (void)mc;
	if (sig != LINUX_SIGIO)
		return;
	sigio_calls++;
	int n = os_waiting_for_events_epoll();
	for (int i = 0; i < n; i++) {
		if (os_epoll_triggered(i, os_event_mask(IRQ_READ))) {
			sigio_events++;
			sigio_data_seen = os_epoll_get_data_pointer(i);
		}
	}
}

static void m_timer(int sig, struct siginfo *si, struct uml_pt_regs *r)
{
	(void)si; (void)r;
	if (sig == LINUX_SIGALRM)
		timer_calls++;
}

static struct linoxs_upcalls mock = {
	.version = LINOXS_HOSTABI_VERSION,
	.block_signals_trace = m_block_trace,
	.unblock_signals_trace = m_unblock_trace,
	.um_trace_signals_on = m_nop,
	.um_trace_signals_off = m_nop,
	.uml_need_resched = m_need_resched,
	.panic_str = m_panic,
	.sigio_handler = m_sigio,
	.timer_handler = m_timer,
};

static void wait_for(volatile int *v, int want, int ms)
{
	for (int i = 0; i < ms && *v < want; i++) {
		struct timespec ts = { 0, 1000000 };
		nanosleep(&ts, NULL);
	}
}

/* ---- checks ---- */

static void check_files(void)
{
	char path[] = "/tmp/linoxs-test-XXXXXX", buf[16];
	int fd = mkstemp(path), fds[2];
	struct uml_stat st;

	CHECK(os_open_file("/nonexistent/x", (struct openflags){ .r = 1 }, 0) == -2,
	      "open of a missing file returns -ENOENT (Linux 2)");
	CHECK(os_pwrite_file(fd, "hello", 5, 3) == 5 &&
	      os_pread_file(fd, buf, 5, 3) == 5 && !memcmp(buf, "hello", 5),
	      "pwrite/pread round trip");
	CHECK(os_stat_fd(fd, &st) == 0 && st.ust_size == 8,
	      "fstat size %llu", st.ust_size);
	close(fd);
	unlink(path);

	CHECK(os_pipe(fds, 1, 1) == 0 && os_set_fd_block(fds[0], 0) == 0 &&
	      os_read_file(fds[0], buf, 1) == -11,
	      "non-blocking read of an empty socket returns -EAGAIN (Linux 11, Darwin 35)");
	close(fds[0]);
	close(fds[1]);
}

static void check_signal_numbers(void)
{
	CHECK(linoxs_sig_to_darwin(LINUX_SIGIO) == SIGIO && SIGIO == 23,
	      "Linux SIGIO 29 is Darwin %d", linoxs_sig_to_darwin(LINUX_SIGIO));
	CHECK(linoxs_sig_from_darwin(SIGCHLD) == LINUX_SIGCHLD &&
	      linoxs_sig_from_darwin(SIGUSR1) == LINUX_SIGUSR1 &&
	      linoxs_sig_from_darwin(SIGBUS) == LINUX_SIGBUS,
	      "Darwin SIGCHLD/SIGUSR1/SIGBUS map back to Linux 17/10/7");
	int ok = 1;
	for (int s = 1; s < 32; s++) {
		int d = linoxs_sig_to_darwin(s);
		if (d && linoxs_sig_from_darwin(d) != s)
			ok = 0;
	}
	CHECK(ok, "signal map round-trips");
}

static void check_memory(void)
{
	const unsigned long page = 16384, len = 64 * page;
	int fd = create_mem_file(len);
	char *res = mmap(NULL, 4 * len, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	char *a = res, *b = res + 2 * len;

	CHECK(fd >= 0, "create_mem_file -> fd %d", fd);
	CHECK(os_map_memory(a, fd, 0, len, 1, 1, 0) == 0 &&
	      os_map_memory(b + page, fd, 5 * page, page, 1, 1, 0) == 0,
	      "map the file twice (physmem and a vmalloc alias)");
	strcpy(a + 5 * page, "aliased");
	CHECK(!strcmp(b + page, "aliased"), "a write through one mapping shows in the other");
	CHECK(os_protect_memory(b + page, page, 1, 0, 0) == 0, "mprotect read-only");
	CHECK(os_unmap_memory(a, len) == 0, "unmap");
	void *probe = mmap(a, page, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
	CHECK(probe != a, "the unmapped range stays reserved (a hint there is not honoured)");
	if (probe != MAP_FAILED)
		munmap(probe, page);
	CHECK(!strcmp(b + page, "aliased"), "the alias survives unmapping the other view");
	munmap(res, 4 * len);
	close(fd);
}

static void check_sigio(void)
{
	int fds[2];
	static int token;

	CHECK(os_setup_epoll() >= 0, "os_setup_epoll");
	os_pipe(fds, 1, 1);
	os_set_fd_async(fds[0]);
	CHECK(os_add_epoll_fd(os_event_mask(IRQ_READ), fds[0], &token) == 0,
	      "register an fd for IRQ_READ");

	set_handler(LINUX_SIGIO);
	unblock_signals();

	write(fds[1], "x", 1);
	wait_for(&sigio_calls, 1, 2000);
	CHECK(sigio_calls >= 1 && sigio_events >= 1 && sigio_data_seen == &token,
	      "ready fd -> SIGIO on the kernel thread -> handler found it "
	      "(%d calls, %d events)", sigio_calls, sigio_events);

	/* Interrupts off: the SIGIO is held, then replayed. */
	char c;
	read(fds[0], &c, 1);
	int before = sigio_calls;
	block_signals();
	write(fds[1], "y", 1);
	struct timespec ts = { 0, 100 * 1000000 };
	nanosleep(&ts, NULL);
	CHECK(sigio_calls == before && linoxs_signals_pending(),
	      "with interrupts off the SIGIO is held pending");
	unblock_signals();
	CHECK(sigio_calls == before + 1 && !linoxs_signals_pending(),
	      "unblock_signals replays it");

	os_del_epoll_fd(fds[0]);
	close(fds[0]);
	close(fds[1]);
}

static void check_timer(void)
{
	long long t0, t1;

	timer_set_signal_handler();
	CHECK(os_timer_create() == 0, "the timer thread starts");
	unblock_signals();
	t0 = os_nsecs();
	os_timer_one_shot(0, 20 * 1000000ULL);
	wait_for(&timer_calls, 1, 1000);
	t1 = os_nsecs();
	CHECK(timer_calls == 1, "one-shot timer raised one timer interrupt after %.1f ms",
	      (t1 - t0) / 1e6);

	/* Idle: interrupts off, sleep until the timer. */
	block_signals();
	t0 = os_nsecs();
	os_timer_one_shot(0, 30 * 1000000ULL);
	os_idle_sleep();
	t1 = os_nsecs();
	CHECK(t1 - t0 >= 25 * 1000000LL && linoxs_timer_alarm_pending(),
	      "idle sleep slept %.1f ms and woke with the alarm pending",
	      (t1 - t0) / 1e6);
	unblock_signals();
	CHECK(timer_calls == 2, "the pending alarm runs on unblock");
	os_timer_disable(0);
}

int main(void)
{
	linoxs_up = &mock;
	linoxs_smp_init();
	if (linoxs_irq_init())
		return 1;

	check_files();
	check_signal_numbers();
	check_memory();
	check_sigio();
	check_timer();

	printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
