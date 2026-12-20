/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_FDT_H
#define RVA23_EFIBOOT_FDT_H

#include <stdint.h>

#define RVA23_FDT_MAX_HARTS 16

/* One /cpus/cpu@N node.  Strings point into the DTB, which stays valid for
 * the lifetime of the kernel (the bootloader copies it to loader-owned pages). */
typedef struct {
	uint64_t hart_id;        /* first cell of "reg" (big endian) */
	const char *status;      /* "okay" / "disabled" / ... or 0 */
	const char *mmu;         /* e.g. "riscv,sv57" or 0 */
	const char *isa;         /* per-hart riscv,isa or 0 */
	uint64_t isa_flags;      /* decoded RVA23_ISA_* flags */
} rva23_hart_info_t;

typedef struct {
	uint32_t cpu_count;	/* nodes whose name starts with "cpu@" */
	const char *isa;	/* NUL-terminated riscv,isa string */
	const char *mmu;	/* NUL-terminated mmu-type string */
	const char *model;	/* NUL-terminated model string */
	const char *compat;	/* NUL-terminated compatible string */
	uint64_t decoded_flags;	/* RVA23_ISA_* decoded from isa + isa-extensions */

	uint32_t hart_count;
	rva23_hart_info_t harts[RVA23_FDT_MAX_HARTS];
} rva23_fdt_info_t;

/* Returns 0 on success, -1 on malformed FDT. */
int rva23_fdt_parse(const void *fdt, rva23_fdt_info_t *out);

/* Decode riscv,isa (and riscv,isa-extensions, if present) into RVA23_ISA_* flags. */
uint64_t rva23_fdt_isa_flags(const rva23_fdt_info_t *info);

#endif /* RVA23_EFIBOOT_FDT_H */
