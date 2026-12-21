// SPDX-License-Identifier: GPL-2.0
/* Constructs the Linux kernel relies on everywhere, compiled for Mach-O to
 * see which the Apple toolchain rejects (spike 2.1, option b). */
typedef int (*initcall_t)(void);
static int my_init(void) { return 0; }

/* include/linux/init.h: __define_initcall puts a pointer in .initcallN.init */
static initcall_t __initcall_my_init6 __attribute__((used, section(".initcall6.init"))) = my_init;

/* __init / __initdata section placement */
__attribute__((section(".init.text"))) int boot_only(void) { return 1; }

/* asm with ELF section directives, as in asm/asm-extable.h, jump labels, bug tables */
void extable_like(void)
{
	asm volatile("1: nop\n"
		     ".pushsection __ex_table, \"a\"\n"
		     ".balign 4\n"
		     ".long 1b - .\n"
		     ".popsection\n");
}

/* .type / .size as in SYM_FUNC_START */
asm(".globl asm_func\n.type asm_func, %function\nasm_func: ret\n.size asm_func, .-asm_func\n");

/* linker-script symbols bracketing a section */
extern initcall_t __initcall6_start[], __initcall6_end[];
int count_initcalls(void) { return (int)(__initcall6_end - __initcall6_start); }
