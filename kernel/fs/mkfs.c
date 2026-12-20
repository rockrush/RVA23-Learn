/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * mkfs.c - create a minimal ext4 filesystem on a block device.
 *
 * Layout (4 KiB blocks, single block group):
 *   block 0    superblock at byte 1024
 *   block 1    group descriptor table
 *   block 2    block bitmap
 *   block 3    inode bitmap
 *   block 4..  inode table (512 inodes x 256 bytes)
 *   data blocks: root dir, lost+found dir, README.txt
 *
 * Extents (depth 0) are used for every file, FILETYPE is enabled, and no
 * journal/metadata checksums are used, so the result is checkable by e2fsck.
 */
#include <stdint.h>
#include "../stdio.h"
#include "../drivers/block/block.h"
#include "fs.h"
#include "ext4.h"

#define BS             4096u
#define SPT            8u
#define INODES         512u
#define ITABLE_BLOCKS  (INODES * 256u / BS)   /* 32 */
#define BLOCK_BITMAP  2u
#define INODE_BITMAP  3u
#define ITABLE        4u
#define ROOT_DATA     (ITABLE + ITABLE_BLOCKS)       /* 36 */
#define LOST_DATA     (ROOT_DATA + 1u)               /* 37 */
#define README_DATA   (LOST_DATA + 1u)               /* 38 */
#define USED_BLOCKS   (README_DATA + 1u)             /* 39 */
#define USED_INODES   12u

static uint8_t buf[BS];

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static uint32_t cstr_len(const char *s)
{
	uint32_t n = 0;
	while (s[n])
		n++;
	return n;
}

static void make_inode(uint8_t *table, uint32_t ino, uint16_t mode,
                       uint32_t size, uint32_t links, uint32_t data_block)
{
	ext4_inode_t *in = (ext4_inode_t *)(table + (ino - 1) * 256);
	ext4_ext_hdr_t *eh;
	ext4_extent_t *e;

	ext4_memset(in, 0, 256);
	in->mode = mode;
	in->size_lo = size;
	in->links = links;
	in->blocks_lo = BS >> 9;         /* 8 x 512-byte sectors */
	in->flags = EXT4_FL_EXTENTS;
	in->atime = 0x60000000u;
	in->ctime = 0x60000000u;
	in->mtime = 0x60000000u;
	in->generation = 1;

	eh = (ext4_ext_hdr_t *)in->block;
	eh->magic = EXT4_EXT_MAGIC;
	eh->entries = 1;
	eh->max = 4;
	eh->depth = 0;
	e = (ext4_extent_t *)((uint8_t *)in->block + sizeof(*eh));
	e->block = 0;
	e->len = 1;
	e->start_lo = data_block;
}

static uint32_t add_dirent(uint8_t *blk, uint32_t off, uint32_t ino,
                           uint8_t type, const char *name)
{
	ext4_dirent_t *d = (ext4_dirent_t *)(blk + off);
	uint32_t len = cstr_len(name);

	d->inode = ino;
	d->rec_len = (uint8_t)((8 + len + 3) & ~3u);
	d->name_len = (uint8_t)len;
	d->file_type = type;
	ext4_memcpy(blk + off + 8, name, len);
	return off + d->rec_len;
}

int ext4_format(block_device_t *dev, uint32_t mb)
{
	ext4_sb_t *sb;
	ext4_gd_t *gd;
	uint32_t blocks, max_blocks;
	uint32_t off, last;

	if (!dev || !dev->present || !dev->write_sectors || !dev->read_sectors)
		return -1;
	max_blocks = (uint32_t)(dev->capacity / SPT);
	if (mb)
		blocks = mb * 256u;         /* 1 MiB = 256 x 4 KiB blocks */
	else
		blocks = 16384u;            /* 64 MiB default */
	if (blocks > max_blocks)
		blocks = max_blocks;
	if (blocks < 256u || blocks < USED_BLOCKS + 8u) {
		printf("  ext4: device too small (%u blocks)\n", max_blocks);
		return -1;
	}

	/* Clear all metadata blocks first. */
	ext4_memset(buf, 0, BS);
	for (uint32_t b = 0; b < USED_BLOCKS; b++)
		if (ext4_write_block(dev, BS, b, buf) != 0)
			return -1;

	/* ---- superblock (block 0, byte 1024) ---- */
	ext4_memset(buf, 0, BS);
	sb = (ext4_sb_t *)(buf + 1024);
	sb->inodes_count = INODES;
	sb->blocks_lo = blocks;
	sb->r_blocks_lo = blocks / 20;
	sb->free_blocks_lo = blocks - USED_BLOCKS;
	sb->free_inodes = INODES - USED_INODES;
	sb->first_data_block = 0;          /* 0 for block size > 1K */
	sb->log_block_size = 2;          /* 4096 */
	sb->log_cluster_size = 2;
	sb->blocks_per_group = 32768;    /* 8 x block size */
	sb->clusters_per_group = 32768;
	sb->inodes_per_group = INODES;
	sb->mnt_count = 0;
	sb->max_mnt_count = 20;
	sb->magic = EXT4_SUPER_MAGIC;
	sb->state = EXT4_VALID_FS;
	sb->errors = 1;
	sb->rev_level = 1;
	sb->first_ino = 11;
	sb->inode_size = 256;
	sb->block_group_nr = 0;
	sb->feat_compat = 0;
	sb->feat_incompat = EXT4_FEAT_INCOMPAT_FILETYPE |
	                    EXT4_FEAT_INCOMPAT_EXTENTS;
	sb->feat_ro_compat = 0;
	for (uint32_t i = 0; i < 16; i++)
		sb->uuid[i] = (uint8_t)(0xa5 + i);
	ext4_memcpy(sb->volume_name, "rva23-ext4", 10);
	sb->desc_size = 32;
	sb->mkfs_time = 0x60000000u;
	if (ext4_write_block(dev, BS, 0, buf) != 0)
		return -1;

	/* ---- group descriptor (block 1) ---- */
	ext4_memset(buf, 0, BS);
	gd = (ext4_gd_t *)buf;
	gd->block_bitmap = BLOCK_BITMAP;
	gd->inode_bitmap = INODE_BITMAP;
	gd->inode_table = ITABLE;
	gd->free_blocks = (uint16_t)(blocks - USED_BLOCKS);
	gd->free_inodes = INODES - USED_INODES;
	gd->used_dirs = 2;
	gd->flags = 0;
	if (ext4_write_block(dev, BS, 1, buf) != 0)
		return -1;

	/* ---- block bitmap: used blocks set, padding past fs end set ---- */
	ext4_memset(buf, 0xff, BS);
	ext4_memset(buf, 0, (blocks + 7) >> 3);       /* free blocks = 0 */
	for (uint32_t b = 0; b < USED_BLOCKS; b++)
		buf[b >> 3] |= (uint8_t)(1u << (b & 7));
	if (ext4_write_block(dev, BS, BLOCK_BITMAP, buf) != 0)
		return -1;

	/* ---- inode bitmap: used inodes set, padding past inode count set ---- */
	ext4_memset(buf, 0xff, BS);
	ext4_memset(buf, 0, (INODES + 7) >> 3);
	for (uint32_t i = 0; i < USED_INODES; i++)
		buf[i >> 3] |= (uint8_t)(1u << (i & 7));
	if (ext4_write_block(dev, BS, INODE_BITMAP, buf) != 0)
		return -1;

	/* ---- inode table: root, lost+found, README.txt (all in block 4) ---- */
	ext4_memset(buf, 0, BS);
	/* Root has "."/".." plus one child directory's ".." link. */
	make_inode(buf, EXT4_INODE_ROOT, 0x41ed, BS, 3, ROOT_DATA);
	make_inode(buf, EXT4_INODE_LOST_FOUND, 0x41c0, BS, 2, LOST_DATA);
	make_inode(buf, EXT4_INODE_FIRST_DATA, 0x81a4, 22, 1, README_DATA);
	if (ext4_write_block(dev, BS, ITABLE, buf) != 0)
		return -1;

	/* ---- root directory ---- */
	ext4_memset(buf, 0, BS);
	off = add_dirent(buf, 0, EXT4_INODE_ROOT, EXT4_FILETYPE_DIR, ".");
	off = add_dirent(buf, off, EXT4_INODE_ROOT, EXT4_FILETYPE_DIR, "..");
	off = add_dirent(buf, off, EXT4_INODE_LOST_FOUND, EXT4_FILETYPE_DIR,
	                 "lost+found");
	last = off;
	off = add_dirent(buf, off, EXT4_INODE_FIRST_DATA, EXT4_FILETYPE_REG,
	                 "README.txt");
	put16(buf + last + 4, (uint16_t)(BS - last));
	if (ext4_write_block(dev, BS, ROOT_DATA, buf) != 0)
		return -1;

	/* ---- lost+found directory ---- */
	ext4_memset(buf, 0, BS);
	off = add_dirent(buf, 0, EXT4_INODE_LOST_FOUND, EXT4_FILETYPE_DIR, ".");
	off = add_dirent(buf, off, EXT4_INODE_ROOT, EXT4_FILETYPE_DIR, "..");
	/* Tail entry with inode=0 absorbs the rest of the block. */
	put16(buf + off + 4, (uint16_t)(BS - off));
	if (ext4_write_block(dev, BS, LOST_DATA, buf) != 0)
		return -1;

	/* ---- README.txt ---- */
	ext4_memset(buf, 0, BS);
	ext4_memcpy(buf, "RVA23 ext4 filesystem\n", 22);
	if (ext4_write_block(dev, BS, README_DATA, buf) != 0)
		return -1;

	printf("  ext4: formatted %s: %u blocks x 4096 bytes (%u MiB)\n",
	       dev->name, blocks, blocks >> 8);
	return 0;
}
