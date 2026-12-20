/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Test payload for the RVA23/Sv57 EFI bootloader.
 *
 * Directly uses QEMU virt UART0 (0x10000000), no UEFI services.  It validates
 * the handoff protocol, confirms Sv57, dumps the memory map, and then runs a
 * small interactive shell over the serial console.
 */
#include <stdint.h>
#include "../bootloader/boot.h"
#include "../bootloader/fdt.h"
#include "fbcon.h"
#include "stdio.h"
#include "smp.h"
#include "drivers/pci/pcie.h"
#include "mm.h"
#include "slub.h"
#include "drivers/block/block.h"
#include "drivers/block/gpt.h"
#include "drivers/block/nvme.h"
#include "drivers/block/virtio_blk.h"
#include "fs/fs.h"
#include "drivers/gpu/virtio_gpu.h"
#include "shell.h"
#include "drivers/usbkbd.h"

#define UART_BASE 0x10000000UL
#define UART_RBR (UART_BASE + 0)
#define UART_THR (UART_BASE + 0)
#define UART_LSR (UART_BASE + 5)
#define LSR_DR   0x01U
#define LSR_THRE 0x20U

#define MMIO8(addr) (*(volatile uint8_t *)(uintptr_t)(addr))

void uart_putc(char c)
{
	while ((MMIO8(UART_LSR) & LSR_THRE) == 0)
		;
	MMIO8(UART_THR) = (uint8_t)c;
	fbcon_putc(c);	/* Mirror onto graphics framebuffer. */
}

/* ---------------- UART input / line editing ----------------------------- */
/* Input from UART0 or the USB HID boot keyboard. */
static char console_getc(void)
{
	for (;;) {
		if (MMIO8(UART_LSR) & LSR_DR)
			return (char)MMIO8(UART_RBR);
		char c = usbkbd_getc();	   /* polls the xHCI event ring */
		if (c)
			return c;
	}
}

int read_line(char *buf, int max)
{
	int len = 0;

	for (;;) {
		char c = console_getc();

		if (c == '\r' || c == '\n') {
			printf("\n");
			buf[len] = '\0';
			return len;
		}
		if (c == 0x7f || c == 0x08) {	/* backspace / delete */
			if (len > 0) {
				len--;
				printf("\b \b");
			}
			continue;
		}
		if (c >= 0x20 && c < 0x7f && len < max - 1) {
			buf[len++] = c;
			uart_putc(c);		/* echo */
		}
	}
}

/* ---------------- small string helpers ---------------------------------- */
int str_eq(const char *a, const char *b)
{
	while (*a && (*a == *b)) { a++; b++; }
	return *a == *b;
}

int parse_u64(const char *s, uint64_t *out)
{
	uint64_t v = 0;
	int base = 10, digits = 0;

	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		base = 16;
		s += 2;
	}
	for (; *s; s++) {
		int d;
		if (*s >= '0' && *s <= '9')	  d = *s - '0';
		else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
		else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
		else return 0;
		if (d >= base)
			return 0;
		v = v * (uint64_t)base + (uint64_t)d;
		digits++;
	}
	if (!digits)
		return 0;
	*out = v;
	return 1;
}

/* ---------------- CSR helpers ------------------------------------------- */
uint64_t read_satp(void)
{
	uint64_t v;
	__asm__ volatile ("csrr %0, satp" : "=r" (v));
	return v;
}

uint64_t read_sstatus(void)
{
	uint64_t v;
	__asm__ volatile ("csrr %0, sstatus" : "=r" (v));
	return v;
}

uint64_t read_time(void)
{
	uint64_t v;
	__asm__ volatile ("csrr %0, time" : "=r" (v));
	return v;
}

/* Read an S-mode CSR by name; returns 0 if the name is unknown. */
int read_csr_name(const char *name, uint64_t *out)
{
	uint64_t v;
	if (str_eq(name, "satp")) {
		__asm__ volatile ("csrr %0, satp" : "=r" (v));
	} else if (str_eq(name, "sstatus")) {
		__asm__ volatile ("csrr %0, sstatus" : "=r" (v));
	} else if (str_eq(name, "stvec")) {
		__asm__ volatile ("csrr %0, stvec" : "=r" (v));
	} else if (str_eq(name, "sepc")) {
		__asm__ volatile ("csrr %0, sepc" : "=r" (v));
	} else if (str_eq(name, "scause")) {
		__asm__ volatile ("csrr %0, scause" : "=r" (v));
	} else if (str_eq(name, "stval")) {
		__asm__ volatile ("csrr %0, stval" : "=r" (v));
	} else if (str_eq(name, "sie")) {
		__asm__ volatile ("csrr %0, sie" : "=r" (v));
	} else if (str_eq(name, "sip")) {
		__asm__ volatile ("csrr %0, sip" : "=r" (v));
	} else if (str_eq(name, "sscratch")) {
		__asm__ volatile ("csrr %0, sscratch" : "=r" (v));
	} else if (str_eq(name, "time")) {
		__asm__ volatile ("csrr %0, time" : "=r" (v));
	} else {
		return 0;
	}
	*out = v;
	return 1;
}

/* SBI SRST reset: type 0 = shutdown, 1 = reboot.  Returns SBI error code. */
uint64_t sbi_system_reset(uint64_t type)
{
	register uint64_t a0 __asm__("a0") = type;
	register uint64_t a1 __asm__("a1") = 0;
	register uint64_t a6 __asm__("a6") = 0;		  /* FID: system_reset */
	register uint64_t a7 __asm__("a7") = 0x53525354U; /* EID: SRST */
	__asm__ volatile ("ecall"
		: "+r" (a0), "+r" (a1), "+r" (a6), "+r" (a7)
		: : "memory");
	return a0;
}

/* SBI HSM hart_get_status: FID 2, EID 0x48534D ("HSM").
 * Returns 0 on success with *state set; nonzero SBI error otherwise. */
int sbi_hart_get_status(uint64_t hartid, uint64_t *state)
{
	register uint64_t a0 __asm__("a0") = hartid;
	register uint64_t a1 __asm__("a1") = 0;
	register uint64_t a6 __asm__("a6") = 2;			/* FID */
	register uint64_t a7 __asm__("a7") = 0x48534DU;	/* EID: HSM */
	__asm__ volatile ("ecall"
		: "+r" (a0), "+r" (a1), "+r" (a6), "+r" (a7)
		: : "memory");
	if (a0)
		return (int)a0;
	*state = a1;
	return 0;
}

const char *sbi_hart_state_name(uint64_t state)
{
	switch (state) {
	case 0:  return "STARTED";
	case 1:  return "STOPPED";
	case 2:  return "START_PEND";
	case 3:  return "STOP_PEND ";
	case 4:  return "SUSPENDED";
	case 5:  return "SUSPEND_PEND";
	case 6:  return "RESUME_PEND ";
	default: return "UNKNOWN";
	}
}

/* ---------------- boot info helpers ------------------------------------- */

const char *mem_type(uint32_t t)
{
	switch (t) {
	case 0:  return "Reserved";
	case 1:  return "LoaderCode";
	case 2:  return "LoaderData";
	case 3:  return "BSCode";
	case 4:  return "BSData";
	case 5:  return "RTCode";
	case 6:  return "RTData";
	case 7:  return "Free";
	case 8:  return "Unusable";
	case 9:  return "ACPIRecl";
	case 10: return "ACPI_NVS";
	case 11: return "MMIO";
	case 12: return "MMIOPort";
	case 13: return "PalCode";
	case 14: return "Persistent";
	default: return "Other";
	}
}

uint64_t mem_map_count(const rva23_boot_info_t *bi)
{
	if (!bi->memory_map || !bi->memory_descriptor_size)
		return 0;
	return bi->memory_map_size / bi->memory_descriptor_size;
}

void print_mem_entry(const rva23_boot_info_t *bi, uint64_t idx)
{
	const uint8_t *d = (const uint8_t *)(uintptr_t)bi->memory_map +   idx * bi->memory_descriptor_size;
	/* EFI_MEMORY_DESCRIPTOR: Type(4) Pad(4) Phys(8) Virt(8) Pages(8) Attr(8) */
	uint32_t type = *(const uint32_t *)(const void *)d;
	uint64_t phys = *(const uint64_t *)(const void *)(d + 8);
	uint64_t pages = *(const uint64_t *)(const void *)(d + 24);
	uint64_t attr = *(const uint64_t *)(const void *)(d + 32);

	printf("  [%02d] %12sphys 0x%0lX  pages %8d  attr 0x%lX\n", idx, mem_type(type), phys, pages, attr);
}

/* -------- kernel entry -------- */
void kernel_main(uint64_t info_pa)
{
	rva23_boot_info_t *bi = (rva23_boot_info_t *)(uintptr_t)info_pa;
	uint64_t satp = read_satp();
	uint64_t mode = satp >> 60;
	int ok = 1;

	/* Enable the graphical console before printing anything. */
	fbcon_init(bi);
	int mm_ok = mm_init(bi);
	slub_init();
	block_init();
	virtio_blk_init();
	nvme_init();
	gpt_init();
	fs_init();
	int usb_ok = usbkbd_init();

	/* Take over the display with the in-kernel virtio-vga driver. */
	int gpu_ok = virtio_gpu_init(bi);
	if (gpu_ok == 0) {
		/* Mirror the shell onto every virtio-vga output. */
		fbcon_reset_screens();
		for (uint32_t sid = 0; sid < virtio_gpu_scanout_count(); sid++) {
			uint32_t w = virtio_gpu_fb_width(sid);
			uint32_t h = virtio_gpu_fb_height(sid);
			fbcon_add_screen(virtio_gpu_fb_base(sid),
			                 (uint64_t)w * h * 4,
			                 w, h, virtio_gpu_fb_pitch(sid), 32, 1);
		}
		fbcon_commit();
		fbcon_set_flush(virtio_gpu_flush);
		for (uint32_t sid = 0; sid < virtio_gpu_scanout_count(); sid++)
			printf("  %12s: %d %dx%d\n", "output", sid,
			       virtio_gpu_fb_width(sid), virtio_gpu_fb_height(sid));

		if (virtio_gpu_scanout_count() > 1) {
			/* Only screen 0 runs the shell; screen 1 is a standalone
			 * graphics demo drawn during driver init. */
			fbcon_reset_screens();
			{
				uint32_t w = virtio_gpu_fb_width(0);
				uint32_t h = virtio_gpu_fb_height(0);
				fbcon_add_screen(virtio_gpu_fb_base(0),
				                 (uint64_t)w * h * 4, w, h,
				                 virtio_gpu_fb_pitch(0), 32, 1);
			}
			fbcon_set_flush(virtio_gpu_flush_primary);
			fbcon_commit();
		}
	}

	printf("\n==============================================================================\n");
	printf("  RVA23/Sv57 EFI bootloader -> kernel handoff\n");
	printf("==============================================================================\n");
	printf("  %12s: 0x%lX, Mode=%d (10 = Sv57)\n", "satp", satp, mode);
	printf("  %12s: 0x%lX (UXL must be 2)\n", "sstatus", read_sstatus());
	printf("  %12s: %s\n", "USB kbd", usb_ok == 0 ? "ready (xHCI HID boot protocol)" : "not available");
	printf("  %12s: %s (%d output(s))\n", "virtio-gpu",
	       gpu_ok == 0 ? "ready (2D scanout)" : "not available",
	       gpu_ok == 0 ? virtio_gpu_scanout_count() : 0);
	printf("  %12s: %s\n", "Sv57 MM", mm_ok == 0 ? "ready" : "unavailable");
	printf("  %12s: %s\n", "SLUB", "ready (kmalloc caches)");
	printf("  %12s: %d device(s)\n", "Block", block_count());
	if (bi && ok)
		smp_start_all(bi);

	if (!bi) {
		printf("  FAIL: boot info pointer is NULL\n");
		ok = 0;
	} else {
		printf("  %12s: 0x%lX\n", "info", info_pa);
		printf("  %12s: 0x%lX (want 0x%lX)\n", "magic", bi->magic, RVA23_BOOT_MAGIC);
		printf("  %12s: %d\n", "version", bi->version);
		printf("  %12s: %d\n", "size", bi->size);

		if (bi->magic != RVA23_BOOT_MAGIC || bi->version != RVA23_BOOT_VERSION) {
			printf("  FAIL: bad boot info magic/version\n");
			ok = 0;
		}

		if (satp != bi->satp) {
			printf("  FAIL: satp differs from bootloader value 0x%lX\n", bi->satp);
			ok = 0;
		}
		if (mode != RVA23_SV57_MODE) {
			printf("  FAIL: Sv57 is not active\n");
			ok = 0;
		}
		if (((read_sstatus() >> 32) & 3) != 2) {
			printf("  FAIL: UXL != 64-bit\n");
			ok = 0;
		}

		printf("  %12s: %d of (%d)\n", "hart id", bi->hart_id, bi->cpu_count);
		printf("  %12s: 0x%lX\n", "ISA flags", bi->isa_flags);
		printf("  %12s: 0x%lX\n", "entry", bi->kernel_entry);
		printf("  %12s: 0x%lX\n", "stack", bi->kernel_stack_top);
		printf("  %12s: 0x%lX\n", "fdt", bi->fdt_addr);
		printf("  %12s: 0x%lX @ %lX\n", "fb", bi->fb_base, bi->fb_size);
		
		if (mem_map_count(bi)) {
			uint64_t n = mem_map_count(bi);
			printf("  %12s: 0x%lX  descriptors %d\n", "mem map", bi->memory_map, n);
			for (uint64_t i = 0; i < n && i < 10; i++)
				print_mem_entry(bi, i);
		} else {
			printf("  FAIL: no memory map handed over\r\n");
			ok = 0;
		}
	}

	printf("\r\n  >>> Kernel %s <<<\r\n", ok ? "Started" : "Failed");
	shell_loop(bi);	/* Interactive shell; never returns. */
}
