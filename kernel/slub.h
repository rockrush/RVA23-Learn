/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_SLUB_H
#define RVA23_EFIBOOT_SLUB_H

#include <stdint.h>

/* Linux-SLUB-like allocator: kmem_cache + per-slab freelists + kmalloc size
 * classes.  Backed by mm_page_alloc() (4KB pages). */
struct kmem_cache;

void slub_init(void);
struct kmem_cache *kmem_cache_create(const char *name, uint32_t size,
                                     uint32_t align);
void *kmem_cache_alloc(struct kmem_cache *cache);
void kmem_cache_free(struct kmem_cache *cache, void *obj);

void *kmalloc(uint64_t size);
void kfree(void *ptr);

void slub_dump(void);

#endif /* RVA23_EFIBOOT_SLUB_H */
