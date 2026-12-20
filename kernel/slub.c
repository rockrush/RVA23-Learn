/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * slub.c - small SLUB-style slab allocator.
 *
 * Each kmem_cache keeps one or more 4KB slabs.  Free objects carry the next
 * pointer in their first word (the classic SLUB freelist trick), so no extra
 * metadata is needed per object.  A slab table maps a page address to its
 * slab so kfree() needs no cache argument.  A global spinlock serialises the
 * allocator on all harts.
 */
#include <stdint.h>
#include "mm.h"
#include "slub.h"
#include "stdio.h"

#define PAGE_SIZE       4096UL
#define MAX_SLABS       64
#define NR_CACHES       8

struct kmem_cache {
	const char *name;
	uint32_t size;          /* aligned object size */
	uint32_t objects;       /* objects per 4KB slab */
	struct slab *active;    /* preferred slab for allocations */
};

struct slab {
	void *page;
	struct kmem_cache *cache;
	void *freelist;
	uint32_t inuse, total;
	int used;
};

static struct kmem_cache caches[NR_CACHES];
static struct slab slabs[MAX_SLABS];
static volatile uint32_t slub_lock;
static int ready;

static const uint32_t class_sizes[NR_CACHES] = {
	16, 32, 64, 128, 256, 512, 1024, 2048
};
static const char *class_names[NR_CACHES] = {
	"kmalloc-16", "kmalloc-32", "kmalloc-64", "kmalloc-128",
	"kmalloc-256", "kmalloc-512", "kmalloc-1024", "kmalloc-2048"
};

static void spin_lock(void)
{
	uint32_t old;
	for (;;) {
		__asm__ volatile ("amoswap.w %0, %1, (%2)"
				  : "=r" (old) : "r" (1u), "r" (&slub_lock)
				  : "memory");
		if (old == 0)
			return;
		while (slub_lock)
			__asm__ volatile ("nop");
	}
}

static void spin_unlock(void)
{
	__asm__ volatile ("fence rw, w" ::: "memory");
	slub_lock = 0;
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return (v + a - 1) & ~(a - 1);
}

void slub_init(void)
{
	for (uint32_t i = 0; i < NR_CACHES; i++) {
		caches[i].name = class_names[i];
		caches[i].size = class_sizes[i];
		caches[i].objects = PAGE_SIZE / class_sizes[i];
		caches[i].active = 0;
	}
	for (uint32_t i = 0; i < MAX_SLABS; i++)
		slabs[i].used = 0;
	ready = 1;
}

static struct slab *slab_new(struct kmem_cache *cache)
{
	void *page = mm_page_alloc();
	struct slab *s = 0;

	if (!page)
		return 0;
	for (uint32_t i = 0; i < MAX_SLABS; i++) {
		if (!slabs[i].used) {
			s = &slabs[i];
			break;
		}
	}
	if (!s) {
		mm_page_free(page);
		return 0;
	}

	s->page = page;
	s->cache = cache;
	s->total = cache->objects;
	s->inuse = 0;
	s->used = 1;

	/* Build the freelist over all objects in the slab. */
	s->freelist = 0;
	for (uint32_t i = 0; i < cache->objects; i++) {
		void *obj = (uint8_t *)page + i * cache->size;
		*(void **)obj = s->freelist;
		s->freelist = obj;
	}
	return s;
}

static struct slab *slab_of(void *obj)
{
	uintptr_t page = (uintptr_t)obj & ~(uintptr_t)(PAGE_SIZE - 1);
	for (uint32_t i = 0; i < MAX_SLABS; i++)
		if (slabs[i].used && (uintptr_t)slabs[i].page == page)
			return &slabs[i];
	return 0;
}

struct kmem_cache *kmem_cache_create(const char *name, uint32_t size,
                                     uint32_t align)
{
	(void)name;
	/* Static caches are sufficient for this kernel; match by size. */
	for (uint32_t i = 0; i < NR_CACHES; i++)
		if (caches[i].size == align_up(size, align ? align : 8))
			return &caches[i];
	return 0;
}

void *kmem_cache_alloc(struct kmem_cache *cache)
{
	struct slab *s;
	void *obj;

	if (!ready || !cache)
		return 0;

	spin_lock();
	s = cache->active;
	if (!s || !s->freelist) {
		s = 0;
		for (uint32_t i = 0; i < MAX_SLABS; i++)
			if (slabs[i].used && slabs[i].cache == cache &&
			    slabs[i].freelist) {
				s = &slabs[i];
				break;
			}
		if (!s)
			s = slab_new(cache);
		cache->active = s;
	}
	if (!s || !s->freelist) {
		spin_unlock();
		return 0;
	}
	obj = s->freelist;
	s->freelist = *(void **)obj;
	s->inuse++;
	spin_unlock();
	return obj;
}

void kmem_cache_free(struct kmem_cache *cache, void *obj)
{
	struct slab *s;

	if (!ready || !obj)
		return;
	spin_lock();
	s = slab_of(obj);
	if (s && (!cache || s->cache == cache)) {
		*(void **)obj = s->freelist;
		s->freelist = obj;
		s->inuse--;
		if (!s->inuse) {
			/* Slab empty: return its page to the page allocator. */
			mm_page_free(s->page);
			s->used = 0;
			if (cache && cache->active == s)
				cache->active = 0;
		}
	}
	spin_unlock();
}

void *kmalloc(uint64_t size)
{
	for (uint32_t i = 0; i < NR_CACHES; i++)
		if (size <= class_sizes[i])
			return kmem_cache_alloc(&caches[i]);
	return 0;
}

void kfree(void *ptr)
{
	kmem_cache_free(0, ptr);
}

void slub_dump(void)
{
	printf("  %-12s %6s %6s %6s %6s\n",
	       "cache", "size", "objs", "slabs", "used");
	for (uint32_t i = 0; i < NR_CACHES; i++) {
		uint32_t slabs_n = 0, used = 0;
		for (uint32_t j = 0; j < MAX_SLABS; j++)
			if (slabs[j].used && slabs[j].cache == &caches[i]) {
				slabs_n++;
				used += slabs[j].inuse;
			}
		printf("  %-12s %6d %6d %6d %6d\n",
		       caches[i].name, caches[i].size, caches[i].objects,
		       slabs_n, used);
	}
	printf("  pages used: %d\n", mm_page_used());
}
