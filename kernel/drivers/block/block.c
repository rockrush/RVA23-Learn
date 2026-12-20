/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * block.c - minimal block device registry.
 */
#include <stdint.h>
#include "block.h"

static block_device_t *devices[BLOCK_MAX_DEVICES];
static uint32_t device_count;

void block_init(void)
{
	for (uint32_t i = 0; i < BLOCK_MAX_DEVICES; i++)
		devices[i] = 0;
	device_count = 0;
}

int block_register(block_device_t *dev)
{
	if (!dev || !dev->present || !dev->read_sectors)
		return -1;
	if (device_count >= BLOCK_MAX_DEVICES)
		return -1;
	devices[device_count++] = dev;
	return 0;
}

void block_remove(block_device_t *dev)
{
	if (!dev)
		return;
	for (uint32_t i = 0; i < device_count; i++) {
		if (devices[i] == dev) {
			for (uint32_t j = i + 1; j < device_count; j++)
				devices[j - 1] = devices[j];
			device_count--;
			devices[device_count] = 0;
			return;
		}
	}
}

uint32_t block_count(void) { return device_count; }

block_device_t *block_at(uint32_t index)
{
	return index < device_count ? devices[index] : 0;
}

block_device_t *block_by_name(const char *name)
{
	if (!name)
		return 0;
	for (uint32_t i = 0; i < device_count; i++) {
		const char *a = devices[i]->name;
		const char *b = name;
		while (*a && *a == *b) { a++; b++; }
		if (!*a && !*b)
			return devices[i];
	}
	return 0;
}
