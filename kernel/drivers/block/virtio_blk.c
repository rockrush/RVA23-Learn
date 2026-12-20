/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * virtio_blk.c - minimal virtio-blk driver over QEMU virt's virtio-mmio bus.
 *
 * QEMU virt exposes up to eight virtio-mmio transports at 0x10001000 with a
 * 0x1000-byte stride.  This driver probes each slot, initialises block
 * devices (device id 2), sets up a single request virtqueue and registers
 * them with the generic block layer.  Both the transitional (version 1) and
 * the modern (version 2) register layouts are supported.
 */
#include <stdint.h>
#include "block.h"
#include "stdio.h"
#include "virtio_blk.h"

#define VIRTIO_MMIO_BASE    0x10001000UL
#define VIRTIO_MMIO_STRIDE  0x1000UL
#define VIRTIO_MMIO_SLOTS   8

/* Common registers (both layouts) */
#define VIRTIO_MMIO_MAGIC       0x000
#define VIRTIO_MMIO_VERSION     0x004
#define VIRTIO_MMIO_DEVICE_ID   0x008
#define VIRTIO_MMIO_CONFIG      0x100

/* Legacy (version 1) registers */
#define Vreg_HOST_FEATURES      0x010
#define Vreg_GUEST_FEATURES     0x020
#define Vreg_GUEST_PAGE_SIZE    0x028
#define Vreg_QUEUE_SEL          0x030
#define Vreg_QUEUE_NUM_MAX      0x034
#define Vreg_QUEUE_NUM          0x038
#define Vreg_QUEUE_ALIGN        0x03c
#define Vreg_QUEUE_PFN          0x040
#define Vreg_QUEUE_READY        0x044
#define Vreg_QUEUE_NOTIFY       0x050
#define Vreg_STATUS             0x070

/* Modern (version 2) registers */
#define Vmod_DEVICE_FEATURES    0x010
#define Vmod_DRIVER_FEATURES    0x020
#define Vmod_STATUS             0x030
#define Vmod_QUEUE_SEL          0x034
#define Vmod_QUEUE_NUM          0x038
#define Vmod_QUEUE_DESC         0x040
#define Vmod_QUEUE_DRV          0x048
#define Vmod_QUEUE_DEV          0x050
#define Vmod_QUEUE_EN           0x060
#define Vmod_QUEUE_NOTIFY       0x070

#define VIRTIO_MAGIC_VALUE      0x74726976U
#define VIRTIO_ID_BLOCK         2U

#define S_ACKNOWLEDGE 1
#define S_DRIVER      2
#define S_DRIVER_OK   4
#define S_FEATURES_OK 8

#define VQ_SIZE 256
#define SECTOR_SIZE 512

#define DESC_F_NEXT  1
#define DESC_F_WRITE 2

#define VIRTIO_BLK_T_IN  0
#define VIRTIO_BLK_T_OUT 1

typedef struct {
	uint64_t addr;
	uint32_t len;
	uint16_t flags;
	uint16_t next;
} __attribute__((packed)) vq_desc_t;

typedef struct {
	uint16_t flags, idx;
	uint16_t ring[VQ_SIZE];
} vq_avail_t;

typedef struct {
	uint32_t id, len;
} __attribute__((packed)) vq_used_elem_t;

typedef struct {
	uint16_t flags, idx;
	vq_used_elem_t ring[VQ_SIZE];
} vq_used_t;

typedef struct {
	uint32_t type, reserved;
	uint64_t sector;
	uint8_t status;
} __attribute__((packed)) blk_req_t;

/* Per-device private data.  The vring starts at offset 0 in this page-aligned
 * struct so legacy QueuePFN can point straight at it. */
typedef struct __attribute__((aligned(4096))) blk_priv {
	uint8_t vring[4 * 4096];
	volatile uint8_t *mmio;
	int modern;
	uint32_t qsize;
	uint16_t last_used;
	blk_req_t req;
	uint8_t data[SECTOR_SIZE];
	uint8_t wdata[SECTOR_SIZE];
	uint32_t index;
	vq_desc_t *desc;
	vq_avail_t *avail;
	vq_used_t *used;
} blk_priv_t;

static blk_priv_t privates[4];
static block_device_t bdevs[4];
static uint32_t ndev;

static uint32_t rd32(volatile uint8_t *p, uint32_t off)
{
	return *(volatile uint32_t *)(p + off);
}

static void wr32(volatile uint8_t *p, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(p + off) = v;
}

static uint64_t rd64(volatile uint8_t *p, uint32_t off)
{
	return *(volatile uint64_t *)(p + off);
}

static uint32_t align_up(uint32_t v, uint32_t a)
{
	return a ? (v + a - 1) & ~(a - 1) : v;
}

static void setup_vring(blk_priv_t *p, uint32_t align)
{
	p->desc = (vq_desc_t *)p->vring;
	p->avail = (vq_avail_t *)(p->vring + p->qsize * sizeof(vq_desc_t));
	p->used = (vq_used_t *)(p->vring +
		align_up(p->qsize * sizeof(vq_desc_t) +
		         4 + p->qsize * sizeof(uint16_t), align));

	for (uint32_t i = 0; i < VQ_SIZE; i++) {
		p->desc[i].addr = 0;
		p->desc[i].len = 0;
		p->desc[i].flags = 0;
		p->desc[i].next = 0;
	}
	p->avail->flags = 0;
	p->avail->idx = 0;
	p->used->flags = 0;
	p->used->idx = 0;
	p->last_used = 0;
}

static int vblk_read(block_device_t *dev, uint64_t lba,
                     uint32_t count, void *buf)
{
	blk_priv_t *p = (blk_priv_t *)dev->priv;
	uint8_t *out = (uint8_t *)buf;

	if (!p || !count || !buf)
		return -1;

	for (uint32_t s = 0; s < count; s++) {
		vq_desc_t *d0 = &p->desc[0];
		vq_desc_t *d1 = &p->desc[1];
		vq_desc_t *d2 = &p->desc[2];

		p->req.type = VIRTIO_BLK_T_IN;
		p->req.reserved = 0;
		p->req.sector = lba + s;
		p->req.status = 0;

		d0->addr = (uint64_t)(uintptr_t)&p->req;
		d0->len = 16;
		d0->flags = DESC_F_NEXT;
		d0->next = 1;

		d1->addr = (uint64_t)(uintptr_t)p->data;
		d1->len = SECTOR_SIZE;
		d1->flags = DESC_F_NEXT | DESC_F_WRITE;
		d1->next = 2;

		d2->addr = (uint64_t)(uintptr_t)&p->req.status;
		d2->len = 1;
		d2->flags = DESC_F_WRITE;
		d2->next = 0;

		p->avail->ring[p->avail->idx % p->qsize] = 0;
		__asm__ volatile ("fence rw, rw" ::: "memory");
		p->avail->idx++;
		__asm__ volatile ("fence rw, rw" ::: "memory");

		wr32(p->mmio, p->modern ? Vmod_QUEUE_NOTIFY : Vreg_QUEUE_NOTIFY, 0);

		for (uint32_t i = 0; i < 20000000 &&
		                    p->used->idx == p->last_used; i++)
			__asm__ volatile ("nop");
		if (p->used->idx == p->last_used || p->req.status != 0)
			return -1;
		p->last_used = p->used->idx;

		for (uint32_t i = 0; i < SECTOR_SIZE; i++)
			out[s * SECTOR_SIZE + i] = p->data[i];
	}
	return 0;
}

static int vblk_write(block_device_t *dev, uint64_t lba,
                      uint32_t count, const void *buf)
{
	blk_priv_t *p = (blk_priv_t *)dev->priv;
	const uint8_t *in = (const uint8_t *)buf;

	if (!p || !count || !buf)
		return -1;

	for (uint32_t s = 0; s < count; s++) {
		vq_desc_t *d0 = &p->desc[0];
		vq_desc_t *d1 = &p->desc[1];
		vq_desc_t *d2 = &p->desc[2];

		for (uint32_t i = 0; i < SECTOR_SIZE; i++)
			p->wdata[i] = in[s * SECTOR_SIZE + i];

		p->req.type = VIRTIO_BLK_T_OUT;
		p->req.reserved = 0;
		p->req.sector = lba + s;
		p->req.status = 0;

		d0->addr = (uint64_t)(uintptr_t)&p->req;
		d0->len = 16;
		d0->flags = DESC_F_NEXT;
		d0->next = 1;

		d1->addr = (uint64_t)(uintptr_t)p->wdata;
		d1->len = SECTOR_SIZE;
		d1->flags = DESC_F_NEXT;          /* device reads this buffer */
		d1->next = 2;

		d2->addr = (uint64_t)(uintptr_t)&p->req.status;
		d2->len = 1;
		d2->flags = DESC_F_WRITE;
		d2->next = 0;

		p->avail->ring[p->avail->idx % p->qsize] = 0;
		__asm__ volatile ("fence rw, rw" ::: "memory");
		p->avail->idx++;
		__asm__ volatile ("fence rw, rw" ::: "memory");

		wr32(p->mmio, p->modern ? Vmod_QUEUE_NOTIFY : Vreg_QUEUE_NOTIFY, 0);

		for (uint32_t i = 0; i < 500000000 &&
		                    p->used->idx == p->last_used; i++)
			__asm__ volatile ("nop");
		if (p->used->idx == p->last_used || p->req.status != 0)
			return -1;
		p->last_used = p->used->idx;
	}
	return 0;
}

static int probe_slot(uint32_t slot)
{
	volatile uint8_t *base = (volatile uint8_t *)
		(VIRTIO_MMIO_BASE + slot * VIRTIO_MMIO_STRIDE);
	blk_priv_t *p;
	block_device_t *dev;
	uint32_t version, qmax, align, capacity;
	uint64_t vring_pa;

	if (rd32(base, VIRTIO_MMIO_MAGIC) != VIRTIO_MAGIC_VALUE)
		return -1;
	if (rd32(base, VIRTIO_MMIO_DEVICE_ID) != VIRTIO_ID_BLOCK)
		return -1;
	version = rd32(base, VIRTIO_MMIO_VERSION);
	if (version != 1 && version != 2)
		return -1;
	if (ndev >= 4)
		return -1;

	p = &privates[ndev];
	p->mmio = base;
	p->modern = (version == 2);
	p->index = ndev;

	/* Reset, then acknowledge and declare ourselves a driver. */
	wr32(base, p->modern ? Vmod_STATUS : Vreg_STATUS, 0);
	wr32(base, p->modern ? Vmod_STATUS : Vreg_STATUS, S_ACKNOWLEDGE);
	wr32(base, p->modern ? Vmod_STATUS : Vreg_STATUS,
	     S_ACKNOWLEDGE | S_DRIVER);

	if (p->modern) {
		/* No features negotiated; 32-bit feature registers are enough. */
		wr32(base, Vmod_DRIVER_FEATURES, 0);
		wr32(base, Vmod_STATUS,
		     S_ACKNOWLEDGE | S_DRIVER | S_FEATURES_OK);
		if (!(rd32(base, Vmod_STATUS) & S_FEATURES_OK))
			return -1;
		wr32(base, Vmod_QUEUE_SEL, 0);
		qmax = rd32(base, Vmod_QUEUE_NUM);
	} else {
		wr32(base, Vreg_HOST_FEATURES, 0); /* features sel = 0 */
		(void)rd32(base, Vreg_HOST_FEATURES);
		wr32(base, Vreg_GUEST_FEATURES, 0);
		wr32(base, Vreg_GUEST_PAGE_SIZE, 4096);
		wr32(base, Vreg_QUEUE_SEL, 0);
		qmax = rd32(base, Vreg_QUEUE_NUM_MAX);
	}

	if (!qmax)
		return -1;
	p->qsize = qmax < VQ_SIZE ? qmax : VQ_SIZE;
	if (p->qsize < 8)
		p->qsize = 8;

	/* QEMU's legacy vring uses a 4096-byte internal alignment even when
	 * QueueAlign reports a smaller value (e.g. 2), so use 4096 here. */
	align = 4096;
	setup_vring(p, align);

	vring_pa = (uint64_t)(uintptr_t)p->vring;
	if (p->modern) {
		wr32(base, Vmod_QUEUE_NUM, p->qsize);
		wr32(base, Vmod_QUEUE_DESC, (uint32_t)vring_pa);
		wr32(base, Vmod_QUEUE_DESC + 4, (uint32_t)(vring_pa >> 32));
		wr32(base, Vmod_QUEUE_DRV,
		     (uint32_t)(uintptr_t)p->avail);
		wr32(base, Vmod_QUEUE_DRV + 4,
		     (uint32_t)((uintptr_t)p->avail >> 32));
		wr32(base, Vmod_QUEUE_DEV,
		     (uint32_t)(uintptr_t)p->used);
		wr32(base, Vmod_QUEUE_DEV + 4,
		     (uint32_t)((uintptr_t)p->used >> 32));
		wr32(base, Vmod_QUEUE_EN, 1);
	} else {
		wr32(base, Vreg_QUEUE_NUM, p->qsize);
		wr32(base, Vreg_QUEUE_PFN, (uint32_t)(vring_pa >> 12));
		wr32(base, Vreg_QUEUE_READY, 1);
	}

	wr32(base, p->modern ? Vmod_STATUS : Vreg_STATUS,
	     S_ACKNOWLEDGE | S_DRIVER | S_DRIVER_OK |
	     (p->modern ? S_FEATURES_OK : 0));

	capacity = (uint32_t)rd64(base, VIRTIO_MMIO_CONFIG);
	if (!capacity)
		capacity = 1;

	dev = &bdevs[ndev];
	dev->name = ndev == 0 ? "vda" : (ndev == 1 ? "vdb" : "vdc");
	dev->type = p->modern ? "virtio-blk" : "virtio-blk(legacy)";
	dev->capacity = capacity;
	dev->sector_size = SECTOR_SIZE;
	dev->present = 1;
	dev->read_sectors = vblk_read;
	dev->write_sectors = vblk_write;
	dev->priv = p;
	block_register(dev);
	ndev++;

	printf("  %s: %lu sectors (%lu MiB) @ 0x%016lX\n", dev->name,
	       (uint64_t)capacity, (uint64_t)capacity / 2048,
	       (uint64_t)(uintptr_t)base);
	return 0;
}

void virtio_blk_init(void)
{
	ndev = 0;
	for (uint32_t slot = 0; slot < VIRTIO_MMIO_SLOTS; slot++)
		probe_slot(slot);
}
