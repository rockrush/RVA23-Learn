/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_FAT32_H
#define RVA23_EFIBOOT_FAT32_H

#include <stdint.h>
#include "fs.h"

/* Parse a FAT32 boot sector and fill the FAT-specific mount fields. */
int fat32_probe(block_device_t *dev, fs_mount_t *m);

/* Directory listing and file printing. */
int fat32_ls(fs_mount_t *m, const char *path);
int fat32_cat(fs_mount_t *m, const char *path);

#endif /* RVA23_EFIBOOT_FAT32_H */
