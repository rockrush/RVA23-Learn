/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * fat32.c - read-only FAT32 support for the RVA23 test kernel.
 *
 * Parses the boot sector, follows FAT cluster chains, decodes short (8.3) and
 * long file names, and exposes directory listing / file reading through the
 * same mount table as ext4.
 */
#include <stdint.h>
#include "../stdio.h"
#include "fs.h"
#include "fat32.h"

#define FAT_ATTR_DIR    0x10
#define FAT_ATTR_LFN    0x0f
#define FAT_ATTR_VOLUME 0x08
#define FAT_END_MARK    0x0ffffff8u

typedef struct {
	uint8_t  jump[3];
	uint8_t  oem[8];
	uint16_t bps;
	uint8_t  spc;
	uint16_t reserved;
	uint8_t  nfats;
	uint16_t root_ents;
	uint16_t total16;
	uint8_t  media;
	uint16_t fat16;
	uint16_t spt;
	uint16_t heads;
	uint32_t hidden;
	uint32_t total32;
	uint32_t fat32;
	uint16_t ext_flags;
	uint16_t fs_ver;
	uint32_t root_cluster;
	uint16_t fsinfo;
	uint16_t backup;
	uint8_t  res1[12];
	uint8_t  drive;
	uint8_t  res2;
	uint8_t  boot_sig;
	uint32_t vol_id;
	uint8_t  label[11];
	uint8_t  fstype[8];
} __attribute__((packed)) fat_bpb_t;

typedef struct {
	uint8_t  name[11];
	uint8_t  attr;
	uint8_t  ntres;
	uint8_t  crt_tenth;
	uint16_t crt_time;
	uint16_t crt_date;
	uint16_t acc_date;
	uint16_t first_hi;
	uint16_t wr_time;
	uint16_t wr_date;
	uint16_t first_lo;
	uint32_t size;
} __attribute__((packed)) fat_dirent_t;

typedef struct {
	uint8_t  ord;
	uint8_t  name1[10];
	uint8_t  attr;
	uint8_t  type;
	uint8_t  checksum;
	uint8_t  name2[12];
	uint16_t zero;
	uint8_t  name3[4];
} __attribute__((packed)) fat_lfn_t;

static uint8_t boot_sect[512];
static uint8_t fat_sect[512];
static uint8_t dir_buf[16384];
static uint8_t file_buf[8192];
static char    lfn_buf[256];

static void memset8(void *p, uint8_t v, uint32_t n)
{
	uint8_t *b = (uint8_t *)p;
	for (uint32_t i = 0; i < n; i++)
		b[i] = v;
}

static int memcmp8(const void *a, const void *b, uint32_t n)
{
	const uint8_t *x = (const uint8_t *)a;
	const uint8_t *y = (const uint8_t *)b;
	for (uint32_t i = 0; i < n; i++)
		if (x[i] != y[i])
			return 1;
	return 0;
}

int fat32_probe(block_device_t *dev, fs_mount_t *m)
{
	fat_bpb_t *bpb;

	if (!dev || !dev->present || !dev->read_sectors)
		return -1;
	memset8(boot_sect, 0, sizeof(boot_sect));
	if (dev->read_sectors(dev, 0, 1, boot_sect) != 0)
		return -1;
	bpb = (fat_bpb_t *)boot_sect;

	if (bpb->boot_sig != 0x29)
		return -1;
	if (memcmp8(bpb->fstype, "FAT32   ", 8) != 0)
		return -1;
	if (bpb->bps != 512 || !bpb->spc || !bpb->nfats || !bpb->fat32)
		return -1;
	if (!bpb->root_cluster || bpb->root_cluster < 2)
		return -1;

	m->dev = dev;
	m->fat_bps = bpb->bps;
	m->fat_spc = bpb->spc;
	m->fat_reserved = bpb->reserved;
	m->fat_fats = bpb->nfats;
	m->fat_size = bpb->fat32;
	m->fat_root = bpb->root_cluster;
	m->fat_total = bpb->total32 ? bpb->total32 : bpb->total16;
	m->fat_data_start = m->fat_reserved + m->fat_fats * m->fat_size;
	if (!m->fat_total)
		m->fat_total = (uint32_t)dev->capacity;
	return 0;
}

static uint32_t fat_next(fs_mount_t *m, uint32_t cluster)
{
	uint32_t off = cluster * 4;
	uint32_t sector = m->fat_reserved + off / m->fat_bps;
	uint32_t idx = (off % m->fat_bps) / 4;
	uint32_t v;

	if (cluster < 2 || cluster >= 0x0ffffff8u)
		return 0;
	memset8(fat_sect, 0, sizeof(fat_sect));
	if (m->dev->read_sectors(m->dev, sector, 1, fat_sect) != 0)
		return 0;
	v = ((uint32_t *)fat_sect)[idx];
	if ((v & FAT_END_MARK) == FAT_END_MARK)
		return 0;
	return v & 0x0fffffffu;
}

static int read_chain(fs_mount_t *m, uint32_t cluster,
                      void *buf, uint32_t max, uint32_t *size)
{
	uint32_t off = 0;
	uint32_t cluster_bytes = m->fat_spc * m->fat_bps;

	while (cluster >= 2 && cluster < 0x0ffffff8u && off < max) {
		uint32_t lba = m->fat_data_start + (cluster - 2) * m->fat_spc;
		uint32_t n = cluster_bytes;
		uint32_t sectors;

		if (n > max - off)
			n = max - off;
		sectors = (n + m->fat_bps - 1) / m->fat_bps;
		if (m->dev->read_sectors(m->dev, lba, sectors,
		                         (uint8_t *)buf + off) != 0)
			return -1;
		off += sectors * m->fat_bps;
		cluster = fat_next(m, cluster);
	}
	*size = off;
	return 0;
}

static void lfn_collect(fat_lfn_t *l, uint32_t *slots)
{
	uint32_t ord = l->ord & 0x3f;
	uint32_t base;

	if (!ord || ord > 19)
		return;
	base = (ord - 1) * 13;
	for (uint32_t i = 0; i < 5; i++)
		lfn_buf[base + i] = l->name1[i * 2];
	for (uint32_t i = 0; i < 6; i++)
		lfn_buf[base + 5 + i] = l->name2[i * 2];
	for (uint32_t i = 0; i < 2; i++)
		lfn_buf[base + 11 + i] = l->name3[i * 2];
	if (ord > *slots) {
		*slots = ord;
		lfn_buf[ord * 13] = 0;
	}
}

static void short_name(fat_dirent_t *d, char *out)
{
	uint32_t n = 0;

	for (uint32_t i = 0; i < 8 && d->name[i] != ' '; i++) {
		char c = (char)d->name[i];
		if (c == 0x05)
			c = (char)0xe5;
		out[n++] = c;
	}
	if (d->name[8] != ' ') {
		out[n++] = '.';
		for (uint32_t i = 0; i < 3 && d->name[8 + i] != ' '; i++)
			out[n++] = (char)d->name[8 + i];
	}
	out[n] = 0;
}

/* FAT names are case-insensitive (both short 8.3 and long names). */
static int name_eq(const char *a, const char *b)
{
	while (*a && *b) {
		char ca = *a, cb = *b;
		if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
		if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
		if (ca != cb)
			return 0;
		a++; b++;
	}
	return *a == 0 && *b == 0;
}

static uint32_t dirent_cluster(fat_dirent_t *d)
{
	return ((uint32_t)d->first_hi << 16) | d->first_lo;
}

/* Find one entry in a directory.  Returns its cluster, size and attributes. */
static int dir_find(fs_mount_t *m, uint32_t dir_cluster, const char *name,
                    uint32_t *cluster_out, uint32_t *size_out,
                    uint32_t *attr_out)
{
	uint32_t size, off = 0, slots = 0;

	if (dir_cluster == 0)
		dir_cluster = m->fat_root;
	memset8(dir_buf, 0, sizeof(dir_buf));
	if (read_chain(m, dir_cluster, dir_buf, sizeof(dir_buf), &size) != 0)
		return -1;

	while (off + 32 <= size) {
		fat_dirent_t *d = (fat_dirent_t *)(dir_buf + off);
		char sname[16];

		if (!d->name[0])
			return -1;                       /* end of directory */
		if (d->name[0] == 0xe5 || d->attr == FAT_ATTR_VOLUME) {
			slots = 0;
			off += 32;
			continue;
		}
		if (d->attr == FAT_ATTR_LFN) {
			lfn_collect((fat_lfn_t *)d, &slots);
			off += 32;
			continue;
		}

		if (slots)
			lfn_buf[slots * 13] = 0;
		else
			short_name(d, sname);

		if (name_eq(slots ? lfn_buf : sname, name)) {
			uint32_t cl = dirent_cluster(d);
			if (cl == 0 && name_eq(name, ".."))
				cl = m->fat_root;
			if (cluster_out)
				*cluster_out = cl;
			if (size_out)
				*size_out = d->size;
			if (attr_out)
				*attr_out = d->attr;
			return 0;
		}
		slots = 0;
		off += 32;
	}
	return -1;
}

static int fat_lookup(fs_mount_t *m, const char *path, uint32_t *cluster_out,
                      uint32_t *size_out, uint32_t *attr_out)
{
	char name[64];
	uint32_t cluster = m->fat_root, size = 0, attr = FAT_ATTR_DIR;
	uint32_t j = 0;
	const char *p = path;

	if (!p)
		return -1;
	while (*p) {
		if (*p == '/') {
			if (j) {
				name[j] = 0;
				if (dir_find(m, cluster, name, &cluster, &size,
				             &attr) != 0)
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
		if (dir_find(m, cluster, name, &cluster, &size, &attr) != 0)
			return -1;
	}
	if (cluster_out)
		*cluster_out = cluster;
	if (size_out)
		*size_out = size;
	if (attr_out)
		*attr_out = attr;
	return 0;
}

int fat32_ls(fs_mount_t *m, const char *path)
{
	uint32_t cluster = m->fat_root, size, off = 0, slots = 0, count = 0;

	if (path && path[0] && fat_lookup(m, path, &cluster, 0, 0) != 0) {
		printf("  FAT32: no such path: %s\n", path);
		return -1;
	}
	memset8(dir_buf, 0, sizeof(dir_buf));
	if (read_chain(m, cluster, dir_buf, sizeof(dir_buf), &size) != 0) {
		printf("  FAT32: read directory failed\n");
		return -1;
	}

	printf("  %10s  %4s  %10s  %s\n", "cluster", "type", "size", "name");
	while (off + 32 <= size) {
		fat_dirent_t *d = (fat_dirent_t *)(dir_buf + off);
		char sname[16];

		if (!d->name[0])
			break;
		if (d->name[0] == 0xe5 || d->attr == FAT_ATTR_VOLUME) {
			slots = 0;
			off += 32;
			continue;
		}
		if (d->attr == FAT_ATTR_LFN) {
			lfn_collect((fat_lfn_t *)d, &slots);
			off += 32;
			continue;
		}
		if (slots) {
			lfn_buf[slots * 13] = 0;
		} else {
			short_name(d, sname);
		}
		printf("  %10u  %4s  %10u  %s\n", dirent_cluster(d),
		       (d->attr & FAT_ATTR_DIR) ? "dir" : "file",
		       (uint32_t)d->size, slots ? lfn_buf : sname);
		slots = 0;
		count++;
		off += 32;
	}
	printf("  %u entry(s)\n", count);
	return 0;
}

int fat32_read_file(fs_mount_t *m, const char *path,
                    void *buf, uint32_t max, uint32_t *size)
{
	uint32_t cluster, fsize, attr, got = 0;

	if (fat_lookup(m, path, &cluster, &fsize, &attr) != 0)
		return -1;
	if (attr & FAT_ATTR_DIR)
		return -1;
	if (fsize > max)
		fsize = max;
	if (read_chain(m, cluster, buf, fsize, &got) != 0)
		return -1;
	if (size)
		*size = fsize;
	return 0;
}

int fat32_cat(fs_mount_t *m, const char *path)
{
	uint32_t cluster, size, attr, got = 0;

	if (!path) {
		printf("  usage: cat <path>\n");
		return -1;
	}
	if (fat_lookup(m, path, &cluster, &size, &attr) != 0) {
		printf("  FAT32: no such file: %s\n", path);
		return -1;
	}
	if (attr & FAT_ATTR_DIR) {
		printf("  FAT32: not a regular file\n");
		return -1;
	}
	if (size > sizeof(file_buf) - 1)
		size = sizeof(file_buf) - 1;
	memset8(file_buf, 0, sizeof(file_buf));
	if (read_chain(m, cluster, file_buf, size, &got) != 0) {
		printf("  FAT32: read file failed\n");
		return -1;
	}
	file_buf[size] = 0;
	printf("%s", file_buf);
	if (size && file_buf[size - 1] != '\n')
		printf("\n");
	return 0;
}
