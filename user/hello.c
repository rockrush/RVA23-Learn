/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * hello.c - freestanding ELF64 guest program for the RVA23 test kernel.
 *
 * Linked at 0x83000000 with its entry point set to main.  The kernel loader
 * calls main with a small API table; no libc or syscalls are used.
 */
#include "../kernel/elfldr/elf_api.h"

int main(const elf_api_t *api)
{
	api->printf("\n---------------- ELF64 guest program ----------------\n");
	api->printf("Hello from a freestanding RISC-V ELF64 program!\n");
	api->printf("Running in S-mode with Sv57 identity paging.\n");
	api->printf("Arithmetic check: 6 * 7 = %d\n", 6 * 7);
	api->printf("-----------------------------------------------------\n");
	return 42;                 /* exit status printed by the shell */
}
