/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mm.c - simple Sv57 page-table manager for the RVA23 test kernel.
 *
 * Builds an independent five-level root table with a 1GB-granularity identity
 * map for 0..512GB (so the bootloader's execution environment stays valid),
 * then supports adding/removing 4KB mappings at virtual addresses outside
 * that range.  All page tables come from a static BSS pool; no heap needed.
 *
 * Sv57: VPN[4..0] = VA[56:48], [47:39], [38:30], [29:21], [20:12].
 * PTE PPN = paddr >> 12, encoded as (paddr >> 2) in bits [53:10].
 */
#include <stdint.h>
#include "../bootloader/boot.h"
#include "kernel.h"
#include "mm.h"
#include "stdio.h"

#define MM_POOL_PAGES  128
#define MM_HEAP_PAGES  256
#define PAGE_SIZE      4096UL

static uint8_t pt_pool[MM_POOL_PAGES * PAGE_SIZE]
	__attribute__((aligned(PAGE_SIZE), section(".bss")));
static uint32_t pool_used;

/* General page heap for slab allocations. */
static uint8_t page_heap[MM_HEAP_PAGES * PAGE_SIZE]
	__attribute__((aligned(PAGE_SIZE), section(".bss")));
static uint32_t heap_used;
static void *free_pages[MM_HEAP_PAGES];
static uint32_t free_count;
static volatile uint32_t heap_lock;

static void mm_spin_lock(volatile uint32_t *lock)
{
	uint32_t old;
	for (;;) {
		__asm__ volatile ("amoswap.w %0, %1, (%2)"
				  : "=r" (old) : "r" (1u), "r" (lock) : "memory");
		if (old == 0)
			return;
		while (*lock)
			__asm__ volatile ("nop");
	}
}

static void mm_spin_unlock(volatile uint32_t *lock)
{
	__asm__ volatile ("fence rw, w" ::: "memory");
	*lock = 0;
}

void *mm_page_alloc(void)
{
	void *p = 0;

	mm_spin_lock(&heap_lock);
	if (free_count) {
		p = free_pages[--free_count];
	} else if (heap_used < MM_HEAP_PAGES) {
		p = page_heap + heap_used * PAGE_SIZE;
		heap_used++;
	}
	mm_spin_unlock(&heap_lock);
	if (!p)
		return 0;
	for (uint32_t i = 0; i < PAGE_SIZE; i++)
		((uint8_t *)p)[i] = 0;
	return p;
}

void mm_page_free(void *page)
{
	if (!page)
		return;
	mm_spin_lock(&heap_lock);
	if (free_count < MM_HEAP_PAGES)
		free_pages[free_count++] = page;
	mm_spin_unlock(&heap_lock);
}

uint32_t mm_page_used(void) { return heap_used - free_count; }

/* One demo target page, mapped at a high virtual address. */
static uint8_t dummy_page[PAGE_SIZE]
	__attribute__((aligned(PAGE_SIZE), section(".bss")));

static uint64_t *root_pt;              /* virtual address of root */
static uint64_t root_paddr;

static uint64_t *pt_alloc(void)
{
	if (pool_used >= MM_POOL_PAGES)
		return 0;
	uint64_t *p = (uint64_t *)(pt_pool + pool_used * PAGE_SIZE);
	for (uint32_t i = 0; i < PAGE_SIZE / sizeof(uint64_t); i++)
		p[i] = 0;
	pool_used++;
	return p;
}

static uint64_t pte_of(uint64_t table_paddr)
{
	return (table_paddr >> 2) | RVA23_PTE_V;
}

static uint64_t *pte_table(uint64_t pte)
{
	return (uint64_t *)(uintptr_t)(((pte >> 10) << 12));
}

static uint32_t vpn(uint64_t va, int level)
{
	return (uint32_t)((va >> (12 + 9 * level)) & 0x1ff);
}

static int install_root(void)
{
	uint64_t satp = (RVA23_SV57_MODE << 60) | (root_paddr >> 12);
	__asm__ volatile ("csrw satp, %0" : : "r" (satp) : "memory");
	__asm__ volatile ("sfence.vma x0, x0" ::: "memory");
	__asm__ volatile ("fence.i" ::: "memory");
	return 0;
}

int mm_init(const rva23_boot_info_t *bi)
{
	uint64_t *l3, *l2;

	(void)bi;
	pool_used = 0;
	root_pt = pt_alloc();
	l3 = pt_alloc();
	l2 = pt_alloc();
	if (!root_pt || !l3 || !l2)
		return -1;

	root_paddr = (uint64_t)(uintptr_t)root_pt;
	root_pt[0] = pte_of((uint64_t)(uintptr_t)l3);
	l3[0] = pte_of((uint64_t)(uintptr_t)l2);

	/* 512 x 1GB huge pages, identity mapping 0..512GB. */
	for (uint64_t i = 0; i < 512; i++) {
		uint64_t phys = i << 30;
		l2[i] = (phys >> 2) | RVA23_PTE_V | RVA23_PTE_R |
		        RVA23_PTE_W | RVA23_PTE_X | RVA23_PTE_G |
		        RVA23_PTE_A | RVA23_PTE_PS;
	}

	__asm__ volatile ("fence rw, rw" ::: "memory");
	return install_root();
}

uint64_t mm_root(void) { return root_paddr; }
uint32_t mm_pages_used(void) { return pool_used; }
uint64_t mm_demo_paddr(void) { return (uint64_t)(uintptr_t)dummy_page; }

/* Walk to the level-0 table for vaddr, creating intermediate tables if asked. */
static uint64_t *walk_to_l0(uint64_t vaddr, int create)
{
	uint64_t *table = root_pt;

	for (int level = 4; level > 0; level--) {
		uint64_t pte = table[vpn(vaddr, level)];
		uint32_t idx = vpn(vaddr, level);

		if (pte & RVA23_PTE_PS)          /* huge page: cannot subdivide */
			return 0;
		if (!(pte & RVA23_PTE_V)) {
			if (!create)
				return 0;
			uint64_t *next = pt_alloc();
			if (!next)
				return 0;
			table[idx] = pte_of((uint64_t)(uintptr_t)next);
			pte = table[idx];
		}
		table = pte_table(pte);
	}
	return table;
}

int mm_map(uint64_t vaddr, uint64_t paddr, uint64_t size, uint64_t flags)
{
	if (!root_pt || (vaddr & (PAGE_SIZE - 1)) ||
	    (paddr & (PAGE_SIZE - 1)) || !size ||
	    (size & (PAGE_SIZE - 1)))
		return -1;
	flags &= (RVA23_PTE_R | RVA23_PTE_W | RVA23_PTE_X |
	          RVA23_PTE_U | RVA23_PTE_G);
	flags |= RVA23_PTE_V | RVA23_PTE_U | RVA23_PTE_A | RVA23_PTE_D;

	for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
		uint64_t *l0 = walk_to_l0(vaddr + off, 1);
		if (!l0)
			return -1;
		uint64_t va = vaddr + off;
		uint64_t pa = paddr + off;
		l0[vpn(va, 0)] = (pa >> 2) | flags;
	}
	__asm__ volatile ("fence rw, rw" ::: "memory");
	__asm__ volatile ("sfence.vma x0, x0" ::: "memory");
	return 0;
}

int mm_unmap(uint64_t vaddr, uint64_t size)
{
	if (!root_pt || (vaddr & (PAGE_SIZE - 1)) || !size ||
	    (size & (PAGE_SIZE - 1)))
		return -1;

	for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
		uint64_t *l0 = walk_to_l0(vaddr + off, 0);
		if (!l0)
			continue;
		l0[vpn(vaddr + off, 0)] = 0;
	}
	__asm__ volatile ("sfence.vma x0, x0" ::: "memory");
	return 0;
}

uint64_t mm_translate(uint64_t vaddr, uint64_t *paddr_out)
{
	uint64_t *table = root_pt;
	uint64_t pte = 0;

	if (!table)
		return 0;
	for (int level = 4; level >= 0; level--) {
		pte = table[vpn(vaddr, level)];
		if (!(pte & RVA23_PTE_V))
			return 0;
		if (level == 0 || (pte & RVA23_PTE_PS))
			break;
		table = pte_table(pte);
	}
	if (paddr_out)
		*paddr_out = (pte >> 10) << 12;
	return pte & 0xfffULL;
}

void mm_dump(uint64_t vaddr)
{
	uint64_t *table = root_pt;

	if (!table) {
		printf("  mm not initialised\n");
		return;
	}
	printf("  Sv57 walk for 0x%016lX (satp=0x%016lX root=0x%016lX)\n",
	       vaddr, read_satp(), root_paddr);
	for (int level = 4; level >= 0; level--) {
		uint32_t idx = vpn(vaddr, level);
		uint64_t pte = table[idx];

		printf("    L%d[%03d] -> 0x%016lX (%s%s)\n", level, idx, pte,
		       (pte & RVA23_PTE_V) ? "V" : "-",
		       ((level > 0) && (pte & RVA23_PTE_PS)) ? " PS" : "");
		if (!(pte & RVA23_PTE_V))
			break;
		if (level == 0 || (pte & RVA23_PTE_PS))
			break;
		table = pte_table(pte);
	}
}
