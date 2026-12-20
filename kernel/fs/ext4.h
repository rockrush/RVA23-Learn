/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_EXT4_H
#define RVA23_EFIBOOT_EXT4_H

#include <stdint.h>
#include "fs.h"

#define EXT4_SUPER_MAGIC        0xEF53
#define EXT4_EXT_MAGIC          0xF30A
#define EXT4_VALID_FS           0x0001
#define EXT4_ERROR_FS           0x0002

#define EXT4_FEAT_INCOMPAT_FILETYPE 0x0002
#define EXT4_FEAT_INCOMPAT_EXTENTS  0x0040
#define EXT4_FEAT_INCOMPAT_64BIT    0x0080

#define EXT4_FL_EXTENTS         0x00080000

#define EXT4_INODE_ROOT         2
#define EXT4_INODE_LOST_FOUND   11
#define EXT4_INODE_FIRST_DATA   12

#define EXT4_FILETYPE_DIR       2
#define EXT4_FILETYPE_REG       1

/* ext4 superblock (1024 bytes at byte offset 1024 of block 0). */
typedef struct {
	uint32_t inodes_count;        /* 0x00 */
	uint32_t blocks_lo;           /* 0x04 */
	uint32_t r_blocks_lo;         /* 0x08 */
	uint32_t free_blocks_lo;      /* 0x0C */
	uint32_t free_inodes;         /* 0x10 */
	uint32_t first_data_block;    /* 0x14 */
	uint32_t log_block_size;      /* 0x18 */
	uint32_t log_cluster_size;    /* 0x1C */
	uint32_t blocks_per_group;    /* 0x20 */
	uint32_t clusters_per_group;  /* 0x24 */
	uint32_t inodes_per_group;    /* 0x28 */
	uint32_t mtime;               /* 0x2C */
	uint32_t wtime;               /* 0x30 */
	uint16_t mnt_count;           /* 0x34 */
	int16_t  max_mnt_count;       /* 0x36 */
	uint16_t magic;               /* 0x38 */
	uint16_t state;               /* 0x3A */
	uint16_t errors;              /* 0x3C */
	uint16_t minor_rev;           /* 0x3E */
	uint32_t lastcheck;           /* 0x40 */
	uint32_t checkinterval;       /* 0x44 */
	uint32_t creator_os;          /* 0x48 */
	uint32_t rev_level;           /* 0x4C */
	uint16_t def_resuid;          /* 0x50 */
	uint16_t def_resgid;          /* 0x52 */
	uint32_t first_ino;           /* 0x54 */
	uint16_t inode_size;          /* 0x58 */
	uint16_t block_group_nr;      /* 0x5A */
	uint32_t feat_compat;         /* 0x5C */
	uint32_t feat_incompat;       /* 0x60 */
	uint32_t feat_ro_compat;      /* 0x64 */
	uint8_t  uuid[16];            /* 0x68 */
	uint8_t  volume_name[16];     /* 0x78 */
	uint8_t  last_mounted[64];    /* 0x88 */
	uint32_t alg_usage;           /* 0xC8 */
	uint8_t  prealloc_blocks;     /* 0xCC */
	uint8_t  prealloc_dir_blocks; /* 0xCD */
	uint16_t reserved_gdt;        /* 0xCE */
	uint8_t  journal_uuid[16];    /* 0xD0 */
	uint32_t journal_inum;        /* 0xE0 */
	uint32_t journal_dev;         /* 0xE4 */
	uint32_t last_orphan;         /* 0xE8 */
	uint32_t hash_seed[4];        /* 0xEC */
	uint8_t  def_hash_version;    /* 0xFC */
	uint8_t  jnl_backup_type;     /* 0xFD */
	uint16_t desc_size;           /* 0xFE */
	uint32_t default_mount_opts;  /* 0x100 */
	uint32_t first_meta_bg;       /* 0x104 */
	uint32_t mkfs_time;           /* 0x108 */
	uint32_t jnl_blocks[17];      /* 0x10C */
	uint32_t blocks_hi;           /* 0x150 */
	uint32_t r_blocks_hi;         /* 0x154 */
	uint32_t free_blocks_hi;      /* 0x158 */
	uint16_t min_extra_isize;     /* 0x15C */
	uint16_t want_extra_isize;    /* 0x15E */
	uint32_t flags;               /* 0x160 */
	uint8_t  reserved[0x1FC - 0x164];
	uint32_t checksum;            /* 0x1FC */
} __attribute__((packed)) ext4_sb_t;

/* Block group descriptor (first 32 bytes are used without 64BIT/Csum). */
typedef struct {
	uint32_t block_bitmap;        /* 0x00 */
	uint32_t inode_bitmap;        /* 0x04 */
	uint32_t inode_table;         /* 0x08 */
	uint16_t free_blocks;         /* 0x0C */
	uint16_t free_inodes;         /* 0x0E */
	uint16_t used_dirs;           /* 0x10 */
	uint16_t flags;               /* 0x12 */
	uint8_t  reserved[20];        /* 0x14..0x27 */
} __attribute__((packed)) ext4_gd_t;

/* ext4 inode (256 bytes). */
typedef struct {
	uint16_t mode;                /* 0x00 */
	uint16_t uid;                 /* 0x02 */
	uint32_t size_lo;             /* 0x04 */
	uint32_t atime;               /* 0x08 */
	uint32_t ctime;               /* 0x0C */
	uint32_t mtime;               /* 0x10 */
	uint32_t dtime;               /* 0x14 */
	uint16_t gid;                 /* 0x18 */
	uint16_t links;               /* 0x1A */
	uint32_t blocks_lo;           /* 0x1C */
	uint32_t flags;               /* 0x20 */
	uint32_t osd1;                /* 0x24 */
	uint32_t block[15];           /* 0x28..0x63 */
	uint32_t generation;          /* 0x64 */
	uint32_t file_acl;            /* 0x68 */
	uint32_t size_high;           /* 0x6C */
	uint32_t faddr;               /* 0x70 */
	uint8_t  reserved[0x80 - 0x74];
	uint8_t  extra[0x100 - 0x80]; /* total 256 bytes */
} __attribute__((packed)) ext4_inode_t;

/* Directory entry header; the name follows immediately. */
typedef struct {
	uint32_t inode;
	uint16_t rec_len;
	uint8_t  name_len;
	uint8_t  file_type;
} __attribute__((packed)) ext4_dirent_t;

/* Extent tree header and leaf entry (12 bytes each). */
typedef struct {
	uint16_t magic;
	uint16_t entries;
	uint16_t max;
	uint16_t depth;
	uint32_t generation;
} __attribute__((packed)) ext4_ext_hdr_t;

typedef struct {
	uint32_t block;
	uint16_t len;
	uint16_t start_hi;
	uint32_t start_lo;
} __attribute__((packed)) ext4_extent_t;

/* Probe a block device for an ext4 superblock and fill the mount struct. */
int ext4_probe(block_device_t *dev, fs_mount_t *m);

/* Internal helpers shared by ext4.c and mkfs.c. */
int ext4_read_block(block_device_t *dev, uint32_t block_size,
                    uint32_t block, void *buf);
int ext4_write_block(block_device_t *dev, uint32_t block_size,
                     uint32_t block, const void *buf);
void *ext4_memset(void *p, int c, uint32_t n);
void *ext4_memcpy(void *d, const void *s, uint32_t n);
uint32_t ext4_block_of_inode(fs_mount_t *m, uint32_t ino, void *buf);
int ext4_map_block(fs_mount_t *m, ext4_inode_t *inode,
                   uint32_t logical, uint32_t *physical);
int ext4_read_inode_data(fs_mount_t *m, ext4_inode_t *inode,
                         void *buf, uint32_t max, uint32_t *size);
int ext4_lookup(fs_mount_t *m, const char *path, uint32_t *ino);
void ext4_read_inode(fs_mount_t *m, uint32_t ino, ext4_inode_t *inode);

#endif /* RVA23_EFIBOOT_EXT4_H */
