/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_BLOCK_H
#define RVA23_EFIBOOT_BLOCK_H

#include <stdint.h>

#define BLOCK_MAX_DEVICES   8

typedef struct block_device {
	const char *name;          /* e.g. "vda" */
	const char *type;          /* e.g. "virtio-blk" */
	uint64_t capacity;         /* 512-byte sectors */
	uint32_t sector_size;
	int present;

	int (*read_sectors)(struct block_device *dev, uint64_t lba,
	                    uint32_t count, void *buf);
	int (*write_sectors)(struct block_device *dev, uint64_t lba,
	                     uint32_t count, const void *buf);
	void *priv;

	/* Set for GPT partition devices: reads/writes are relative to the
	 * parent device and offset by start_lba sectors. */
	struct block_device *parent;
	uint64_t start_lba;
} block_device_t;

void block_init(void);
int block_register(block_device_t *dev);
void block_remove(block_device_t *dev);
block_device_t *block_by_name(const char *name);
uint32_t block_count(void);
block_device_t *block_at(uint32_t index);

#endif /* RVA23_EFIBOOT_BLOCK_H */
