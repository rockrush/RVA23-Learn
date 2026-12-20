/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_PCIE_H
#define RVA23_EFIBOOT_PCIE_H

#include <stdint.h>
#include "../../../bootloader/boot.h"

#define RVA23_PCIE_ECAM_BASE 0x30000000UL	/* QEMU virt places the GPEX ECAM at 0x30000000. */

/* Read/write 32-bit PCI configuration-space registers via ECAM. */
uint32_t pcie_cfg_read(uint32_t bus, uint32_t dev, uint32_t func, uint32_t off);
void pcie_cfg_write(uint32_t bus, uint32_t dev, uint32_t func, uint32_t off, uint32_t val);

/* Enumerate PCI/PCIe devices via ECAM and print a table to the console. */
void cmd_pcie(int argc, char **argv, const rva23_boot_info_t *bi);

#endif /* RVA23_EFIBOOT_PCIE_H */
