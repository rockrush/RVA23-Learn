/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * ABI shared between the kernel ELF loader and guest programs.
 * Guest programs receive a pointer to this table as their only argument.
 */
#ifndef RVA23_EFILDR_ELF_API_H
#define RVA23_EFILDR_ELF_API_H

typedef struct elf_api {
	void (*putc)(char c);
	void (*printf)(const char *fmt, ...);
} elf_api_t;

typedef int (*elf_entry_t)(const elf_api_t *api);

#endif /* RVA23_EFILDR_ELF_API_H */
