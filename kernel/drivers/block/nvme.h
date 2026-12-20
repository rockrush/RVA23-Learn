/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_NVME_H
#define RVA23_EFIBOOT_NVME_H

/* Probe the PCIe bus for an NVMe controller and register it as a block
 * device.  Safe to call when no NVMe controller is present. */
void nvme_init(void);

#endif /* RVA23_EFIBOOT_NVME_H */
