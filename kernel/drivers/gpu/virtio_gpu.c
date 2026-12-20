/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * virtio_gpu.c - minimal virtio-vga (virtio-gpu 2D) driver.
 *
 * Discovers the virtio PCI device through ECAM, negotiates the modern virtio
 * PCI interface, sets up the control virtqueue, queries display information,
 * creates a 2D resource, attaches guest backing storage and enables scanout 0.
 *
 * The guest framebuffer is a static B8G8R8X8 buffer; virtio_gpu_flush() sends
 * TRANSFER_TO_HOST_2D + RESOURCE_FLUSH so the host QEMU window reflects it.
 */
#include <stdint.h>
#include "virtio_gpu.h"

#define ECAM_BASE          0x30000000UL
#define PCI_VENDOR_ID      0x00
#define PCI_COMMAND        0x04
#define PCI_BAR0           0x10
#define PCI_CAP_PTR        0x34
#define PCI_CAP_ID_VENDOR  0x09

#define VIRTIO_VENDOR      0x1af4U
#define VIRTIO_GPU_DEVID   0x1050U   /* 0x1000 + 0x50 (GPU) */
#define VIRTIO_GPU_DEVID_MOD 0x1090U /* 0x1040 + 0x50 */

#define CAP_COMMON_CFG     1
#define CAP_NOTIFY_CFG     2
#define CAP_ISR_CFG        3
#define CAP_DEVICE_CFG     4

#define S_ACKNOWLEDGE      1
#define S_DRIVER           2
#define S_DRIVER_OK        4
#define S_FEATURES_OK      8
#define VIRTIO_F_VERSION_1 (1ULL << 32)

#define DESC_F_NEXT        1
#define DESC_F_WRITE       2

#define CMD_GET_DISPLAY_INFO  0x0100
#define CMD_RESOURCE_CREATE_2D 0x0101
#define CMD_RESOURCE_UNREF    0x0102
#define CMD_SET_SCANOUT       0x0103
#define CMD_RESOURCE_FLUSH    0x0104
#define CMD_TRANSFER_TO_HOST_2D 0x0105
#define CMD_RESOURCE_ATTACH_BACKING 0x0106
#define CMD_GET_EDID                0x0108

#define RESP_OK_NODATA       0x1100
#define RESP_OK_DISPLAY_INFO 0x1101

#define GPU_FORMAT_B8G8R8X8  2
#define MAX_SCANOUTS         VIRTIO_GPU_MAX_SCANOUTS
#define RESOURCE_ID(s)       ((uint32_t)((s) + 1))
#define MAX_WIDTH            1920
#define MAX_HEIGHT           1920
#define MAX_PIXELS           (1920U * 1080U)
#define FB_BYTES             (MAX_PIXELS * 4U)
#define VQ_SIZE              64

typedef struct {
	uint64_t addr;
	uint32_t len;
	uint16_t flags;
	uint16_t next;
} __attribute__((packed)) vq_desc_t;

typedef struct {
	uint16_t flags;
	uint16_t idx;
	uint16_t ring[VQ_SIZE];
} vq_avail_t;

typedef struct {
	uint32_t id;
	uint32_t len;
} __attribute__((packed)) vq_used_elem_t;

typedef struct {
	uint16_t flags;
	uint16_t idx;
	vq_used_elem_t ring[VQ_SIZE];
} vq_used_t;

typedef struct {
	uint32_t device_feature_select;
	uint32_t device_feature;
	uint32_t guest_feature_select;
	uint32_t guest_feature;
	uint16_t msix_config;
	uint16_t num_queues;
	uint8_t device_status;
	uint8_t config_generation;
	uint16_t queue_select;
	uint16_t queue_size;
	uint16_t queue_msix_vector;
	uint16_t queue_enable;
	uint16_t queue_notify_off;
	uint32_t queue_desc_lo, queue_desc_hi;
	uint32_t queue_avail_lo, queue_avail_hi;
	uint32_t queue_used_lo, queue_used_hi;
} __attribute__((packed)) common_cfg_t;

typedef struct {
	uint8_t cap_vndr, cap_next, cap_len, cfg_type, bar, id;
	uint8_t padding[2];
	uint32_t offset;
	uint32_t length;
} __attribute__((packed)) virtio_cap_t;

typedef struct {
	uint32_t type, flags;
	uint64_t fence_id;
	uint32_t ctx_id;
	uint8_t ring_idx;
	uint8_t padding[3];
} __attribute__((packed)) gpu_hdr_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t resource_id, format, width, height;
} __attribute__((packed)) gpu_create_2d_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t x, y, width, height;
	uint32_t scanout_id, resource_id;
} __attribute__((packed)) gpu_set_scanout_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t x, y, width, height;
	uint64_t offset;
	uint32_t resource_id, padding;
} __attribute__((packed)) gpu_transfer_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t x, y, width, height;
	uint32_t resource_id, padding;
} __attribute__((packed)) gpu_flush_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t resource_id, nr_entries;
	uint64_t addr;
	uint32_t length, padding;
} __attribute__((packed)) gpu_attach_t;

typedef struct {
	uint32_t x, y, width, height;   /* virtio_gpu_rect */
	uint32_t enabled, flags;
} __attribute__((packed)) gpu_display_one_t;

typedef struct {
	gpu_hdr_t hdr;
	gpu_display_one_t modes[16];
} __attribute__((packed)) gpu_display_info_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t scanout_id;
	uint32_t padding;
} __attribute__((packed)) gpu_get_edid_t;

typedef struct {
	gpu_hdr_t hdr;
	uint32_t size;
	uint32_t padding;
	uint8_t edid[1024];
} __attribute__((packed)) gpu_resp_edid_t;

/* Guest backing stores: one per output, BGRA.  NOBITS so the ELF stays small. */
static uint8_t framebuffer[MAX_SCANOUTS][FB_BYTES]
	__attribute__((aligned(4096), section(".bss")));

static vq_desc_t vq_desc[VQ_SIZE]  __attribute__((aligned(64)));
static volatile vq_avail_t vq_avail __attribute__((aligned(64)));
static volatile vq_used_t vq_used   __attribute__((aligned(64)));
static uint8_t resp_buf[4096]       __attribute__((aligned(64)));

static common_cfg_t *common;
static volatile uint8_t *notify_base;
static uint32_t notify_off_multiplier;
static uint16_t last_used_idx;
#define MAX_MODES 32
static uint32_t fb_width[MAX_SCANOUTS];
static uint32_t fb_height[MAX_SCANOUTS];
static uint32_t fb_pitch[MAX_SCANOUTS];
static uint32_t resource_id[MAX_SCANOUTS];
static uint32_t avail_w[MAX_SCANOUTS][MAX_MODES];
static uint32_t avail_h[MAX_SCANOUTS][MAX_MODES];
static uint32_t avail_count[MAX_SCANOUTS];
static uint32_t scanout_count;
static volatile int ready;

static uint32_t cfg_read(uint32_t bus, uint32_t dev, uint32_t func, uint32_t off)
{
	uintptr_t a = ECAM_BASE + ((uintptr_t)bus << 20) +
	              ((uintptr_t)dev << 15) + ((uintptr_t)func << 12) + off;
	return *(volatile uint32_t *)a;
}

static uint8_t cfg_read8(uint32_t bus, uint32_t dev, uint32_t func, uint32_t off)
{
	return (uint8_t)(cfg_read(bus, dev, func, off & ~3U) >> ((off & 3) * 8));
}

static void cfg_write8(uint32_t bus, uint32_t dev, uint32_t func,
                       uint32_t off, uint8_t val)
{
	uintptr_t a = ECAM_BASE + ((uintptr_t)bus << 20) +
	              ((uintptr_t)dev << 15) + ((uintptr_t)func << 12) + off;
	*(volatile uint8_t *)a = val;
}

static uint8_t mmio_read8(volatile uint8_t *p, uint32_t off)
{
	return *(volatile uint8_t *)(p + off);
}

static uint32_t mmio_read32(volatile uint8_t *p, uint32_t off)
{
	return *(volatile uint32_t *)(p + off);
}

static void mmio_write32(volatile uint8_t *p, uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(p + off) = val;
}

static void mmio_write16(volatile uint8_t *p, uint32_t off, uint16_t val)
{
	*(volatile uint16_t *)(p + off) = val;
}

static void mmio_write8(volatile uint8_t *p, uint32_t off, uint8_t val)
{
	*(volatile uint8_t *)(p + off) = val;
}

static int find_gpu(uint32_t *bus_out, uint32_t *dev_out, uint32_t *func_out)
{
	for (uint32_t bus = 0; bus < 8; bus++) {
		for (uint32_t dev = 0; dev < 32; dev++) {
			for (uint32_t func = 0; func < 8; func++) {
				uint32_t id = cfg_read(bus, dev, func, PCI_VENDOR_ID);
				uint32_t vendor = id & 0xffff;
				uint32_t device = (id >> 16) & 0xffff;
				if (vendor != VIRTIO_VENDOR)
					continue;
				if (device != VIRTIO_GPU_DEVID &&
				    device != VIRTIO_GPU_DEVID_MOD)
					continue;
				*bus_out = bus;
				*dev_out = dev;
				*func_out = func;
				return 0;
			}
		}
	}
	return -1;
}

static void find_caps(uint32_t bus, uint32_t dev, uint32_t func,
                      uint64_t bars[6], volatile uint8_t **common_out,
                      volatile uint8_t **notify_out,
                      volatile uint8_t **isr_out)
{
	uint8_t ptr = cfg_read8(bus, dev, func, PCI_CAP_PTR);
	uint32_t i;

	for (i = 0; i < 6; i++) {
		uint32_t lo = cfg_read(bus, dev, func, PCI_BAR0 + 4 * i);
		if (lo & 1) {
			bars[i] = lo & ~3U;         /* I/O */
		} else if ((lo & 6) == 4 && i < 5) {
			uint32_t hi = cfg_read(bus, dev, func, PCI_BAR0 + 4 * (i + 1));
			bars[i] = (lo & ~0xfU) | ((uint64_t)hi << 32);
			bars[i + 1] = 0;
			i++;
		} else {
			bars[i] = lo & ~0xfU;       /* 32-bit MEM */
		}
	}
	while (ptr >= 0x40) {
		virtio_cap_t cap;
		volatile uint8_t *p = (volatile uint8_t *)
			(ECAM_BASE + ((uintptr_t)bus << 20) +
			 ((uintptr_t)dev << 15) + ((uintptr_t)func << 12) + ptr);

		for (i = 0; i < 4; i++)
			((uint32_t *)&cap)[i] = mmio_read32(p, i * 4);
		if (cap.cap_vndr != PCI_CAP_ID_VENDOR) {
			ptr = cap.cap_next;
			continue;
		}

		if (cap.bar < 6 && bars[cap.bar]) {
			volatile uint8_t *addr =
				(volatile uint8_t *)(uintptr_t)(bars[cap.bar] + cap.offset);
			if (cap.cfg_type == CAP_COMMON_CFG && !*common_out)
				*common_out = addr;
			else if (cap.cfg_type == CAP_NOTIFY_CFG && !*notify_out) {
				*notify_out = addr;
				if (cap.length >= 20)
					notify_off_multiplier = mmio_read32(addr, 16);
			} else if (cap.cfg_type == CAP_ISR_CFG && !*isr_out)
				*isr_out = addr;
		}
		ptr = cap.cap_next;
		if (!ptr)
			break;
	}
}

/* Submit a two-descriptor command (request + response) to the control queue. */
static uint32_t gpu_command(void *cmd, uint32_t cmd_len, uint32_t resp_len)
{
	volatile uint16_t *used_idx = &vq_used.idx;
	uint16_t head = 0;

	for (uint32_t i = 0; i < sizeof(resp_buf); i++)
		resp_buf[i] = 0;

	vq_desc[0].addr = (uint64_t)(uintptr_t)cmd;
	vq_desc[0].len = cmd_len;
	vq_desc[0].flags = DESC_F_NEXT;
	vq_desc[0].next = 1;
	vq_desc[1].addr = (uint64_t)(uintptr_t)resp_buf;
	vq_desc[1].len = resp_len;
	vq_desc[1].flags = DESC_F_WRITE;
	vq_desc[1].next = 0;

	vq_avail.ring[vq_avail.idx % VQ_SIZE] = head;
	__asm__ volatile ("fence rw, rw" ::: "memory");
	vq_avail.idx++;
	__asm__ volatile ("fence rw, rw" ::: "memory");

	if (notify_base)
		mmio_write32(notify_base, common->queue_notify_off *
		             notify_off_multiplier, 0);

	for (uint32_t i = 0; i < 20000000 && *used_idx == last_used_idx; i++)
		__asm__ volatile ("nop");
	if (*used_idx == last_used_idx) {
		return 0;
	}
	last_used_idx = *used_idx;
	return ((gpu_hdr_t *)resp_buf)->type;
}

static void set_common32(uint32_t off, uint32_t val)
{
	mmio_write32((volatile uint8_t *)common, off, val);
}

static uint32_t get_common32(uint32_t off)
{
	return mmio_read32((volatile uint8_t *)common, off);
}

static void set_common16(uint32_t off, uint16_t val)
{
	mmio_write16((volatile uint8_t *)common, off, val);
}

static void set_common8(uint32_t off, uint8_t val)
{
	mmio_write8((volatile uint8_t *)common, off, val);
}

/* Read the preferred resolution from the output's EDID (QEMU xres/yres). */
static int gpu_edid_mode(uint32_t sid, uint32_t *w, uint32_t *h)
{
	gpu_get_edid_t req;
	gpu_resp_edid_t resp;
	uint32_t type;
	const uint8_t *d;

	for (uint32_t i = 0; i < sizeof(req); i++)
		((uint8_t *)&req)[i] = 0;
	req.hdr.type = CMD_GET_EDID;
	req.scanout_id = sid;
	type = gpu_command(&req, sizeof(req), sizeof(resp));
	if (type != RESP_OK_DISPLAY_INFO + 3)         /* RESP_OK_EDID = 0x1104 */
		return -1;
	for (uint32_t i = 0; i < sizeof(resp); i++)
		((uint8_t *)&resp)[i] = resp_buf[i];
	if (resp.size < 128)
		return -1;

	/* First detailed timing descriptor starts at byte 54. */
	d = resp.edid + 54;
	if (d[0] == 0 && d[1] == 0 && d[2] == 0)
		return -1;
	*w = (uint32_t)d[2] | ((uint32_t)(d[4] & 0xf0) << 4);
	*h = (uint32_t)d[5] | ((uint32_t)(d[7] & 0xf0) << 4);
	return (*w && *h) ? 0 : -1;
}

int virtio_gpu_init(const rva23_boot_info_t *bi)
{
	uint32_t bus, dev, func;
	uint64_t bars[6];
	volatile uint8_t *common_mem = 0, *notify_mem = 0, *isr_mem = 0;
	uint64_t features;
	uint32_t resp;
	gpu_display_info_t di;
	gpu_create_2d_t create;
	gpu_attach_t attach;
	gpu_set_scanout_t scanout;

	if (find_gpu(&bus, &dev, &func)) {
		return -1;
	}
	cfg_write8(bus, dev, func, PCI_COMMAND, 0x07); /* mem + bus master */

	find_caps(bus, dev, func, bars, &common_mem, &notify_mem, &isr_mem);
	if (!common_mem || !notify_mem)
		return -1;
	common = (common_cfg_t *)common_mem;
	notify_base = notify_mem;
	(void)isr_mem;

	/* Reset and negotiate. */
	set_common8(20, 0);                      /* device_status */
	set_common8(20, S_ACKNOWLEDGE | S_DRIVER);
	set_common32(0, 0);                      /* device_feature_select */
	features = get_common32(4);
	set_common32(0, 1);
	features |= (uint64_t)get_common32(4) << 32;
	/* VERSION_1 + GPU EDID (bit 1) so GET_EDID returns QEMU's xres/yres. */
	features &= (VIRTIO_F_VERSION_1 | (1ULL << 1));
	set_common32(8, 0);
	set_common32(12, (uint32_t)features);
	set_common32(8, 1);
	set_common32(12, (uint32_t)(features >> 32));
	set_common8(20, S_ACKNOWLEDGE | S_DRIVER | S_FEATURES_OK);
	if (!(mmio_read8((volatile uint8_t *)common, 20) & S_FEATURES_OK))
		return -1;

	/* Control queue (index 0). */
	set_common16(22, 0);                     /* queue_select */
	{
		uint32_t qsize = get_common32(24) & 0xffff;
		if (qsize > VQ_SIZE)
			qsize = VQ_SIZE;
		if (!qsize)
			return -1;
		set_common32(32, (uint32_t)(uintptr_t)vq_desc);
		set_common32(36, (uint32_t)((uintptr_t)vq_desc >> 32));
		set_common32(40, (uint32_t)(uintptr_t)&vq_avail);
		set_common32(44, (uint32_t)((uintptr_t)&vq_avail >> 32));
		set_common32(48, (uint32_t)(uintptr_t)&vq_used);
		set_common32(52, (uint32_t)((uintptr_t)&vq_used >> 32));
		set_common16(28, 1);                 /* queue_enable */
	}
	set_common8(20, S_ACKNOWLEDGE | S_DRIVER | S_FEATURES_OK | S_DRIVER_OK);

	/* Query display info. */
	for (uint32_t i = 0; i < sizeof(di); i++)
		((uint8_t *)&di)[i] = 0;
	di.hdr.type = CMD_GET_DISPLAY_INFO;
	resp = gpu_command(&di, sizeof(di), sizeof(di));
	if (resp != RESP_OK_DISPLAY_INFO)
		return -1;
	for (uint32_t i = 0; i < sizeof(di); i++)
		((uint8_t *)&di)[i] = resp_buf[i];

	/* One resource + backing per output.  Keep the resolution configured by
	 * QEMU (the current GOP/virtio-gpu mode); the mode list is only for `res`. */
	scanout_count = 0;
	for (uint32_t sid = 0; sid < 16 && scanout_count < MAX_SCANOUTS; sid++) {
		uint32_t w = 0, h = 0;
		uint32_t dst = scanout_count;

		avail_count[dst] = 0;
		if (bi && bi->gop_count && sid < bi->gop_count) {
			const rva23_gop_info_t *g = &bi->gop[sid];
			for (uint32_t m = 0; m < g->mode_count &&
			                    avail_count[dst] < MAX_MODES; m++) {
				uint32_t mw = g->modes[m].width, mh = g->modes[m].height;
				int dup = 0;
				for (uint32_t k = 0; k < avail_count[dst]; k++)
					if (avail_w[dst][k] == mw && avail_h[dst][k] == mh) {
						dup = 1;
						break;
					}
				if (dup || !mw || !mh || mw > MAX_WIDTH ||
				    mh > MAX_HEIGHT || mw * mh > MAX_PIXELS)
					continue;
				avail_w[dst][avail_count[dst]] = mw;
				avail_h[dst][avail_count[dst]] = mh;
				avail_count[dst]++;
			}
			w = g->current_width;
			h = g->current_height;
		}
		/* GET_DISPLAY_INFO reports the resolution QEMU configured for each
		 * virtio-vga output (xres/yres), so it is authoritative. */
		if (di.modes[sid].enabled && di.modes[sid].width &&
		    di.modes[sid].height) {
			w = di.modes[sid].width;
			h = di.modes[sid].height;
		} else {
			/* Fall back to EDID, then the build-time mirror of
			 * scripts/run-qemu.sh for devices that report neither. */
			uint32_t ew = 0, eh = 0;
			if (gpu_edid_mode(sid, &ew, &eh) == 0) {
				w = ew;
				h = eh;
			} else if ((!w || !h) && sid < 2) {
				w = sid == 0 ? VIRTIO_GPU_DEFAULT_W0 :
				               VIRTIO_GPU_DEFAULT_W1;
				h = sid == 0 ? VIRTIO_GPU_DEFAULT_H0 :
				               VIRTIO_GPU_DEFAULT_H1;
			}
		}

		/* The configured mode may be absent from the standard mode list
		 * (e.g. 1920x1080).  Add it so `res` can select it. */
		if (w && h && w <= MAX_WIDTH && h <= MAX_HEIGHT &&
		    w * h <= MAX_PIXELS) {
			int dup = 0;
			for (uint32_t k = 0; k < avail_count[dst]; k++)
				if (avail_w[dst][k] == w && avail_h[dst][k] == h) {
					dup = 1;
					break;
				}
			if (!dup && avail_count[dst] < MAX_MODES) {
				avail_w[dst][avail_count[dst]] = w;
				avail_h[dst][avail_count[dst]] = h;
				avail_count[dst]++;
			}
		}

		if (!w || !h || w > MAX_WIDTH || h > MAX_HEIGHT ||
		    w * h > MAX_PIXELS)
			continue;

		resource_id[dst] = RESOURCE_ID(dst);
		fb_width[scanout_count] = w;
		fb_height[scanout_count] = h;
		fb_pitch[scanout_count] = w;      /* pixels per scanline */

		for (uint32_t i = 0; i < sizeof(create); i++)
			((uint8_t *)&create)[i] = 0;
		create.hdr.type = CMD_RESOURCE_CREATE_2D;
		create.resource_id = RESOURCE_ID(scanout_count);
		create.format = GPU_FORMAT_B8G8R8X8;
		create.width = w;
		create.height = h;
		if (gpu_command(&create, sizeof(create), sizeof(gpu_hdr_t)) != RESP_OK_NODATA)
			return -1;

		for (uint32_t i = 0; i < sizeof(attach); i++)
			((uint8_t *)&attach)[i] = 0;
		attach.hdr.type = CMD_RESOURCE_ATTACH_BACKING;
		attach.resource_id = RESOURCE_ID(scanout_count);
		attach.nr_entries = 1;
		attach.addr = (uint64_t)(uintptr_t)framebuffer[scanout_count];
		attach.length = w * h * 4;
		if (gpu_command(&attach, sizeof(attach), sizeof(gpu_hdr_t)) != RESP_OK_NODATA)
			return -1;

		for (uint32_t i = 0; i < sizeof(scanout); i++)
			((uint8_t *)&scanout)[i] = 0;
		scanout.hdr.type = CMD_SET_SCANOUT;
		scanout.width = w;
		scanout.height = h;
		scanout.scanout_id = sid;
		scanout.resource_id = RESOURCE_ID(scanout_count);
		if (gpu_command(&scanout, sizeof(scanout), sizeof(gpu_hdr_t)) != RESP_OK_NODATA)
			return -1;

		for (uint32_t i = 0; i < (uint32_t)(w * h * 4); i++)
			framebuffer[scanout_count][i] = 0;
		scanout_count++;
	}

	if (!scanout_count) {
		/* Fallback: a single 1920x1080 output. */
		fb_width[0] = MAX_WIDTH;
		fb_height[0] = MAX_HEIGHT;
		fb_pitch[0] = MAX_WIDTH;
		scanout_count = 1;
	}

	virtio_gpu_flush();
	ready = 1;

	return 0;
}

/* ---------------- graphics demo on the secondary output ------------------ */

static uint32_t demo_word(uint32_t rgb)
{
	/* BGRA byte order: B in the low byte, R in byte 2. */
	return 0xff000000U | (rgb & 0xffffU) |
	       (((rgb >> 16) & 0xffU) << 16);
}

static void demo_pixel(uint32_t sid, uint32_t x, uint32_t y, uint32_t rgb)
{
	if (sid >= MAX_SCANOUTS || x >= fb_width[sid] || y >= fb_height[sid])
		return;
	volatile uint32_t *p = (volatile uint32_t *)
		(framebuffer[sid] + (uint64_t)y * fb_width[sid] * 4 + x * 4);
	*p = demo_word(rgb);
}

static void demo_hspan(uint32_t sid, uint32_t y, uint32_t x0, uint32_t x1,
                       uint32_t rgb)
{
	uint32_t w = fb_width[sid];

	if (sid >= MAX_SCANOUTS || y >= fb_height[sid] || x0 > x1)
		return;
	if (x0 >= w)
		return;
	if (x1 >= w)
		x1 = w - 1;
	volatile uint32_t *p = (volatile uint32_t *)
		(framebuffer[sid] + (uint64_t)y * w * 4 + x0 * 4);
	uint32_t word = demo_word(rgb);
	for (uint32_t x = x0; x <= x1; x++)
		*p++ = word;
}

static void demo_rect(uint32_t sid, uint32_t x0, uint32_t y0,
                      uint32_t x1, uint32_t y1, uint32_t rgb)
{
	if (y1 >= fb_height[sid])
		y1 = fb_height[sid] - 1;
	for (uint32_t y = y0; y <= y1; y++)
		demo_hspan(sid, y, x0, x1, rgb);
}

static void demo_line(uint32_t sid, int32_t x0, int32_t y0,
                      int32_t x1, int32_t y1, uint32_t rgb)
{
	int32_t dx = x1 > x0 ? x1 - x0 : x0 - x1;
	int32_t dy = y1 > y0 ? y1 - y0 : y0 - y1;
	int32_t sx = x0 < x1 ? 1 : -1;
	int32_t sy = y0 < y1 ? 1 : -1;
	int32_t err = dx - dy;

	for (;;) {
		if (x0 >= 0 && y0 >= 0)
			demo_pixel(sid, (uint32_t)x0, (uint32_t)y0, rgb);
		if (x0 == x1 && y0 == y1)
			break;
		int32_t e2 = 2 * err;
		if (e2 > -dy) { err -= dy; x0 += sx; }
		if (e2 < dx)  { err += dx; y0 += sy; }
	}
}

static void demo_triangle(uint32_t sid,
                          uint32_t x0, uint32_t y0,
                          uint32_t x1, uint32_t y1,
                          uint32_t x2, uint32_t y2, uint32_t rgb)
{
	uint32_t ymin = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
	uint32_t ymax = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
	uint32_t h = fb_height[sid];

	if (ymax >= h)
		ymax = h - 1;
	for (uint32_t y = ymin; y <= ymax; y++) {
		int32_t xs[3];
		uint32_t n = 0;
		#define EDGE(ax, ay, bx, by) do { \
			if ((y >= (ay) && y < (by)) || \
			    (y >= (by) && y < (ay))) { \
				xs[n++] = (int32_t)(ax) + \
					((int32_t)(bx) - (int32_t)(ax)) * \
					((int32_t)y - (int32_t)(ay)) / \
					((int32_t)(by) - (int32_t)(ay)); \
			} \
		} while (0)
		EDGE(x0, y0, x1, y1);
		EDGE(x1, y1, x2, y2);
		EDGE(x2, y2, x0, y0);
		#undef EDGE
		if (n >= 2) {
			int32_t a = xs[0] < xs[1] ? xs[0] : xs[1];
			int32_t b = xs[0] < xs[1] ? xs[1] : xs[0];
			if (a < 0)
				a = 0;
			demo_hspan(sid, y, (uint32_t)a, (uint32_t)b, rgb);
		}
	}
}

void virtio_gpu_draw_demo(uint32_t sid)
{
	uint32_t w, h, m;

	if (!ready || sid >= scanout_count)
		return;
	w = fb_width[sid];
	h = fb_height[sid];
	if (!w || !h)
		return;
	m = (w < h ? w : h) / 40;
	if (!m)
		m = 1;

	/* Layout scales with the current output resolution. */
	demo_rect(sid, 0, 0, w - 1, h - 1, 0x102040);              /* background */
	demo_rect(sid, m, m, w - 1 - m, h - 1 - m, 0x000000);      /* frame */
	demo_rect(sid, 2 * m, 2 * m, w / 2, h / 2, 0x0000d0);      /* rectangle */
	demo_triangle(sid, w / 2, 2 * m, w - 2 * m, h / 2,
	              2 * m, h / 2, 0x00d000);                     /* triangle */
	demo_line(sid, 2 * m, (int32_t)h - (int32_t)2 * m,
	          (int32_t)w - (int32_t)2 * m,
	          (int32_t)h - (int32_t)2 * m, 0x00d0d0);          /* line */
}

void virtio_gpu_flush_one(uint32_t sid)
{
	gpu_transfer_t transfer;
	gpu_flush_t flush;

	if (!ready || sid >= scanout_count)
		return;

	for (uint32_t i = 0; i < sizeof(transfer); i++)
		((uint8_t *)&transfer)[i] = 0;
	transfer.hdr.type = CMD_TRANSFER_TO_HOST_2D;
	transfer.width = fb_width[sid];
	transfer.height = fb_height[sid];
	transfer.resource_id = resource_id[sid];
	gpu_command(&transfer, sizeof(transfer), sizeof(gpu_hdr_t));

	for (uint32_t i = 0; i < sizeof(flush); i++)
		((uint8_t *)&flush)[i] = 0;
	flush.hdr.type = CMD_RESOURCE_FLUSH;
	flush.width = fb_width[sid];
	flush.height = fb_height[sid];
	flush.resource_id = resource_id[sid];
	gpu_command(&flush, sizeof(flush), sizeof(gpu_hdr_t));
}

void virtio_gpu_flush_primary(void) { virtio_gpu_flush_one(0); }

void virtio_gpu_flush(void)
{
	if (!ready)
		return;
	for (uint32_t sid = 0; sid < scanout_count; sid++)
		virtio_gpu_flush_one(sid);
}

uint32_t virtio_gpu_scanout_count(void) { return scanout_count; }
uint64_t virtio_gpu_fb_base(uint32_t sid)
{
	return (sid < MAX_SCANOUTS) ? (uint64_t)(uintptr_t)framebuffer[sid] : 0;
}
uint32_t virtio_gpu_fb_width(uint32_t sid)
{
	return (sid < MAX_SCANOUTS) ? fb_width[sid] : 0;
}
uint32_t virtio_gpu_fb_height(uint32_t sid)
{
	return (sid < MAX_SCANOUTS) ? fb_height[sid] : 0;
}
/* fbcon expects pixels per scanline (it multiplies by bytes-per-pixel). */
uint32_t virtio_gpu_fb_pitch(uint32_t sid)
{
	return (sid < MAX_SCANOUTS) ? fb_pitch[sid] : 0;
}

uint32_t virtio_gpu_mode_count(uint32_t sid)
{
	return (sid < MAX_SCANOUTS) ? avail_count[sid] : 0;
}

int virtio_gpu_mode(uint32_t sid, uint32_t index, uint32_t *w, uint32_t *h)
{
	if (sid >= MAX_SCANOUTS || index >= avail_count[sid])
		return -1;
	if (w)
		*w = avail_w[sid][index];
	if (h)
		*h = avail_h[sid][index];
	return 0;
}

int virtio_gpu_set_resolution(uint32_t sid, uint32_t w, uint32_t h)
{
	gpu_create_2d_t create;
	gpu_attach_t attach;
	gpu_set_scanout_t scanout;
	static uint32_t generation;
	uint32_t new_id, old_id, i, found = 0;

	if (!ready || sid >= scanout_count || !w || !h)
		return -1;
	for (i = 0; i < avail_count[sid]; i++)
		if (avail_w[sid][i] == w && avail_h[sid][i] == h) {
			found = 1;
			break;
		}
	if (!found)
		return -1;
	if (w == fb_width[sid] && h == fb_height[sid])
		return 0;

	old_id = resource_id[sid];
	new_id = 100 + sid * 4 + (generation++ % 4);
	if (new_id == old_id)
		new_id += 4;

	/* A fresh resource avoids resizing an attached one.  The old resource
	 * stays allocated but is no longer scanned out. */
	for (i = 0; i < sizeof(create); i++)
		((uint8_t *)&create)[i] = 0;
	create.hdr.type = CMD_RESOURCE_CREATE_2D;
	create.resource_id = new_id;
	create.format = GPU_FORMAT_B8G8R8X8;
	create.width = w;
	create.height = h;
	if (gpu_command(&create, sizeof(create), sizeof(gpu_hdr_t)) != RESP_OK_NODATA)
		return -1;

	for (i = 0; i < sizeof(attach); i++)
		((uint8_t *)&attach)[i] = 0;
	attach.hdr.type = CMD_RESOURCE_ATTACH_BACKING;
	attach.resource_id = new_id;
	attach.nr_entries = 1;
	attach.addr = (uint64_t)(uintptr_t)framebuffer[sid];
	attach.length = w * h * 4;
	if (gpu_command(&attach, sizeof(attach), sizeof(gpu_hdr_t)) != RESP_OK_NODATA)
		return -1;

	for (i = 0; i < sizeof(scanout); i++)
		((uint8_t *)&scanout)[i] = 0;
	scanout.hdr.type = CMD_SET_SCANOUT;
	scanout.width = w;
	scanout.height = h;
	scanout.scanout_id = sid;
	scanout.resource_id = new_id;
	if (gpu_command(&scanout, sizeof(scanout), sizeof(gpu_hdr_t)) != RESP_OK_NODATA)
		return -1;

	resource_id[sid] = new_id;
	fb_width[sid] = w;
	fb_height[sid] = h;
	fb_pitch[sid] = w;
	for (i = 0; i < w * h * 4; i++)
		framebuffer[sid][i] = 0;
	virtio_gpu_flush_one(sid);
	return 0;
}
