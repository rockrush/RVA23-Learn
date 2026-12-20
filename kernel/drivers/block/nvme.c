/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * nvme.c - minimal NVMe driver for QEMU's NVMe PCIe device.
 *
 * Discovers a PCI class 01/02/02 controller via the GPEX ECAM, enables its
 * MMIO BAR, brings the controller up, creates an I/O queue pair and registers
 * namespace 1 with the generic block layer.  Only the synchronous READ
 * command is implemented; the shell's `blk read` uses it.
 */
#include <stdint.h>
#include "../pci/pcie.h"
#include "../../stdio.h"
#include "block.h"
#include "nvme.h"

/* PCI class: mass storage / non-volatile memory / NVM Express (0x010802) */
#define PCI_CLASS_STORAGE 0x01
#define PCI_CLASS_NVME    0x08
#define PCI_PROG_NVME     0x02

#define PCI_COMMAND       0x04
#define PCI_BAR0          0x10

/* Controller registers (BAR0 offsets) */
#define NVME_CAP          0x00
#define NVME_CSTS         0x1c
#define NVME_CC           0x14
#define NVME_AQA          0x24
#define NVME_ASQ          0x28
#define NVME_ACQ          0x30
#define NVME_DOORBELL     0x1000

/* CC bit positions (NVMe 1.4): EN=0, CSS=4, MPS=7, IOSQES=16, IOCQES=20. */
#define CC_EN             (1u << 0)
#define CC_CSS(x)         ((uint32_t)(x) << 4)
#define CC_MPS(x)         ((uint32_t)(x) << 7)
#define CC_IOSQES(x)      ((uint32_t)(x) << 16)
#define CC_IOCQES(x)      ((uint32_t)(x) << 20)
#define CSTS_RDY          (1u << 0)

/* Admin opcodes */
#define ADM_CREATE_IO_SQ  0x01
#define ADM_CREATE_IO_CQ  0x05
#define ADM_IDENTIFY      0x06

/* I/O opcodes */
#define IO_READ           0x02
#define IO_WRITE          0x01

#define AQ_DEPTH          16
#define IO_DEPTH          16
#define SECTOR_SIZE       512
#define IO_QID            1
#define TIMEOUT           500000000u

typedef struct {
	uint8_t opcode, flags;
	uint16_t cid;
	uint32_t nsid;
	uint64_t res1;      /* offset 8  */
	uint64_t mptr;      /* offset 16 */
	uint64_t prp1;      /* offset 24 */
	uint64_t prp2;      /* offset 32 */
	uint32_t cdw10, cdw11, cdw12, cdw13, cdw14, cdw15; /* 40..63 */
} __attribute__((packed)) nvme_sqe_t;   /* 64 bytes */

typedef struct {
	uint32_t dw0, dw1, dw2, dw3;         /* dw3 bit 16 = phase */
} __attribute__((packed)) nvme_cqe_t;   /* 16 bytes */

typedef struct {
	volatile uint8_t *mmio;
	uint32_t db_stride;
	uint32_t nsid;
	uint32_t sector_size;
	uint16_t cid;
	uint32_t admin_phase, io_phase;
	uint32_t admin_head, admin_tail;
	uint32_t io_head, io_tail;
	uint8_t data[SECTOR_SIZE];
	uint8_t wdata[SECTOR_SIZE];
} nvme_priv_t;

/* All queue memory is physically contiguous and page aligned. */
static nvme_sqe_t asq[AQ_DEPTH]
	__attribute__((aligned(4096), section(".bss")));
static nvme_cqe_t acq[AQ_DEPTH]
	__attribute__((aligned(4096), section(".bss")));
static nvme_sqe_t io_sq[IO_DEPTH]
	__attribute__((aligned(4096), section(".bss")));
static nvme_cqe_t io_cq[IO_DEPTH]
	__attribute__((aligned(4096), section(".bss")));
static uint8_t identify_buf[4096]
	__attribute__((aligned(4096), section(".bss")));

static nvme_priv_t priv;
static block_device_t bdev;
static int ready;

static uint32_t rd32(volatile uint8_t *p, uint32_t off)
{
	return *(volatile uint32_t *)(p + off);
}

static uint64_t rd64(volatile uint8_t *p, uint32_t off)
{
	return *(volatile uint64_t *)(p + off);
}

static void wr32(volatile uint8_t *p, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(p + off) = v;
}

static void wr64(volatile uint8_t *p, uint32_t off, uint64_t v)
{
	*(volatile uint64_t *)(p + off) = v;
}

static void clear_sqe(nvme_sqe_t *sqe)
{
	for (uint32_t i = 0; i < sizeof(*sqe); i++)
		((uint8_t *)sqe)[i] = 0;
}

/* Submit one admin command, wait for its completion, return its status.
 * Only slot 0 of each queue is reused, so the phase bit toggles per command. */
static int admin_cmd(nvme_priv_t *p, nvme_sqe_t *cmd, nvme_cqe_t *cqe)
{
	volatile nvme_cqe_t *slot = &acq[p->admin_head];

	cmd->cid = p->cid++;
	cmd->flags = 0;
	for (uint32_t i = 0; i < sizeof(*cmd); i++)
		((uint8_t *)&asq[p->admin_tail])[i] = ((uint8_t *)cmd)[i];
	p->admin_tail = (p->admin_tail + 1) % AQ_DEPTH;

	__asm__ volatile ("fence rw, rw" ::: "memory");
	wr32(p->mmio, NVME_DOORBELL, p->admin_tail); /* admin SQ tail */

	for (uint32_t i = 0; i < TIMEOUT; i++) {
		if (((slot->dw3 >> 16) & 1u) == p->admin_phase)
			break;
		__asm__ volatile ("nop");
	}
	if (((slot->dw3 >> 16) & 1u) != p->admin_phase)
		return -1;

	cqe->dw0 = slot->dw0;
	cqe->dw1 = slot->dw1;
	cqe->dw2 = slot->dw2;
	cqe->dw3 = slot->dw3;
	p->admin_head = (p->admin_head + 1) % AQ_DEPTH;
	if (!p->admin_head)
		p->admin_phase ^= 1;
	wr32(p->mmio, NVME_DOORBELL + p->db_stride, p->admin_head);
	return ((cqe->dw3 >> 17) & 0x7fffu) ? -1 : 0;
}

static int io_cmd(nvme_priv_t *p, nvme_sqe_t *cmd, nvme_cqe_t *cqe)
{
	volatile nvme_cqe_t *slot = &io_cq[p->io_head];

	/* The caller has already zeroed and filled in the command. */
	cmd->nsid = p->nsid;
	cmd->cid = p->cid++;
	cmd->flags = 0;
	for (uint32_t i = 0; i < sizeof(*cmd); i++)
		((uint8_t *)&io_sq[p->io_tail])[i] = ((uint8_t *)cmd)[i];
	p->io_tail = (p->io_tail + 1) % IO_DEPTH;

	__asm__ volatile ("fence rw, rw" ::: "memory");
	wr32(p->mmio, NVME_DOORBELL + 2u * p->db_stride, p->io_tail);

	for (uint32_t i = 0; i < TIMEOUT; i++) {
		if (((slot->dw3 >> 16) & 1u) == p->io_phase)
			break;
		__asm__ volatile ("nop");
	}
	if (((slot->dw3 >> 16) & 1u) != p->io_phase) {
		printf("  nvme io timeout cqe=%08X/%08X/%08X/%08X\n",
		       slot->dw0, slot->dw1, slot->dw2, slot->dw3);
		return -1;
	}

	cqe->dw0 = slot->dw0;
	cqe->dw1 = slot->dw1;
	cqe->dw2 = slot->dw2;
	cqe->dw3 = slot->dw3;
	p->io_head = (p->io_head + 1) % IO_DEPTH;
	if (!p->io_head)
		p->io_phase ^= 1;
	wr32(p->mmio, NVME_DOORBELL + 3u * p->db_stride, p->io_head);
	{
		uint32_t st = (cqe->dw3 >> 17) & 0x7fffu;
		if (st)
			printf("  nvme io status=%X\n", st);
		return st ? -1 : 0;
	}
}

static int nvme_read(block_device_t *dev, uint64_t lba,
                     uint32_t count, void *buf)
{
	nvme_priv_t *p = (nvme_priv_t *)dev->priv;
	uint8_t *out = (uint8_t *)buf;
	nvme_sqe_t cmd;
	nvme_cqe_t cqe;

	if (!ready || !p || !count || !buf)
		return -1;

	for (uint32_t s = 0; s < count; s++) {
		clear_sqe(&cmd);
		cmd.opcode = IO_READ;
		cmd.nsid = p->nsid;
		cmd.prp1 = (uint64_t)(uintptr_t)p->data;
		cmd.cdw10 = (uint32_t)(lba + s);
		cmd.cdw11 = (uint32_t)((lba + s) >> 32);
		cmd.cdw12 = 0;                     /* 1 block */
		if (io_cmd(p, &cmd, &cqe) != 0)
			return -1;
		for (uint32_t i = 0; i < p->sector_size; i++)
			out[s * p->sector_size + i] = p->data[i];
	}
	return 0;
}

static int nvme_write(block_device_t *dev, uint64_t lba,
                      uint32_t count, const void *buf)
{
	nvme_priv_t *p = (nvme_priv_t *)dev->priv;
	const uint8_t *in = (const uint8_t *)buf;
	nvme_sqe_t cmd;
	nvme_cqe_t cqe;

	if (!ready || !p || !count || !buf)
		return -1;

	for (uint32_t s = 0; s < count; s++) {
		for (uint32_t i = 0; i < p->sector_size; i++)
			p->wdata[i] = in[s * p->sector_size + i];

		clear_sqe(&cmd);
		cmd.opcode = IO_WRITE;
		cmd.nsid = p->nsid;
		cmd.prp1 = (uint64_t)(uintptr_t)p->wdata;
		cmd.cdw10 = (uint32_t)(lba + s);
		cmd.cdw11 = (uint32_t)((lba + s) >> 32);
		cmd.cdw12 = 0;                     /* 1 block */
		if (io_cmd(p, &cmd, &cqe) != 0)
			return -1;
	}
	return 0;
}

static void zero_queues(void)
{
	for (uint32_t i = 0; i < sizeof(nvme_sqe_t) * AQ_DEPTH; i++)
		((uint8_t *)asq)[i] = 0;
	for (uint32_t i = 0; i < sizeof(nvme_cqe_t) * AQ_DEPTH; i++)
		((uint8_t *)acq)[i] = 0;
	for (uint32_t i = 0; i < sizeof(nvme_sqe_t) * IO_DEPTH; i++)
		((uint8_t *)io_sq)[i] = 0;
	for (uint32_t i = 0; i < sizeof(nvme_cqe_t) * IO_DEPTH; i++)
		((uint8_t *)io_cq)[i] = 0;
	for (uint32_t i = 0; i < sizeof(identify_buf); i++)
		identify_buf[i] = 0;
}

void nvme_init(void)
{
	uint32_t bus, dev, func;
	int found = 0;

	for (bus = 0; bus < 8 && !found; bus++) {
		for (dev = 0; dev < 32 && !found; dev++) {
			for (func = 0; func < 8 && !found; func++) {
				uint32_t id = pcie_cfg_read(bus, dev, func, 0x00);
				uint32_t cls, bar0, bar1, cmd;
				uint64_t bar;

				if ((id & 0xffff) == 0xffff || (id & 0xffff) == 0)
					continue;
				cls = pcie_cfg_read(bus, dev, func, 0x08);
				if (((cls >> 24) & 0xff) != PCI_CLASS_STORAGE ||
				    ((cls >> 16) & 0xff) != PCI_CLASS_NVME ||
				    (cls & 0xff) != PCI_PROG_NVME)
					continue;

				bar0 = pcie_cfg_read(bus, dev, func, PCI_BAR0);
				bar1 = pcie_cfg_read(bus, dev, func, PCI_BAR0 + 4);
				bar = (bar0 & 6) == 4 ?
				      (bar0 & ~0xfU) | ((uint64_t)bar1 << 32) :
				      (bar0 & ~0xfU);

				cmd = pcie_cfg_read(bus, dev, func, PCI_COMMAND);
				pcie_cfg_write(bus, dev, func, PCI_COMMAND,
				               cmd | 0x07); /* mem + bus master */

				printf("  NVMe %02X:%02X.%X BAR0 0x%016lX\n",
				       bus, dev, func, bar);

				zero_queues();
				priv.mmio = (volatile uint8_t *)(uintptr_t)bar;
				found = 1;
			}
		}
	}

	if (!found)
		return;

	{
		uint64_t cap = rd64(priv.mmio, NVME_CAP);
		uint32_t dstrd = (uint32_t)((cap >> 32) & 0xf);
		uint32_t db = 4u << dstrd;
		uint32_t cc, timeout;
		nvme_sqe_t cmd;
		nvme_cqe_t cqe;
		uint64_t nsze;
		uint32_t lbaf;

		priv.db_stride = db;
		priv.nsid = 1;
		priv.cid = 1;
		priv.admin_phase = 1;
		priv.io_phase = 1;
		priv.admin_head = priv.admin_tail = 0;
		priv.io_head = priv.io_tail = 0;
		priv.sector_size = SECTOR_SIZE;

		/* Disable the controller if the firmware left it running. */
		wr32(priv.mmio, NVME_CC, 0);
		for (timeout = 0; timeout < TIMEOUT; timeout++)
			if (!(rd32(priv.mmio, NVME_CSTS) & CSTS_RDY))
				break;
		if (rd32(priv.mmio, NVME_CSTS) & CSTS_RDY) {
			printf("  NVMe: controller did not stop\n");
			return;
		}

		/* CC.MPS is the exponent of the page size we use: 0 = 4096 bytes.
		 * QEMU supports SQE=64 (IOSQES=6) and CQE=16 (IOCQES=4). */
		cc = CC_CSS(0) | CC_MPS(0) | CC_IOSQES(6) | CC_IOCQES(4);
		wr32(priv.mmio, NVME_CC, cc);          /* EN still 0 */

		/* Admin queues: 16 entries each, physically contiguous. */
		wr32(priv.mmio, NVME_AQA, 15u | (15u << 16));
		wr64(priv.mmio, NVME_ASQ, (uint64_t)(uintptr_t)asq);
		wr64(priv.mmio, NVME_ACQ, (uint64_t)(uintptr_t)acq);

		wr32(priv.mmio, NVME_CC, cc | CC_EN);
		for (timeout = 0; timeout < TIMEOUT; timeout++)
			if (rd32(priv.mmio, NVME_CSTS) & CSTS_RDY)
				break;
		if (!(rd32(priv.mmio, NVME_CSTS) & CSTS_RDY)) {
			printf("  NVMe: controller not ready (CSTS=0x%X)\n",
			       rd32(priv.mmio, NVME_CSTS));
			return;
		}

		/* IDENTIFY Namespace: capacity and LBA format for nsid 1. */
		clear_sqe(&cmd);
		cmd.opcode = ADM_IDENTIFY;
		cmd.nsid = 1;
		cmd.prp1 = (uint64_t)(uintptr_t)identify_buf;
		cmd.cdw10 = 0;                     /* CNS = namespace */
		if (admin_cmd(&priv, &cmd, &cqe) != 0) {
			printf("  NVMe: identify namespace failed\n");
			return;
		}
		nsze = *(uint64_t *)identify_buf;  /* IDENTIFY NS: nsze at byte 0 */
		lbaf = identify_buf[128 + 2];      /* LBAF[0].ds (LBA data shift) */
		if (lbaf >= 9 && lbaf <= 12)
			priv.sector_size = 1u << lbaf;

		/* Create I/O completion queue 1 and submission queue 1. */
		clear_sqe(&cmd);
		cmd.opcode = ADM_CREATE_IO_CQ;
		cmd.prp1 = (uint64_t)(uintptr_t)io_cq;
		cmd.cdw10 = IO_QID | ((IO_DEPTH - 1) << 16);
		cmd.cdw11 = 1;                     /* PC=1: physically contiguous */
		if (admin_cmd(&priv, &cmd, &cqe) != 0) {
			printf("  NVMe: create I/O CQ failed\n");
			return;
		}

		clear_sqe(&cmd);
		cmd.opcode = ADM_CREATE_IO_SQ;
		cmd.prp1 = (uint64_t)(uintptr_t)io_sq;
		cmd.cdw10 = IO_QID | ((IO_DEPTH - 1) << 16);
		cmd.cdw11 = 1u | ((uint32_t)IO_QID << 16); /* PC=1, CQID in high 16 */
		if (admin_cmd(&priv, &cmd, &cqe) != 0) {
			printf("  NVMe: create I/O SQ failed\n");
			return;
		}

		bdev.name = "nvme0n1";
		bdev.type = "nvme";
		bdev.capacity = nsze;
		bdev.sector_size = priv.sector_size;
		bdev.present = 1;
		bdev.read_sectors = nvme_read;
		bdev.write_sectors = nvme_write;
		bdev.priv = &priv;
		if (block_register(&bdev) != 0) {
			printf("  NVMe: block registry full\n");
			return;
		}
		ready = 1;

		printf("  nvme0n1: %lu sectors x %u bytes (%lu MiB)\n",
		       (uint64_t)nsze, priv.sector_size,
		       ((uint64_t)nsze * priv.sector_size) >> 20);
	}
}
