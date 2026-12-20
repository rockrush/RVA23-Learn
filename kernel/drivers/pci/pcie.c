/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * PCIe enumeration through the GPEX ECAM window.
 *
 * Reads configuration space directly (no UEFI services, no PCI driver).
 * ECAM address = base + (bus << 20) | (dev << 15) | (func << 12) | offset.
 */
#include <stdint.h>
#include "pcie.h"
#include "../../stdio.h"

#define PCI_VENDOR_ID	0x00
#define PCI_COMMAND	0x04
#define PCI_CLASS_CODE	0x08
#define PCI_HEADER_TYPE	0x0c
#define PCI_BAR0	0x10

uint32_t pcie_cfg_read(uint32_t bus, uint32_t dev, uint32_t func, uint32_t off)
{
	uintptr_t addr = RVA23_PCIE_ECAM_BASE + ((uintptr_t)bus << 20) + ((uintptr_t)dev << 15) +
	                 ((uintptr_t)func << 12) + off;
	return *(volatile uint32_t *)addr;
}

void pcie_cfg_write(uint32_t bus, uint32_t dev, uint32_t func, uint32_t off, uint32_t val)
{
	uintptr_t addr = RVA23_PCIE_ECAM_BASE + ((uintptr_t)bus << 20) + ((uintptr_t)dev << 15) +
	                 ((uintptr_t)func << 12) + off;
	*(volatile uint32_t *)addr = val;
}

static const char *class_name(uint8_t base)
{
	switch (base) {
	case 0x00: return "unclass";
	case 0x01: return "storage";
	case 0x02: return "network";
	case 0x03: return "display";
	case 0x04: return "multimed";
	case 0x06: return "bridge  ";
	case 0x0c: return "serial  ";
	default:   return "other   ";
	}
}

void cmd_pcie(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	uint32_t found = 0;

	printf("\n  PCIe ECAM @ 0x%08lX\n", (uint64_t)RVA23_PCIE_ECAM_BASE);
	printf("  BDF      Vendor:Device  Class       Hdr  Command  BAR0\n");
	printf("  -------  ------------  ----------  ---  -------  ----------------\n");

	for (uint32_t bus = 0; bus < 8; bus++) {
		for (uint32_t dev = 0; dev < 32; dev++) {
			for (uint32_t func = 0; func < 8; func++) {
				uint32_t id = pcie_cfg_read(bus, dev, func, PCI_VENDOR_ID);
				uint16_t vendor = id & 0xffff;
				uint16_t device = (id >> 16) & 0xffff;
				uint32_t cls, hdr, cmd, bar0, bar1;
				uint64_t bar;
				uint8_t base, sub, prog;

				if (vendor == 0xffff || vendor == 0)
					continue;

				cls = pcie_cfg_read(bus, dev, func, PCI_CLASS_CODE);
				hdr = pcie_cfg_read(bus, dev, func, PCI_HEADER_TYPE);
				cmd = pcie_cfg_read(bus, dev, func, PCI_COMMAND);
				bar0 = pcie_cfg_read(bus, dev, func, PCI_BAR0);
				bar1 = pcie_cfg_read(bus, dev, func, PCI_BAR0 + 4);
				if (bar0 & 1)
					bar = bar0 & ~3U;	/* I/O BAR */
				else if ((bar0 & 6) == 4)
					bar = (bar0 & ~0xfU) | ((uint64_t)bar1 << 32); /* 64-bit MEM */
				else
					bar = bar0 & ~0xfU;	/* 32-bit MEM */
				prog = cls & 0xff;
				sub = (cls >> 8) & 0xff;
				base = (cls >> 24) & 0xff;

				printf("  %02X:%02X.%X  %04X:%04X  %s %02X/%02X  %02X   %04X    %016lX\n",
				       bus, dev, func, vendor, device, class_name(base), sub, prog,
				       hdr & 0x7f, cmd & 0xffff, bar);
				found++;

				/* Single-function device: skip functions 1..7. */
				if (func == 0 && !(hdr & 0x80))
					break;
			}
		}
	}

	printf("  %d device(s) found\n", found);
}
