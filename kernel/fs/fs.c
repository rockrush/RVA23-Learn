/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * fs.c - minimal mount table for the RVA23 test kernel.
 */
#include <stdint.h>
#include "../stdio.h"
#include "../drivers/block/block.h"
#include "fs.h"
#include "ext4.h"
#include "fat32.h"

static fs_mount_t mounts[FS_MAX_MOUNTS];
static fs_mount_t *current;

static int name_eq(const char *a, const char *b)
{
	while (*a && *a == *b) { a++; b++; }
	return *a == 0 && *b == 0;
}

void fs_init(void)
{
	for (uint32_t i = 0; i < FS_MAX_MOUNTS; i++) {
		mounts[i].used = 0;
		mounts[i].devname[0] = 0;
	}
	current = 0;
}

fs_mount_t *fs_current(void) { return current; }

fs_mount_t *fs_mount_by_dev(const char *devname)
{
	if (!devname)
		return 0;
	for (uint32_t i = 0; i < FS_MAX_MOUNTS; i++)
		if (mounts[i].used && name_eq(mounts[i].devname, devname))
			return &mounts[i];
	return 0;
}

int fs_mount(block_device_t *dev)
{
	fs_mount_t tmp;
	fs_mount_t *m = 0;

	if (!dev || !dev->present || !dev->read_sectors)
		return -1;
	for (uint32_t i = 0; i < FS_MAX_MOUNTS; i++)
		if (!mounts[i].used) { m = &mounts[i]; break; }
	if (!m)
		return -1;

	ext4_memset(&tmp, 0, sizeof(tmp));
	if (fat32_probe(dev, &tmp) == 0) {
		tmp.fs_type = FS_TYPE_FAT32;
	} else if (ext4_probe(dev, &tmp) == 0) {
		tmp.fs_type = FS_TYPE_EXT4;
	} else {
		return -1;
	}

	tmp.used = 1;
	for (uint32_t i = 0; i < 15 && dev->name[i]; i++)
		tmp.devname[i] = dev->name[i];
	*m = tmp;
	current = m;
	return 0;
}

int fs_read_file(fs_mount_t *m, const char *path,
                 void *buf, uint32_t max, uint32_t *size)
{
	if (!m || !path || !buf)
		return -1;
	return m->fs_type == FS_TYPE_FAT32 ?
	       fat32_read_file(m, path, buf, max, size) :
	       ext4_read_file(m, path, buf, max, size);
}

int fs_umount(const char *devname)
{
	fs_mount_t *m = fs_mount_by_dev(devname);

	if (!m)
		return -1;
	m->used = 0;
	m->devname[0] = 0;
	if (current == m)
		current = 0;
	return 0;
}
