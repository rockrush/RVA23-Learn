/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_MM_H
#define RVA23_EFIBOOT_MM_H

#include <stdint.h>
#include "../bootloader/boot.h"

/* Initialise an independent Sv57 root with a 0..512GB identity mapping and
 * install it into satp.  Call once, before using the other functions. */
int mm_init(const rva23_boot_info_t *bi);

/* Map size bytes (multiple of 4KB) from physical to virtual with 4KB pages.
 * flags are the low PTE bits, e.g. RVA23_PTE_R|RVA23_PTE_W|RVA23_PTE_X. */
int mm_map(uint64_t vaddr, uint64_t paddr, uint64_t size, uint64_t flags);

/* Unmap a virtual range (4KB granularity). */
int mm_unmap(uint64_t vaddr, uint64_t size);

/* Walk the page tables; returns 0 if unmapped, otherwise the leaf PTE flags
 * and (optionally) the translated physical address. */
uint64_t mm_translate(uint64_t vaddr, uint64_t *paddr_out);

/* Print the five-level PTE chain for vaddr (diagnostics). */
void mm_dump(uint64_t vaddr);

/* Root page table physical address and page-pool usage. */
uint64_t mm_root(void);
uint32_t mm_pages_used(void);
uint64_t mm_demo_paddr(void);   /* a spare 4KB page for map/unmap demos */

/* General 4KB page allocator backing the slab allocator. */
void *mm_page_alloc(void);
void mm_page_free(void *page);
uint32_t mm_page_used(void);

#endif /* RVA23_EFIBOOT_MM_H */
