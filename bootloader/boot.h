/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * boot.h - handoff protocol between the RVA23 EFI bootloader and the kernel.
 *
 * The bootloader passes:
 *   a0 = physical address of rva23_boot_info_t
 *   a1 = physical address of the top of the BSP stack
 *
 * All addresses are PHYSICAL.  The bootloader switches to Sv57 with a
 * 0..512GB identity mapping before jumping, so virtual == physical for
 * every address in this structure.
 */
#ifndef RVA23_EFIBOOT_BOOT_H
#define RVA23_EFIBOOT_BOOT_H

#include <stdint.h>

#define RVA23_BOOT_MAGIC	0x5241563233535635ULL	/* "RVA23SV5" */
#define RVA23_BOOT_VERSION	1U

/* Decoded riscv,isa / riscv,isa-extensions flags (from FDT). */
#define RVA23_ISA_M	(1ULL << 0)
#define RVA23_ISA_A	(1ULL << 1)
#define RVA23_ISA_F	(1ULL << 2)
#define RVA23_ISA_D	(1ULL << 3)
#define RVA23_ISA_C	(1ULL << 4)
#define RVA23_ISA_V	(1ULL << 5)
#define RVA23_ISA_ZBA	(1ULL << 6)
#define RVA23_ISA_ZBB	(1ULL << 7)
#define RVA23_ISA_ZBS	(1ULL << 8)
#define RVA23_ISA_ZICSR	(1ULL << 9)
#define RVA23_ISA_ZIFENCE	(1ULL << 10)
#define RVA23_ISA_SV57	(1ULL << 11)

#define RVA23_MAX_GOP        8
#define RVA23_MAX_GOP_MODES  32

typedef struct {
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t format;
} rva23_gop_mode_t;

typedef struct {
	uint32_t current_mode;
	uint32_t mode_count;
	uint32_t current_width;
	uint32_t current_height;
	uint32_t current_pitch;
	uint32_t current_format;
	rva23_gop_mode_t modes[RVA23_MAX_GOP_MODES];
} rva23_gop_info_t;

typedef struct {
	uint64_t magic;			/* RVA23_BOOT_MAGIC */
	uint32_t version;		/* RVA23_BOOT_VERSION */
	uint32_t size;			/* sizeof(rva23_boot_info_t) */
	uint64_t satp;			/* Sv57 satp value installed by loader */
	uint64_t hart_id;		/* BSP hart id (from FDT / MP services) */
	uint64_t cpu_count;		/* number of harts described by FDT */
	uint64_t kernel_entry;		/* ELF e_entry */
	uint64_t kernel_stack_top;	/* also passed in a1 */

	uint64_t memory_map;		/* phys addr of copied EFI memory map */
	uint64_t memory_map_size;	/* bytes */
	uint64_t memory_descriptor_size;/* bytes per descriptor */
	uint64_t memory_map_key;	/* key used for ExitBootServices */

	uint64_t fdt_addr;		/* phys addr of DTB from EFI config table */
	uint64_t isa_flags;		/* decoded RVA23_ISA_* flags */

	/* Optional EFI Graphics Output framebuffer (all zero if unavailable). */
	uint64_t fb_base;
	uint64_t fb_size;
	uint32_t fb_width;
	uint32_t fb_height;
	uint32_t fb_pitch;
	uint32_t fb_bpp;
	uint32_t fb_format;	/* EFI_GRAPHICS_PIXEL_FORMAT (0=RGB, 1=BGR) */

	/* All GOP outputs and their supported modes, enumerated by the loader. */
	uint32_t gop_count;
	rva23_gop_info_t gop[RVA23_MAX_GOP];

	uint64_t reserved[4];
} rva23_boot_info_t;

/* Values used by both sides for the Sv57 identity map. */
#define RVA23_SV57_MODE		10ULL
#define RVA23_PTE_V		(1ULL << 0)
#define RVA23_PTE_R		(1ULL << 1)
#define RVA23_PTE_W		(1ULL << 2)
#define RVA23_PTE_X		(1ULL << 3)
#define RVA23_PTE_PS		(1ULL << 7)
#define RVA23_PTE_G		(1ULL << 5)
#define RVA23_PTE_A		(1ULL << 6)
#define RVA23_PTE_U		(1ULL << 3)
#define RVA23_PTE_D		(1ULL << 7)   /* leaf: dirty (same bit as PS) */

#endif /* RVA23_EFIBOOT_BOOT_H */
