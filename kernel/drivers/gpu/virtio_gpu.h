/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_VIRTIO_GPU_H
#define RVA23_VIRTIO_GPU_H

#include <stdint.h>
#include "../../../bootloader/boot.h"

#define VIRTIO_GPU_MAX_SCANOUTS 2

/* Last-resort fallback mirror of scripts/run-qemu.sh, used only when the
 * device reports no mode via GET_DISPLAY_INFO or EDID.  Normally the driver
 * uses the resolution reported by the device itself. */
#define VIRTIO_GPU_DEFAULT_W0  1920
#define VIRTIO_GPU_DEFAULT_H0  1080
#define VIRTIO_GPU_DEFAULT_W1  1920
#define VIRTIO_GPU_DEFAULT_H1  1080

/* Initialise the virtio-vga PCI device and set up all enabled scanouts.
 * Returns 0 on success. */
int virtio_gpu_init(const rva23_boot_info_t *bi);

/* Number of active outputs and per-output framebuffer geometry. */
uint32_t virtio_gpu_scanout_count(void);
uint64_t virtio_gpu_fb_base(uint32_t scanout);
uint32_t virtio_gpu_fb_width(uint32_t scanout);
uint32_t virtio_gpu_fb_height(uint32_t scanout);
uint32_t virtio_gpu_fb_pitch(uint32_t scanout);  /* pixels per scanline */

/* Push every guest framebuffer to its host scanout. */
void virtio_gpu_flush(void);
void virtio_gpu_flush_one(uint32_t scanout);
void virtio_gpu_flush_primary(void);        /* scanout 0 only (console) */

/* Draw rectangles / triangle / lines on a secondary output. */
void virtio_gpu_draw_demo(uint32_t scanout);

/* Available mode list and per-screen resolution selection. */
uint32_t virtio_gpu_mode_count(uint32_t scanout);
int virtio_gpu_mode(uint32_t scanout, uint32_t index,
                    uint32_t *w, uint32_t *h);
int virtio_gpu_set_resolution(uint32_t scanout, uint32_t w, uint32_t h);

#endif /* RVA23_VIRTIO_GPU_H */
