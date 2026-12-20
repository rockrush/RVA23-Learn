/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * elfldr.c - load and run a freestanding ELF64 program from a mounted FS.
 *
 * Programs are linked at a fixed region (0x83000000..0x84000000) and use the
 * identity mapping already installed by the kernel, so no page-table changes
 * are needed.  A small API table (putc/printf) is passed as the entry argument.
 */
#include <stdint.h>
#include "../stdio.h"
#include "../fs/fs.h"
#include "elf_api.h"
#include "elf64.h"
#include "elfldr.h"

#define ELF_BUF_SIZE   (1u << 20)
#define ELF_LOAD_BASE  0x83000000UL
#define ELF_LOAD_LIMIT 0x84000000UL

static uint8_t elf_buf[ELF_BUF_SIZE]
	__attribute__((aligned(4096), section(".bss")));

static void elf_memset(void *p, uint8_t v, uint32_t n)
{
	uint8_t *b = (uint8_t *)p;
	for (uint32_t i = 0; i < n; i++)
		b[i] = v;
}

static void elf_memcpy(void *d, const void *s, uint32_t n)
{
	uint8_t *dst = (uint8_t *)d;
	const uint8_t *src = (const uint8_t *)s;
	for (uint32_t i = 0; i < n; i++)
		dst[i] = src[i];
}

int elf_exec(const char *path)
{
	elf64_ehdr_t *eh = (elf64_ehdr_t *)elf_buf;
	uint64_t entry, phoff;
	uint16_t phentsize, phnum;
	uint32_t size = 0;
	elf_api_t api;

	if (!path || !fs_current())
		return -1;

	api.putc = uart_putc;
	api.printf = printf;

	if (fs_read_file(fs_current(), path, elf_buf,
	                 sizeof(elf_buf), &size) != 0 ||
	    size < sizeof(*eh)) {
		printf("elf: cannot read %s\n", path);
		return -1;
	}

	if (eh->e_ident[0] != ELF_MAGIC0 || eh->e_ident[1] != ELF_MAGIC1 ||
	    eh->e_ident[2] != ELF_MAGIC2 || eh->e_ident[3] != ELF_MAGIC3 ||
	    eh->e_ident[4] != ELFCLASS64 || eh->e_ident[5] != ELFDATA2LSB ||
	    eh->e_ident[6] != EV_CURRENT || eh->e_machine != EM_RISCV ||
	    eh->e_type != ET_EXEC) {
		printf("elf: not a RISC-V ELF64 executable\n");
		return -1;
	}

	phentsize = eh->e_phentsize;
	phnum = eh->e_phnum;
	phoff = eh->e_phoff;
	entry = eh->e_entry;

	if (phentsize != sizeof(elf64_phdr_t) || !phnum ||
	    phoff + (uint64_t)phnum * phentsize > size) {
		printf("elf: bad program headers\n");
		return -1;
	}
	if (entry < ELF_LOAD_BASE || entry >= ELF_LOAD_LIMIT) {
		printf("elf: entry out of load region\n");
		return -1;
	}

	for (uint16_t i = 0; i < phnum; i++) {
		elf64_phdr_t *ph = (elf64_phdr_t *)(elf_buf + phoff +
		                                   i * phentsize);
		uint64_t vend;

		if (ph->p_type != PT_LOAD || !ph->p_memsz)
			continue;
		vend = ph->p_vaddr + ph->p_memsz;
		if (ph->p_vaddr < ELF_LOAD_BASE || vend > ELF_LOAD_LIMIT ||
		    ph->p_filesz > ph->p_memsz ||
		    ph->p_offset + ph->p_filesz > size) {
			printf("elf: bad PT_LOAD segment %u\n", i);
			return -1;
		}
		elf_memcpy((void *)(uintptr_t)ph->p_vaddr,
		           elf_buf + ph->p_offset, (uint32_t)ph->p_filesz);
		elf_memset((void *)(uintptr_t)(ph->p_vaddr + ph->p_filesz), 0,
		           (uint32_t)(ph->p_memsz - ph->p_filesz));
	}

	__asm__ volatile ("fence rw, rw" ::: "memory");
	__asm__ volatile ("fence.i" ::: "memory");

	return ((elf_entry_t)(uintptr_t)entry)(&api);
}
