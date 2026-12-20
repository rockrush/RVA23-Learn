/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * gpt.c - GPT partition table support for the RVA23 test kernel.
 *
 * Parses the protective MBR/GPT header and partition-entry array, validates
 * both CRC32s, and exposes each partition as a regular block device whose
 * reads/writes are translated by adding its first LBA to the parent device.
 * gpt_create() writes a protective MBR plus primary and backup GPT with one
 * partition covering the usable disk area.
 */
#include <stdint.h>
#include "../../stdio.h"
#include "block.h"
#include "gpt.h"

#define GPT_SIG      "EFI PART"
#define LINUX_FS_GUID {0xaf,0x3d,0xc6,0x0f,0x83,0x84,0x72,0x47, \
                       0x8e,0x79,0x3d,0x69,0xd8,0x47,0x7d,0xe4}

static uint8_t sect[512];
static uint8_t entries_buf[GPT_ENTRY_SECTORS * 512];

static int gpt_load(block_device_t *dev, gpt_header_t *hdr);
static int entry_used(gpt_entry_t *e);

static void memset8(void *p, uint8_t v, uint32_t n)
{
	uint8_t *b = (uint8_t *)p;
	for (uint32_t i = 0; i < n; i++)
		b[i] = v;
}

static void memcpy8(void *d, const void *s, uint32_t n)
{
	uint8_t *dst = (uint8_t *)d;
	const uint8_t *src = (const uint8_t *)s;
	for (uint32_t i = 0; i < n; i++)
		dst[i] = src[i];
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

/* Standard CRC-32 (IEEE 802.3), polynomial 0xEDB88320. */
static uint32_t crc32(const void *data, uint32_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xffffffffu;

	for (uint32_t i = 0; i < len; i++) {
		crc ^= p[i];
		for (uint32_t j = 0; j < 8; j++)
			crc = (crc >> 1) ^
			      (0xedb88320u & (uint32_t)-(int32_t)(crc & 1u));
	}
	return crc ^ 0xffffffffu;
}

static int read_lba(block_device_t *dev, uint64_t lba, void *buf)
{
	return dev->read_sectors(dev, lba, 1, buf);
}

static int write_lba(block_device_t *dev, uint64_t lba, const void *buf)
{
	if (!dev->write_sectors)
		return -1;
	return dev->write_sectors(dev, lba, 1, buf);
}

/* Read and validate GPT header (primary copy). */
static int read_header(block_device_t *dev, gpt_header_t *hdr)
{
	gpt_header_t raw;
	uint32_t stored;

	if (!dev || !dev->present || !dev->read_sectors)
		return -1;
	if (read_lba(dev, 1, sect) != 0)
		return -1;
	if (memcmp8(sect, GPT_SIG, 8))
		return -1;

	memcpy8(&raw, sect, sizeof(raw));
	if (raw.header_size < sizeof(gpt_header_t) || raw.header_size > 512)
		return -1;
	if (raw.num_entries != GPT_NUM_ENTRIES ||
	    raw.entry_size != GPT_ENTRY_SIZE)
		return -1;

	stored = raw.header_crc;
	raw.header_crc = 0;
	if (crc32(&raw, raw.header_size) != stored)
		return -1;

	memcpy8(hdr, &raw, sizeof(*hdr));
	hdr->header_crc = stored;
	return 0;
}

static int read_entries(block_device_t *dev, gpt_header_t *hdr, void *buf)
{
	uint32_t bytes = hdr->num_entries * hdr->entry_size;
	uint32_t sectors = bytes >> 9;

	if (!bytes || sectors > GPT_ENTRY_SECTORS)
		return -1;
	if (dev->read_sectors(dev, hdr->part_lba, sectors, buf) != 0)
		return -1;
	if (crc32(buf, bytes) != hdr->entries_crc)
		return -1;
	return 0;
}

int gpt_info(block_device_t *dev, gpt_info_t *info)
{
	gpt_header_t hdr;

	if (!info)
		return -1;
	memset8(info, 0, sizeof(*info));
	info->dev = dev;
	if (read_header(dev, &hdr) != 0)
		return -1;
	info->valid = 1;
	info->entries = hdr.num_entries;
	info->entry_size = hdr.entry_size;
	info->first_usable = hdr.first_usable;
	info->last_usable = hdr.last_usable;
	memcpy8(info->disk_guid, hdr.disk_guid, 16);
	return 0;
}

/* Partition I/O: add the partition's starting LBA to the parent device. */
static int part_read(block_device_t *dev, uint64_t lba,
                     uint32_t count, void *buf)
{
	block_device_t *parent = (block_device_t *)dev->priv;

	if (!parent || lba + count > dev->capacity)
		return -1;
	return parent->read_sectors(parent, lba + dev->start_lba, count, buf);
}

static int part_write(block_device_t *dev, uint64_t lba,
                      uint32_t count, const void *buf)
{
	block_device_t *parent = (block_device_t *)dev->priv;

	if (!parent || !parent->write_sectors || lba + count > dev->capacity)
		return -1;
	return parent->write_sectors(parent, lba + dev->start_lba, count, buf);
}

static char part_letter_suffix(const char *name)
{
	/* Linux-style: "vda" -> "vda1", "nvme0n1" -> "nvme0n1p1". */
	uint32_t i = 0;
	while (name[i])
		i++;
	if (!i)
		return 0;
	return (name[i - 1] >= '0' && name[i - 1] <= '9') ? 'p' : 0;
}

static block_device_t part_devs[GPT_NUM_ENTRIES];
static char part_names[GPT_NUM_ENTRIES][24];

int gpt_scan(block_device_t *dev)
{
	gpt_header_t hdr;
	uint32_t registered = 0;

	if (dev->parent)                 /* only whole disks */
		return 0;
	if (read_header(dev, &hdr) != 0)
		return -1;
	memset8(entries_buf, 0, sizeof(entries_buf));
	if (read_entries(dev, &hdr, entries_buf) != 0)
		return -1;

	/* A re-scan must also drop partitions that were deleted or invalidated. */
	for (uint32_t i = 0; i < block_count(); ) {
		block_device_t *d = block_at(i);
		if (d->parent == dev)
			block_remove(d);
		else
			i++;
	}

	for (uint32_t i = 0; i < hdr.num_entries; i++) {
		gpt_entry_t *e = (gpt_entry_t *)(entries_buf + i * hdr.entry_size);
		block_device_t *d;
		char suffix;
		uint32_t n = 0;

		if (!e->type_guid[0] && !memcmp8(e->type_guid,
		                                e->type_guid + 1, 15))
			continue;
		if (!e->first_lba || e->last_lba <= e->first_lba)
			continue;
		if (e->last_lba > dev->capacity)
			continue;

		suffix = part_letter_suffix(dev->name);
		n = 0;
		for (uint32_t k = 0; dev->name[k] && n < 19; k++)
			part_names[i][n++] = dev->name[k];
		if (suffix)
			part_names[i][n++] = suffix;
		/* decimal index */
		{
			char digits[8];
			uint32_t dn = 0, val = i + 1;
			while (val) { digits[dn++] = (char)('0' + val % 10); val /= 10; }
			while (dn && n < 23)
				part_names[i][n++] = digits[--dn];
		}
		part_names[i][n] = 0;

		/* Re-scanning (e.g. after `part init`) must update, not duplicate. */
		d = block_by_name(part_names[i]);
		if (!d) {
			d = &part_devs[i];
			memset8(d, 0, sizeof(*d));
			d->name = part_names[i];
			d->type = "gpt-part";
			d->sector_size = 512;
			d->present = 1;
			d->read_sectors = part_read;
			d->write_sectors = part_write;
			d->priv = dev;
			d->parent = dev;
			if (block_register(d) != 0)
				continue;
		}
		d->start_lba = e->first_lba;
		d->capacity = e->last_lba - e->first_lba + 1;
		registered++;
	}
	(void)registered;
	return 0;                 /* parse succeeded, even with no partitions */
}

void gpt_init(void)
{
	uint32_t count = block_count();

	for (uint32_t i = 0; i < count; i++) {
		block_device_t *dev = block_at(i);
		gpt_info_t info;
		if (dev->parent)
			continue;
		if (gpt_info(dev, &info) == 0)
			gpt_scan(dev);
	}
}

void gpt_list(void)
{
	gpt_info_t info;
	gpt_header_t hdr;
	uint32_t parts = 0;

	printf("  %-12s %8s %12s %12s %10s\n",
	       "partition", "index", "start LBA", "end LBA", "sectors");
	for (uint32_t i = 0; i < block_count(); i++) {
		block_device_t *d = block_at(i);

		if (d->parent || gpt_load(d, &hdr) != 0)
			continue;
		for (uint32_t k = 0; k < hdr.num_entries; k++) {
			gpt_entry_t *e = (gpt_entry_t *)
				(entries_buf + k * GPT_ENTRY_SIZE);
			const char *name = "?";

			if (!entry_used(e))
				continue;
			for (uint32_t j = 0; j < block_count(); j++) {
				block_device_t *p = block_at(j);
				if (p->parent == d &&
				    p->start_lba == e->first_lba) {
					name = p->name;
					break;
				}
			}
			printf("  %-12s %8u %12lu %12lu %10lu\n",
			       name, k + 1, (uint64_t)e->first_lba,
			       (uint64_t)e->last_lba,
			       (uint64_t)(e->last_lba - e->first_lba + 1));
			parts++;
		}
	}
	if (!parts)
		printf("  no GPT partitions found\n");

	for (uint32_t i = 0; i < block_count(); i++) {
		block_device_t *d = block_at(i);
		if (d->parent)
			continue;
		if (gpt_info(d, &info) != 0)
			continue;
		printf("  GPT: %s usable LBA %lu..%lu, %u entries, %u bytes\n",
		       d->name, (uint64_t)info.first_usable,
		       (uint64_t)info.last_usable, info.entries,
		       info.entry_size);
	}
}

/* Build a GPT entry array in entries_buf with one partition. */
static void build_entries(uint64_t first, uint64_t last)
{
	gpt_entry_t *e = (gpt_entry_t *)entries_buf;
	static const uint8_t type_guid[16] = LINUX_FS_GUID;

	memset8(entries_buf, 0, sizeof(entries_buf));
	memcpy8(e->type_guid, type_guid, 16);
	for (uint32_t i = 0; i < 16; i++)
		e->unique_guid[i] = (uint8_t)(0x11 + i * 7);
	e->first_lba = first;
	e->last_lba = last;
	e->attrs = 0;
	{
		const char *name = "RVA23 data";
		uint32_t n = 0;
		while (name[n]) { e->name[n] = name[n]; n++; }
	}
}

static void build_header(gpt_header_t *hdr, block_device_t *dev,
                         uint64_t part_lba, uint64_t current,
                         uint64_t backup, uint32_t entries_crc)
{
	memset8(hdr, 0, sizeof(*hdr));
	memcpy8(hdr->signature, GPT_SIG, 8);
	hdr->revision = 0x00010000;
	hdr->header_size = sizeof(*hdr);
	hdr->header_crc = 0;
	hdr->current_lba = current;
	hdr->backup_lba = backup;
	hdr->first_usable = 34;
	hdr->last_usable = dev->capacity - 34;
	for (uint32_t i = 0; i < 16; i++)
		hdr->disk_guid[i] = (uint8_t)(0x30 + i * 3);
	hdr->part_lba = part_lba;
	hdr->num_entries = GPT_NUM_ENTRIES;
	hdr->entry_size = GPT_ENTRY_SIZE;
	hdr->entries_crc = entries_crc;
	hdr->header_crc = crc32(hdr, hdr->header_size);
}

/* Load the current header and partition array into entries_buf. */
static int gpt_load(block_device_t *dev, gpt_header_t *hdr)
{
	if (!dev || dev->parent)
		return -1;
	memset8(entries_buf, 0, sizeof(entries_buf));
	if (read_header(dev, hdr) != 0)
		return -1;
	return read_entries(dev, hdr, entries_buf);
}

/* Write the primary and backup partition arrays and headers. */
static int gpt_commit(block_device_t *dev, uint32_t entries_crc)
{
	gpt_header_t hdr;
	uint32_t sectors = GPT_ENTRY_SECTORS;
	uint64_t backup_lba = dev->capacity - 1;

	if (dev->write_sectors(dev, 2, sectors, entries_buf) != 0)
		return -1;
	build_header(&hdr, dev, 2, 1, backup_lba, entries_crc);
	memcpy8(sect, &hdr, sizeof(hdr));
	if (write_lba(dev, 1, sect) != 0)
		return -1;

	if (dev->write_sectors(dev, backup_lba - sectors,
	                       sectors, entries_buf) != 0)
		return -1;
	build_header(&hdr, dev, backup_lba - sectors, backup_lba, 1,
	             entries_crc);
	memcpy8(sect, &hdr, sizeof(hdr));
	return write_lba(dev, backup_lba, sect);
}

static int entry_used(gpt_entry_t *e)
{
	return !(!e->type_guid[0] &&
	         !memcmp8(e->type_guid, e->type_guid + 1, 15));
}

static void set_entry(gpt_entry_t *e, uint64_t first, uint64_t last,
                      const char *name)
{
	static const uint8_t type_guid[16] = LINUX_FS_GUID;

	memcpy8(e->type_guid, type_guid, 16);
	for (uint32_t i = 0; i < 16; i++)
		e->unique_guid[i] = (uint8_t)(0x21 + i * 13);
	e->first_lba = first;
	e->last_lba = last;
	e->attrs = 0;
	for (uint32_t i = 0; i < sizeof(e->name) / sizeof(e->name[0]); i++)
		e->name[i] = 0;
	{
		uint32_t n = 0;
		while (n < 36 && name[n]) {
			e->name[n] = name[n];
			n++;
		}
	}
}

static int range_ok(block_device_t *dev, uint64_t first, uint64_t last)
{
	return first >= 34 && last > first && last <= dev->capacity - 34;
}

static int no_overlap(gpt_entry_t *skip, uint64_t first, uint64_t last)
{
	for (uint32_t i = 0; i < GPT_NUM_ENTRIES; i++) {
		gpt_entry_t *e = (gpt_entry_t *)(entries_buf + i * GPT_ENTRY_SIZE);
		if (e == skip || !entry_used(e))
			continue;
		if (first <= e->last_lba && last >= e->first_lba)
			return 0;
	}
	return 1;
}

static uint32_t entries_crc(void)
{
	return crc32(entries_buf, GPT_NUM_ENTRIES * GPT_ENTRY_SIZE);
}

int gpt_add(block_device_t *dev, uint64_t first, uint64_t last)
{
	gpt_header_t hdr;

	if (gpt_load(dev, &hdr) != 0)
		return -1;
	if (!range_ok(dev, first, last) ||
	    !no_overlap(0, first, last)) {
		printf("  GPT: invalid or overlapping range %lu..%lu\n",
		       (uint64_t)first, (uint64_t)last);
		return -1;
	}
	for (uint32_t i = 0; i < hdr.num_entries; i++) {
		gpt_entry_t *e = (gpt_entry_t *)
			(entries_buf + i * GPT_ENTRY_SIZE);
		if (entry_used(e))
			continue;
		set_entry(e, first, last, "RVA23 data");
		if (gpt_commit(dev, entries_crc()) != 0)
			return -1;
		printf("  GPT: added partition %u at LBA %lu..%lu\n",
		       i + 1, (uint64_t)first, (uint64_t)last);
		return gpt_scan(dev);
	}
	printf("  GPT: partition table full\n");
	return -1;
}

int gpt_del(block_device_t *dev, uint32_t index)
{
	gpt_header_t hdr;
	gpt_entry_t *e;

	if (!index || index > GPT_NUM_ENTRIES || gpt_load(dev, &hdr) != 0)
		return -1;
	e = (gpt_entry_t *)(entries_buf + (index - 1) * GPT_ENTRY_SIZE);
	if (!entry_used(e)) {
		printf("  GPT: partition %u is unused\n", index);
		return -1;
	}
	memset8(e, 0, GPT_ENTRY_SIZE);
	if (gpt_commit(dev, entries_crc()) != 0)
		return -1;
	printf("  GPT: deleted partition %u\n", index);
	return gpt_scan(dev);
}

int gpt_resize(block_device_t *dev, uint32_t index,
               uint64_t first, uint64_t last)
{
	gpt_header_t hdr;
	gpt_entry_t *e;

	if (!index || index > GPT_NUM_ENTRIES || gpt_load(dev, &hdr) != 0)
		return -1;
	e = (gpt_entry_t *)(entries_buf + (index - 1) * GPT_ENTRY_SIZE);
	if (!entry_used(e)) {
		printf("  GPT: partition %u is unused\n", index);
		return -1;
	}
	if (!first)                      /* 0 means keep the current start */
		first = e->first_lba;
	if (!range_ok(dev, first, last) || !no_overlap(e, first, last)) {
		printf("  GPT: invalid or overlapping range %lu..%lu\n",
		       (uint64_t)first, (uint64_t)last);
		return -1;
	}
	e->first_lba = first;
	e->last_lba = last;
	if (gpt_commit(dev, entries_crc()) != 0)
		return -1;
	printf("  GPT: resized partition %u to LBA %lu..%lu\n",
	       index, (uint64_t)first, (uint64_t)last);
	return gpt_scan(dev);
}

uint64_t gpt_end_lba(block_device_t *dev)
{
	if (!dev || dev->capacity < 4096)
		return 0;
	/* Align down to a 2048-sector boundary so sgdisk sees no warning. */
	return ((dev->capacity - 34) / 2048) * 2048 - 1;
}

int gpt_create(block_device_t *dev)
{
	uint64_t first, last;
	uint32_t entries_crc_val;

	if (!dev || dev->parent || !dev->write_sectors)
		return -1;
	if (dev->capacity < 4096) {
		printf("  GPT: device too small (%lu sectors)\n",
		       (uint64_t)dev->capacity);
		return -1;
	}

	/* Protective MBR: one 0xEE entry covering the whole disk. */
	memset8(sect, 0, sizeof(sect));
	sect[0x1be + 4] = 0xee;          /* partition type */
	sect[0x1be + 5] = 1;             /* start CHS */
	sect[0x1be + 6] = 0;
	sect[0x1be + 7] = 0;
	sect[0x1be + 8] = 0xfe;          /* end CHS */
	sect[0x1be + 9] = 0xff;
	sect[0x1be + 10] = 0xff;
	{
		uint64_t size = dev->capacity - 1;
		if (size > 0xffffffffu)
			size = 0xffffffffu;
		sect[0x1be + 11] = (uint8_t)size;
		sect[0x1be + 12] = (uint8_t)(size >> 8);
		sect[0x1be + 13] = (uint8_t)(size >> 16);
		sect[0x1be + 14] = (uint8_t)(size >> 24);
	}
	sect[510] = 0x55;
	sect[511] = 0xaa;
	if (write_lba(dev, 0, sect) != 0)
		return -1;

	first = 2048;                    /* 1 MiB alignment */
	last = gpt_end_lba(dev);
	build_entries(first, last);
	entries_crc_val = entries_crc();
	if (gpt_commit(dev, entries_crc_val) != 0)
		return -1;

	printf("  GPT: created on %s, one partition LBA %lu..%lu\n",
	       dev->name, (uint64_t)first, (uint64_t)last);
	return 0;
}
