/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_GPT_H
#define RVA23_EFIBOOT_GPT_H

#include <stdint.h>
#include "block.h"

#define GPT_NUM_ENTRIES     128u
#define GPT_ENTRY_SIZE      128u
#define GPT_ENTRY_SECTORS   (GPT_NUM_ENTRIES * GPT_ENTRY_SIZE / 512)

typedef struct {
	uint8_t  signature[8];       /* "EFI PART" */
	uint32_t revision;
	uint32_t header_size;
	uint32_t header_crc;
	uint32_t reserved;
	uint64_t current_lba;
	uint64_t backup_lba;
	uint64_t first_usable;
	uint64_t last_usable;
	uint8_t  disk_guid[16];
	uint64_t part_lba;
	uint32_t num_entries;
	uint32_t entry_size;
	uint32_t entries_crc;
} __attribute__((packed)) gpt_header_t;

typedef struct {
	uint8_t  type_guid[16];      /* all zero => unused entry */
	uint8_t  unique_guid[16];
	uint64_t first_lba;
	uint64_t last_lba;
	uint64_t attrs;
	uint16_t name[36];           /* 72 bytes, UTF-16LE */
} __attribute__((packed)) gpt_entry_t;

typedef struct {
	block_device_t *dev;
	int valid;
	uint32_t entries;
	uint32_t entry_size;
	uint64_t first_usable;
	uint64_t last_usable;
	uint8_t disk_guid[16];
} gpt_info_t;

/* Scan every registered whole disk for a GPT and expose its partitions as
 * additional block devices.  Idempotent. */
void gpt_init(void);

/* Parse GPT metadata of a device (without registering partitions). */
int gpt_info(block_device_t *dev, gpt_info_t *info);

/* Register partitions of a GPT disk as block devices. */
int gpt_scan(block_device_t *dev);

/* Write a protective MBR and a GPT with one partition spanning the usable
 * area (starting at 1 MiB) to a whole-disk device. */
int gpt_create(block_device_t *dev);

/* Modify the partition table (index is 1-based) and refresh block devices. */
int gpt_add(block_device_t *dev, uint64_t first, uint64_t last);
int gpt_del(block_device_t *dev, uint32_t index);
int gpt_resize(block_device_t *dev, uint32_t index,
               uint64_t first, uint64_t last);

/* Last usable LBA of a GPT disk, aligned down to a 2048-sector boundary. */
uint64_t gpt_end_lba(block_device_t *dev);

/* Print all partitions discovered on all devices. */
void gpt_list(void);

#endif /* RVA23_EFIBOOT_GPT_H */
