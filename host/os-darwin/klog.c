// SPDX-License-Identifier: GPL-2.0
/*
 * Debugging aid: SIGINFO (^T on a Mac terminal) prints the readable text
 * of the kernel's printk buffer to stderr, so a kernel that hangs or
 * panics before its console exists can still say why. The buffer's
 * address comes from the image's ELF symbol table (__log_buf).
 *
 * The output is the text runs of the ring buffer's records, oldest
 * first where the ring has not wrapped; good enough to read a panic.
 */
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "internal.h"

/* ELF64 (macOS has no <elf.h>) */
typedef struct {
	unsigned char e_ident[16];
	uint16_t e_type, e_machine;
	uint32_t e_version;
	uint64_t e_entry, e_phoff, e_shoff;
	uint32_t e_flags;
	uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} Elf64_Ehdr;
typedef struct {
	uint32_t sh_name, sh_type;
	uint64_t sh_flags, sh_addr, sh_offset, sh_size;
	uint32_t sh_link, sh_info;
	uint64_t sh_addralign, sh_entsize;
} Elf64_Shdr;
typedef struct {
	uint32_t st_name;
	unsigned char st_info, st_other;
	uint16_t st_shndx;
	uint64_t st_value, st_size;
} Elf64_Sym;
#define SHT_SYMTAB 2

static const char *logbuf;
static unsigned long logbuf_len;

static void dump(int sig)
{
	char out[4096];
	size_t n = 0, run = 0;

	(void)sig;
	if (!logbuf)
		return;
	(void)!write(2, "\n--- kernel log (linoxs, SIGINFO) ---\n", 38);
	for (unsigned long i = 0; i < logbuf_len; i++) {
		char c = logbuf[i];
		int printable = (c >= 0x20 && c < 0x7f) || c == '\t';

		if (printable) {
			out[n++] = c;
			run++;
		} else {
			/* keep runs of 4+ characters, one per line */
			if (run >= 4)
				out[n++] = '\n';
			else
				n -= run;
			run = 0;
		}
		if (n > sizeof(out) - 2) {
			(void)!write(2, out, n);
			n = 0;
			run = 0;
		}
	}
	(void)!write(2, out, n);
	(void)!write(2, "\n--- end ---\n", 13);
}

/* Find __log_buf in the image file's .symtab; the image is loaded at
 * image->base with link address 0 (static-pie). */
void linoxs_klog_init(const char *path, unsigned long base)
{
	struct stat st;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	const unsigned char *f;

	if (fd < 0 || fstat(fd, &st))
		goto out;
	f = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (f == MAP_FAILED)
		goto out;
	const Elf64_Ehdr *eh = (const void *)f;
	const Elf64_Shdr *sh = (const void *)(f + eh->e_shoff);
	for (int i = 0; i < eh->e_shnum; i++) {
		if (sh[i].sh_type != SHT_SYMTAB)
			continue;
		const Elf64_Sym *sym = (const void *)(f + sh[i].sh_offset);
		const char *str = (const char *)(f + sh[sh[i].sh_link].sh_offset);
		for (size_t k = 0; k < sh[i].sh_size / sizeof(*sym); k++) {
			if (!strcmp(str + sym[k].st_name, "__log_buf")) {
				logbuf = (const char *)(base + sym[k].st_value);
				logbuf_len = sym[k].st_size;
			}
		}
	}
	munmap((void *)f, (size_t)st.st_size);
	if (logbuf) {
		struct sigaction sa = { 0 };
		sa.sa_handler = dump;
		sigemptyset(&sa.sa_mask);
		sigaction(SIGINFO, &sa, NULL);
	}
out:
	if (fd >= 0)
		close(fd);
}
