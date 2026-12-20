/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * ext4.c - read-only ext4 support for the RVA23 test kernel.
 *
 * Supports 1K/2K/4K blocks, 128/256-byte inodes, linear (depth-0) extent
 * trees and single-indirect block pointers.  Enough to mount and inspect
 * filesystems created by ext4_format() or by mke2fs with default settings.
 */
#include <stdint.h>
#include "../stdio.h"
#include "fs.h"
#include "ext4.h"

static uint8_t scratch[4096];
static uint8_t dirbuf[16384];

void *ext4_memset(void *p, int c, uint32_t n)
{
	uint8_t *b = (uint8_t *)p;
	for (uint32_t i = 0; i < n; i++)
		b[i] = (uint8_t)c;
	return p;
}

void *ext4_memcpy(void *d, const void *s, uint32_t n)
{
	uint8_t *dst = (uint8_t *)d;
	const uint8_t *src = (const uint8_t *)s;
	for (uint32_t i = 0; i < n; i++)
		dst[i] = src[i];
	return d;
}

int ext4_read_block(block_device_t *dev, uint32_t block_size,
                    uint32_t block, void *buf)
{
	uint32_t sectors = block_size >> 9;
	if (!sectors || sectors > 8)
		return -1;
	return dev->read_sectors(dev, (uint64_t)block * sectors, sectors, buf);
}

int ext4_write_block(block_device_t *dev, uint32_t block_size,
                     uint32_t block, const void *buf)
{
	uint32_t sectors = block_size >> 9;
	if (!sectors || sectors > 8 || !dev->write_sectors)
		return -1;
	return dev->write_sectors(dev, (uint64_t)block * sectors, sectors, buf);
}

int ext4_probe(block_device_t *dev, fs_mount_t *m)
{
	ext4_sb_t sb;
	ext4_gd_t gd;
	uint32_t block_size, gd_block;

	ext4_memset(scratch, 0, sizeof(scratch));
	if (ext4_read_block(dev, 4096, 0, scratch) != 0)
		return -1;
	/* Copy the superblock out before scratch is reused for the descriptor. */
	ext4_memcpy(&sb, scratch + 1024, sizeof(sb));
	if (sb.magic != EXT4_SUPER_MAGIC)
		return -1;
	if (sb.log_block_size > 2)
		return -1;
	block_size = 1024u << sb.log_block_size;
	if (sb.inode_size != 128 && sb.inode_size != 256)
		return -1;
	if (!sb.inodes_per_group || !sb.blocks_per_group)
		return -1;

	/* Superblock lives in block 0 (1K: block 1); group descriptors follow. */
	gd_block = (block_size == 1024) ? 2 : 1;
	ext4_memset(scratch, 0, sizeof(scratch));
	if (ext4_read_block(dev, block_size, gd_block, scratch) != 0)
		return -1;
	ext4_memcpy(&gd, scratch, sizeof(gd));

	m->dev = dev;
	m->block_size = block_size;
	m->blocks = sb.blocks_lo;
	m->inodes = sb.inodes_count;
	m->blocks_per_group = sb.blocks_per_group;
	m->inodes_per_group = sb.inodes_per_group;
	m->first_data_block = sb.first_data_block;
	m->inode_table = gd.inode_table;
	m->inode_size = sb.inode_size;
	m->gd_block = gd_block;
	m->desc_size = sb.desc_size ? sb.desc_size : 32;
	/* The superblock already holds the total; group values are per-group. */
	m->free_blocks = sb.free_blocks_lo;
	m->free_inodes = sb.free_inodes;
	m->features_incompat = sb.feat_incompat;
	return 0;
}

void ext4_read_inode(fs_mount_t *m, uint32_t ino, ext4_inode_t *inode)
{
	uint32_t idx, off, block;

	if (!ino || ino > m->inodes) {
		ext4_memset(inode, 0, sizeof(*inode));
		return;
	}

	idx = (ino - 1) % m->inodes_per_group;
	off = idx * m->inode_size;
	block = m->inode_table + off / m->block_size;
	off %= m->block_size;

	ext4_memset(scratch, 0, sizeof(scratch));
	if (ext4_read_block(m->dev, m->block_size, block, scratch) != 0) {
		ext4_memset(inode, 0, sizeof(*inode));
		return;
	}
	ext4_memcpy(inode, scratch + off, m->inode_size);
}

int ext4_map_block(fs_mount_t *m, ext4_inode_t *inode,
                   uint32_t logical, uint32_t *physical)
{
	if (!inode->size_lo && !inode->blocks_lo)
		return -1;

	if (inode->flags & EXT4_FL_EXTENTS) {
		ext4_ext_hdr_t *eh = (ext4_ext_hdr_t *)inode->block;
		if (eh->magic != EXT4_EXT_MAGIC || eh->depth != 0)
			return -1;
		for (uint32_t i = 0; i < eh->entries && i < 4; i++) {
			ext4_extent_t *e = (ext4_extent_t *)
				((uint8_t *)inode->block + sizeof(*eh) +
				 i * sizeof(*e));
			uint32_t start = e->start_lo | ((uint32_t)e->start_hi << 16);
			uint32_t len = e->len ? e->len : 65536;
			if (logical >= e->block && logical < e->block + len) {
				*physical = start + (logical - e->block);
				return 0;
			}
		}
		return -1;
	}

	if (logical < 12) {
		*physical = inode->block[logical];
		return inode->block[logical] ? 0 : -1;
	}
	{
		uint32_t max = m->block_size >> 2;
		if (logical < 12 + max && inode->block[12]) {
			if (ext4_read_block(m->dev, m->block_size,
			                    inode->block[12], scratch) != 0)
				return -1;
			*physical = ((uint32_t *)scratch)[logical - 12];
			return *physical ? 0 : -1;
		}
	}
	return -1;
}

int ext4_read_inode_data(fs_mount_t *m, ext4_inode_t *inode,
                         void *buf, uint32_t max, uint32_t *size)
{
	uint32_t sz = inode->size_lo;
	uint32_t bs = m->block_size;
	uint32_t blocks;

	if (sz > max)
		sz = max;
	if (size)
		*size = sz;
	blocks = (sz + bs - 1) / bs;

	for (uint32_t l = 0; l < blocks; l++) {
		uint32_t phys, chunk = bs;
		if (ext4_map_block(m, inode, l, &phys) != 0)
			return -1;
		if (ext4_read_block(m->dev, bs, phys, scratch) != 0)
			return -1;
		if (chunk > sz - l * bs)
			chunk = sz - l * bs;
		ext4_memcpy((uint8_t *)buf + l * bs, scratch, chunk);
	}
	return 0;
}

static int dir_lookup(fs_mount_t *m, uint32_t dir_ino,
                      const char *name, uint32_t *ino_out)
{
	ext4_inode_t inode;
	uint32_t size, off;
	uint32_t nlen = 0;

	while (name[nlen])
		nlen++;
	if (!nlen || nlen > 255)
		return -1;

	ext4_read_inode(m, dir_ino, &inode);
	if ((inode.mode & 0xf000) != 0x4000)
		return -1;
	if (inode.size_lo > sizeof(dirbuf))
		return -1;
	if (ext4_read_inode_data(m, &inode, dirbuf, sizeof(dirbuf), &size) != 0)
		return -1;

	off = 0;
	while (off + 8 <= size) {
		ext4_dirent_t *d = (ext4_dirent_t *)(dirbuf + off);
		const char *dname = (const char *)(d + 1);
		if (!d->rec_len || d->rec_len < 8)
			break;
		if (d->inode && d->name_len == nlen) {
			uint32_t i;
			for (i = 0; i < nlen; i++)
				if (dname[i] != name[i])
					break;
			if (i == nlen) {
				*ino_out = d->inode;
				return 0;
			}
		}
		off += d->rec_len;
	}
	return -1;
}

int ext4_lookup(fs_mount_t *m, const char *path, uint32_t *ino)
{
	char name[64];
	uint32_t ino_cur = EXT4_INODE_ROOT;
	uint32_t j = 0;
	const char *p = path;

	if (!p || !m)
		return -1;
	while (*p) {
		if (*p == '/') {
			if (j) {
				name[j] = 0;
				if (dir_lookup(m, ino_cur, name, &ino_cur) != 0)
					return -1;
				j = 0;
			}
			p++;
			continue;
		}
		if (j < sizeof(name) - 1)
			name[j++] = *p;
		p++;
	}
	if (j) {
		name[j] = 0;
		if (dir_lookup(m, ino_cur, name, &ino_cur) != 0)
			return -1;
	}
	*ino = ino_cur;
	return 0;
}

int ext4_ls(fs_mount_t *m, const char *path)
{
	static char name[256];
	ext4_inode_t inode;
	uint32_t ino, size, off, count = 0;

	if (ext4_lookup(m, path, &ino) != 0) {
		printf("  ext4: no such path: %s\n", path ? path : "/");
		return -1;
	}
	ext4_read_inode(m, ino, &inode);
	if ((inode.mode & 0xf000) != 0x4000) {
		printf("  ext4: not a directory\n");
		return -1;
	}
	if (inode.size_lo > sizeof(dirbuf) ||
	    ext4_read_inode_data(m, &inode, dirbuf, sizeof(dirbuf), &size) != 0) {
		printf("  ext4: read directory failed\n");
		return -1;
	}

	printf("  %10s  %4s  %s\n", "inode", "type", "name");
	off = 0;
	while (off + 8 <= size) {
		ext4_dirent_t *d = (ext4_dirent_t *)(dirbuf + off);
		const char *dname = (const char *)(d + 1);
		if (!d->rec_len || d->rec_len < 8)
			break;
		if (d->inode) {
			uint32_t i;
			for (i = 0; i < d->name_len; i++)
				name[i] = dname[i];
			name[d->name_len] = 0;
			printf("  %10u  %4s  %s\n", d->inode,
			       d->file_type == EXT4_FILETYPE_DIR ? "dir" : "file",
			       name);
			count++;
		}
		off += d->rec_len;
	}
	printf("  %u entry(s)\n", count);
	return 0;
}

int ext4_read_file(fs_mount_t *m, const char *path,
                   void *buf, uint32_t max, uint32_t *size)
{
	ext4_inode_t inode;
	uint32_t ino;

	if (ext4_lookup(m, path, &ino) != 0)
		return -1;
	ext4_read_inode(m, ino, &inode);
	if ((inode.mode & 0xf000) != 0x8000)
		return -1;
	return ext4_read_inode_data(m, &inode, buf, max, size);
}

int ext4_cat(fs_mount_t *m, const char *path)
{
	static char data[8192];
	ext4_inode_t inode;
	uint32_t ino, size;

	if (ext4_lookup(m, path, &ino) != 0) {
		printf("  ext4: no such file: %s\n", path);
		return -1;
	}
	ext4_read_inode(m, ino, &inode);
	if ((inode.mode & 0xf000) != 0x8000) {
		printf("  ext4: not a regular file\n");
		return -1;
	}
	if (ext4_read_inode_data(m, &inode, data, sizeof(data) - 1, &size) != 0) {
		printf("  ext4: read file failed\n");
		return -1;
	}
	data[size] = 0;
	printf("%s", data);
	if (size && data[size - 1] != '\n')
		printf("\n");
	return 0;
}
