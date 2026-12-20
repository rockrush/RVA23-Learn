/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_FBCON_H
#define RVA23_EFIBOOT_FBCON_H

#include <stdint.h>
#include "../bootloader/boot.h"

/* Minimal framebuffer text console.  When no GOP framebuffer was handed
 * over, all functions are no-ops and the UART console still works. */
void fbcon_init(const rva23_boot_info_t *bi);
void fbcon_putc(char c);
void fbcon_clear(void);

/* Multi-screen API: reset the list, add framebuffers, then commit. */
void fbcon_reset_screens(void);
void fbcon_add_screen(uint64_t base, uint64_t size, uint32_t width,
                      uint32_t height, uint32_t pitch, uint32_t bpp,
                      uint32_t format);
void fbcon_commit(void);

/* Replace all console framebuffers with a single one (used by the virtio-gpu
 * driver once it takes over the display). */
void fbcon_set_screen(uint64_t base, uint64_t size, uint32_t width,
                      uint32_t height, uint32_t pitch, uint32_t bpp,
                      uint32_t format);

/* Optional callback invoked after a screen update (e.g. virtio-gpu flush). */
void fbcon_set_flush(void (*fn)(void));

#endif /* RVA23_EFIBOOT_FBCON_H */
