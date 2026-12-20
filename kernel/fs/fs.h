/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_FS_H
#define RVA23_EFIBOOT_FS_H

#include <stdint.h>
#include "../drivers/block/block.h"

#define FS_MAX_MOUNTS 4

#define FS_TYPE_EXT4    1
#define FS_TYPE_FAT32   2

typedef struct fs_mount {
	int used;
	uint32_t fs_type;
	char devname[16];
	block_device_t *dev;
	uint32_t block_size;
	uint32_t blocks;
	uint32_t inodes;
	uint32_t blocks_per_group;
	uint32_t inodes_per_group;
	uint32_t first_data_block;
	uint32_t inode_table;
	uint32_t inode_size;
	uint32_t gd_block;
	uint32_t desc_size;
	uint32_t free_blocks;
	uint32_t free_inodes;
	uint32_t features_incompat;

	/* FAT32 geometry (valid when fs_type == FS_TYPE_FAT32). */
	uint32_t fat_bps;          /* bytes per sector */
	uint32_t fat_spc;          /* sectors per cluster */
	uint32_t fat_reserved;     /* reserved sectors before FAT */
	uint32_t fat_fats;         /* number of FAT copies */
	uint32_t fat_size;         /* sectors per FAT */
	uint32_t fat_root;         /* root directory cluster */
	uint32_t fat_data_start;   /* first data sector */
	uint32_t fat_total;        /* total sectors */
} fs_mount_t;

void fs_init(void);
int fs_mount(block_device_t *dev);
int fs_umount(const char *devname);
fs_mount_t *fs_current(void);
fs_mount_t *fs_mount_by_dev(const char *devname);

/* Filesystem operations used by the shell */
int ext4_format(block_device_t *dev, uint32_t mb);
int ext4_ls(fs_mount_t *m, const char *path);
int ext4_cat(fs_mount_t *m, const char *path);
int ext4_read_file(fs_mount_t *m, const char *path,
                   void *buf, uint32_t max, uint32_t *size);
int fat32_ls(fs_mount_t *m, const char *path);
int fat32_cat(fs_mount_t *m, const char *path);
int fat32_read_file(fs_mount_t *m, const char *path,
                    void *buf, uint32_t max, uint32_t *size);

/* Read a whole file from the current filesystem into buf. */
int fs_read_file(fs_mount_t *m, const char *path,
                 void *buf, uint32_t max, uint32_t *size);

#endif /* RVA23_EFIBOOT_FS_H */
