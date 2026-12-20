/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * shell.c - interactive command shell for the RVA23 test kernel.
 *
 * All cmd_* handlers and the command loop live here; low-level helpers
 * (CSR/SBI access, memory-map decoding, line editing) are in kernel.c.
 */
#include <stdint.h>
#include "../bootloader/boot.h"
#include "../bootloader/fdt.h"
#include "kernel.h"
#include "fbcon.h"
#include "mm.h"
#include "slub.h"
#include "drivers/pci/pcie.h"
#include "drivers/block/block.h"
#include "drivers/block/gpt.h"
#include "fs/fs.h"
#include "elfldr/elfldr.h"
#include "drivers/gpu/virtio_gpu.h"
#include "shell.h"
#include "smp.h"
#include "stdio.h"

typedef void (*cmd_fn)(int argc, char **argv, const rva23_boot_info_t *bi);

static void cmd_help(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	printf("Built-in commands:\n");
	printf("  %16sshow this help\n", "help");
	printf("  %16sboot info / Sv57 status\n", "info");
	printf("  %16sprint satp and paging mode\n", "satp");
	printf("  %16sread S-mode CSR (satp,sstatus,stvec,sepc,scause,stval,sie\n", "csr <name>");
	printf("  %33ssip,sscratch,time)\n", "");
	printf("  %16sread the time CSR (ticks)\n", "time");
	printf("  %16sdispatch tasks to APs\n", "task");
	printf("  %16senumerate PCIe devices\n", "pcie");
	printf("  %16slist screens and resolutions\n", "screen");
	printf("  %16sSv57 page-table manager\n", "mm");
	printf("  %16sdraw demo on screen 1\n", "draw");
	printf("  %16sSLUB allocator stats\n", "slab");
	printf("  %16squery block devices (blk read <name> <lba>)\n", "blk");
	printf("  %16sGPT table (list/add/del/resize)\n", "part");
	printf("  %16sformat ext4 filesystem (size in MiB)\n", "mkfs <dev> [mb]");
	printf("  %16smount an ext4 or FAT32 device\n", "mount <dev>");
	printf("  %16sunmount a mounted device\n", "umount [dev]");
	printf("  %16slist a directory (ext4/FAT32)\n", "ls [path]");
	printf("  %16sprint a file (ext4/FAT32)\n", "cat <path>");
	printf("  %16sexecute an ELF64 program\n", "exec <path>");
	printf("  %16sselect screen resolution\n", "res");
	printf("  %16sshow all harts (FDT + SBI HSM status)\n", "hart");
	printf("  %16sdump EFI memory map (default: first 16)\n", "mem [idx|all]");
	printf("  %16sparse and show device tree info\n", "fdt");
	printf("  %16secho arguments\n", "echo <text>");
	printf("  %16sclear the terminal\n", "clear");
	printf("  %16sSBI system reset (reboot)\n", "reboot");
	printf("  %16sSBI system reset (shutdown)\n", "poweroff");
}

static void cmd_hart(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv;
	rva23_fdt_info_t info;
	int have_fdt = 0;
	uint64_t state = 0;
	int sbi_err;
	uint32_t count = 0;

	if (bi && bi->fdt_addr && rva23_fdt_parse((const void *)(uintptr_t)bi->fdt_addr, &info) == 0 && info.hart_count)
		have_fdt = 1;

	count = have_fdt ? info.hart_count : 64;	/* probe hart ids 0..63 via SBI */
	printf("\n%06s  %012s  %016s  %016s  %010s  %8s\n", "HART", "SBI-HSM", "FDT-status", "MMU", "ISA-flags", "Note");
	printf("  ----  ------------  ----------------  ----------------   ---------  --------\n");

	uint32_t shown = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint64_t hid = have_fdt ? info.harts[i].hart_id : (uint64_t)i;
		const rva23_hart_info_t *h = have_fdt ? &info.harts[i] : 0;

		sbi_err = sbi_hart_get_status(hid, &state);
		if (!have_fdt && sbi_err)
			continue;				   /* hart does not exist */

		printf("%06d  ", hid);

		if (sbi_err)
			printf("%012s  ", "n/a");
		else
			printf("%012s  ", sbi_hart_state_name(state));

		if (h)
			printf("%016s  ", h->status ? h->status : "okay");
		else
			printf("%016s  ", "(no FDT)");

		printf("%16s  ", (h && h->mmu) ? h->mmu : "-");

		if (h)
			printf("%010X  ", h->isa_flags);
		else
			printf("  --------  ");

		if (bi && hid == bi->hart_id)
			printf("BSP");
		else if (state == 0 && !sbi_err)
			printf("started");
		printf("\n");
		shown++;
	}

	printf("%d harts shown (%s), %d reported by bootloader\n", shown, have_fdt ? "from FDT" : "probed via SBI HSM", bi ? bi->cpu_count : 0);
}

static void cmd_info(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv;
	uint64_t satp = read_satp();

	if (!bi) {
		printf("  no boot info\n");
		return;
	}
	printf("  %12s: 0x%lX\n", "magic", bi->magic);
	printf("  %12s: %d\n", "version", bi->version);
	printf("  %12s: 0x%lX, MODE=%d\n", "satp", satp, satp >> 60);
	printf("  %12s: 0x%lX\n", "expected", bi->satp);
	printf("  %12s: %d, BSP hart: %d\n", "harts", bi->cpu_count, bi->hart_id);
	printf("  %12s: 0x%lX\n", "ISA flags", bi->isa_flags);
	printf("  %12s: 0x%lX\n", "entry", bi->kernel_entry);
	printf("  %12s: 0x%lX\n", "stack", bi->kernel_stack_top);
	printf("  %12s: 0x%lX\n", "FDT", bi->fdt_addr);
	printf("  %12s: 0x%lX, entries %d\n", "mem map", bi->memory_map, mem_map_count(bi));
}

static void cmd_satp(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	uint64_t satp = read_satp();
	uint64_t mode = satp >> 60;

	printf("  satp = 0x%0lX\n", satp);
	printf("  MODE = %d (%s)\n", mode, (mode == RVA23_SV57_MODE) ? "Sv57, RVA23": "not Sv57");
	printf("  root PPN = 0x%0lX\n", satp & 0x00000FFFFFFFFFFFULL);
}

static void cmd_csr(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	uint64_t v;
	if (argc < 2 || !read_csr_name(argv[1], &v)) {
		printf("  usage: csr <name>\n");
		return;
	}
	printf("  %s = 0x%0lX\n", argv[1], v);
}

static void demo_task(uint64_t arg, uint64_t hartid)
{
	smp_print_lock();
	printf("  task %d executed by hart %d\n", (int)arg, (int)hartid);
	smp_print_unlock();
}

static void cmd_task(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv;
	int n = (bi && bi->cpu_count > 1) ? (int)bi->cpu_count - 1 : 1;
	int queued = 0;
	if (n > 16)
		n = 16;

	printf("  to queue %d task(s)\n", n);
	for (int i = 0; i < n; i++) {
		if (smp_queue_task(demo_task, (uint64_t)i) != 0) {
			printf("  task queue full\n");
			break;
		}
		queued++;
	}
	if (queued && smp_wait_tasks() == 0)
		printf("  all tasks done\n");
	else if (queued)
		printf("  task wait timed out\n");
}

static void cmd_time(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	printf("  time = %d ticks\n", read_time());
}

static void cmd_mem(int argc, char **argv, const rva23_boot_info_t *bi)
{
	uint64_t n = mem_map_count(bi);

	if (!bi || !n) {
		printf("  no memory map\n");
		return;
	}
	if (argc < 2) {
		for (uint64_t i = 0; i < n && i < 16; i++)
			print_mem_entry(bi, i);
		return;
	}
	if (str_eq(argv[1], "all")) {
		uint64_t limit = n < 256 ? n : 256;
		for (uint64_t i = 0; i < limit; i++)
			print_mem_entry(bi, i);
		if (n > limit)
			printf("  ... %d more entries\n", n - limit);
		return;
	}
	uint64_t idx;
	if (!parse_u64(argv[1], &idx) || idx >= n) {
		printf("  index out of range (0..%d)\n", n - 1);
		return;
	}
	print_mem_entry(bi, idx);
}

static void cmd_fdt(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv;
	rva23_fdt_info_t info;

	if (!bi || !bi->fdt_addr) {
		printf("  no FDT address in boot info\n");
		return;
	}
	/* FDT header fields are big-endian; 0xd00dfeed reads as 0xedfe0dd0 on little-endian RISC-V. */
	uint32_t magic = *(const uint32_t *)(uintptr_t)bi->fdt_addr;
	if (magic != 0xedfe0dd0U) {
		printf("  FDT magic = 0x%lX @ 0x%lX\n", magic, bi->fdt_addr);
		return;
	}
	if (rva23_fdt_parse((const void *)(uintptr_t)bi->fdt_addr, &info) != 0) {
		printf("  FDT parse failed\r\n");
		return;
	}
	printf("  %12s: 0x%0lX\n", "FDT", bi->fdt_addr);
	printf("  %12s: %s\n", "model", info.model ? info.model : "(none)");
	printf("  %12s: %s\n", "compatible", info.compat ? info.compat : "(none)");
	printf("  %12s: %d\n", "CPUs", info.cpu_count);
	printf("  %12s: %s\n", "riscv,isa", info.isa ? info.isa : "(none)");
	printf("  %12s: %s\n", "mmu-type", info.mmu ? info.mmu : "(none)");
	printf("  %12s: 0x%0lX\n", "ISA flags", info.decoded_flags);
}

static void cmd_echo(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	for (int i = 1; i < argc; i++)
		printf("%s%s", (i>1) ? " " : "", argv[i]);
	printf("\n");
}

static void cmd_clear(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	printf("\x1b[2J\x1b[H");
}

static void cmd_res(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	uint64_t sid64 = 0, w64 = 0, h64 = 0;
	uint32_t sid = 0, w = 0, h = 0;

	if (argc < 2 || !parse_u64(argv[1], &sid64) || sid64 >= virtio_gpu_scanout_count()) {
		printf("  usage: res <screen> [width height]\n");
		return;
	}
	sid = (uint32_t)sid64;
	if (argc < 4) {
		printf("  screen %d: %d mode(s), current %dx%d\n", sid,
		       virtio_gpu_mode_count(sid),
		       virtio_gpu_fb_width(sid), virtio_gpu_fb_height(sid));
		for (uint32_t i = 0; i < virtio_gpu_mode_count(sid); i++) {
			virtio_gpu_mode(sid, i, &w, &h);
			printf("    %2d: %4d x %4d %s\n", i, w, h,
			       (w == virtio_gpu_fb_width(sid) &&
			        h == virtio_gpu_fb_height(sid)) ? "*" : "");
		}
		return;
	}
	if (!parse_u64(argv[2], &w64) || !parse_u64(argv[3], &h64)) {
		printf("  bad resolution\n");
		return;
	}
	w = (uint32_t)w64;
	h = (uint32_t)h64;
	if (virtio_gpu_set_resolution(sid, w, h) != 0) {
		printf("  unsupported resolution %dx%d\n", w, h);
		return;
	}
	if (sid == 0) {
		/* Console geometry changed: refresh fbcon screen 0. */
		fbcon_set_screen(virtio_gpu_fb_base(0),
		                 (uint64_t)virtio_gpu_fb_width(0) *
		                 virtio_gpu_fb_height(0) * 4,
		                 virtio_gpu_fb_width(0),
		                 virtio_gpu_fb_height(0),
		                 virtio_gpu_fb_pitch(0), 32, 1);
	}
	printf("  screen %d set to %dx%d\n", sid, w, h);
}

static void cmd_blk(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	uint64_t lba = 0;
	uint8_t *buf;

	if (argc >= 2 && str_eq(argv[1], "read") && argc >= 4) {
		block_device_t *dev = block_by_name(argv[2]);
		if (!dev || !dev->read_sectors || !parse_u64(argv[3], &lba)) {
			printf("  bad device or LBA\n");
			return;
		}
		buf = kmalloc(512);
		if (!buf) {
			printf("  out of memory\n");
			return;
		}
		if (dev->read_sectors(dev, lba, 1, buf) != 0) {
			printf("  read failed\n");
		} else {
			printf("  %s LBA %lu:", dev->name, lba);
			for (uint32_t i = 0; i < 32; i++)
				printf(" %02X", buf[i]);
			printf("\n");
		}
		kfree(buf);
		return;
	}

	printf("  %d block device(s)\r\n", block_count());
	printf("  %-10s %-10s %10s %12s %8s\n",
	       "name", "type", "sectors", "start LBA", "sector");
	for (uint32_t i = 0; i < block_count(); i++) {
		block_device_t *d = block_at(i);
		printf("  %-10s %-10s %10lu %12lu %8d\n",
		       d->name, d->type, d->capacity,
		       (uint64_t)d->start_lba, d->sector_size);
	}
	printf("  usage: blk read <name> <lba>\n");
}

/* Parse an end LBA; "-1" means the end of the disk's usable area. */
static int parse_end_lba(const char *s, block_device_t *dev, uint64_t *out)
{
	if (s[0] == '-' && s[1] == '1' && s[2] == 0) {
		if (!dev)
			return 0;
		*out = gpt_end_lba(dev);
		return *out != 0;
	}
	return parse_u64(s, out);
}

static void cmd_part(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	block_device_t *dev;
	uint64_t a = 0, b = 0, c = 0;
	const char *usage =
		"  usage: part [dev] | part init <dev>\n"
		"         part add <dev> <start_lba> <end_lba>  (-1 = disk end)\n"
		"         part del <dev> <index>\n"
		"         part resize <dev> <index> <end_lba>\n"
		"         part resize <dev> <index> <start_lba> <end_lba>\n";

	if (argc < 2) {
		gpt_list();
		printf("%s", usage);
		return;
	}

	if (str_eq(argv[1], "init")) {
		if (argc < 3) { printf("%s", usage); return; }
		dev = block_by_name(argv[2]);
		if (!dev || dev->parent) {
			printf("  not a whole block device: %s\n", argv[2]);
			return;
		}
		if (gpt_create(dev) != 0)
			printf("  GPT create failed\n");
		gpt_list();
		return;
	}

	if (str_eq(argv[1], "add")) {
		if (argc < 5) { printf("%s", usage); return; }
		dev = block_by_name(argv[2]);
		if (!dev || dev->parent) {
			printf("  no whole block device: %s\n", argv[2]);
			return;
		}
		if (!parse_u64(argv[3], &a) ||
		    !parse_end_lba(argv[4], dev, &b)) {
			printf("%s", usage);
			return;
		}
		if (gpt_add(dev, a, b) != 0)
			printf("  GPT add failed\n");
		gpt_list();
		return;
	}

	if (str_eq(argv[1], "del")) {
		if (argc < 4 || !parse_u64(argv[3], &a) || !a) {
			printf("%s", usage);
			return;
		}
		dev = block_by_name(argv[2]);
		if (!dev || dev->parent) {
			printf("  no whole block device: %s\n", argv[2]);
			return;
		}
		if (gpt_del(dev, (uint32_t)a) != 0)
			printf("  GPT delete failed\n");
		gpt_list();
		return;
	}

	if (str_eq(argv[1], "resize")) {
		if (argc < 5 || !parse_u64(argv[3], &a) || !a) {
			printf("%s", usage);
			return;
		}
		dev = block_by_name(argv[2]);
		if (!dev || dev->parent) {
			printf("  no whole block device: %s\n", argv[2]);
			return;
		}
		/* With 6 args: <index> <start> <end>; otherwise keep start. */
		if (argc >= 6) {
			if (!parse_u64(argv[4], &b) ||
			    !parse_end_lba(argv[5], dev, &c)) {
				printf("%s", usage);
				return;
			}
			if (gpt_resize(dev, (uint32_t)a, b, c) != 0)
				printf("  GPT resize failed\n");
		} else {
			if (!parse_end_lba(argv[4], dev, &b)) {
				printf("%s", usage);
				return;
			}
			if (gpt_resize(dev, (uint32_t)a, 0, b) != 0)
				printf("  GPT resize failed\n");
		}
		gpt_list();
		return;
	}

	/* Default: show GPT metadata of one device. */
	dev = block_by_name(argv[1]);
	if (!dev) {
		printf("  no block device: %s\n", argv[1]);
		return;
	}
	{
		gpt_info_t info;
		if (gpt_info(dev, &info) != 0) {
			printf("  %s: no valid GPT\n", dev->name);
			return;
		}
		printf("  %s GPT: %u entries x %u bytes, usable LBA %lu..%lu\n",
		       dev->name, info.entries, info.entry_size,
		       (uint64_t)info.first_usable,
		       (uint64_t)info.last_usable);
	}
	gpt_list();
	printf("%s", usage);
}

static void cmd_exec(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;

	if (!fs_current()) {
		printf("  no filesystem mounted\n");
		return;
	}
	if (argc < 2) {
		printf("  usage: exec <path>\n");
		return;
	}
	printf("  exec: %s\n", argv[1]);
	printf("  program exited with %d\n", elf_exec(argv[1]));
}

static void cmd_mkfs(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	uint64_t mb = 0;
	block_device_t *dev;

	if (argc < 2) {
		printf("  usage: mkfs <dev> [mb]\n");
		return;
	}
	dev = block_by_name(argv[1]);
	if (!dev || !dev->write_sectors) {
		printf("  no writable block device: %s\n", argv[1]);
		return;
	}
	if (argc >= 3 && !parse_u64(argv[2], &mb)) {
		printf("  bad size\n");
		return;
	}
	if (ext4_format(dev, (uint32_t)mb) != 0)
		printf("  format failed\n");
}

static void cmd_mount(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	block_device_t *dev;

	if (argc < 2) {
		fs_mount_t *m = fs_current();
		if (!m) {
			printf("  no filesystem mounted\n");
			return;
		}
		if (m->fs_type == FS_TYPE_FAT32)
			printf("  %s: FAT32, %u sectors x %u bytes, %u clusters\n",
			       m->devname, m->fat_total, m->fat_bps,
			       (m->fat_total - m->fat_data_start) / m->fat_spc);
		else
			printf("  %s: ext4, %u blocks x %u bytes, %u free block(s)\n",
			       m->devname, m->blocks, m->block_size,
			       m->free_blocks);
		return;
	}
	dev = block_by_name(argv[1]);
	if (!dev) {
		printf("  no block device: %s\n", argv[1]);
		return;
	}
	if (fs_mount(dev) != 0) {
		printf("  mount failed: unsupported filesystem\n");
		return;
	}
	printf("  mounted %s as %s\n", dev->name,
	       fs_current()->fs_type == FS_TYPE_FAT32 ? "FAT32" : "ext4");
}

static void cmd_umount(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	char name[16];
	uint32_t i = 0;
	const char *src = argc >= 2 ? argv[1] :
	                  (fs_current() ? fs_current()->devname : 0);

	if (!src) {
		printf("  nothing mounted\n");
		return;
	}
	while (src[i] && i < sizeof(name) - 1) { name[i] = src[i]; i++; }
	name[i] = 0;                       /* copy before fs_umount clears it */
	if (fs_umount(name) != 0) {
		printf("  not mounted: %s\n", name);
		return;
	}
	printf("  unmounted %s\n", name);
}

static void cmd_ls(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	fs_mount_t *m = fs_current();

	if (!m) {
		printf("  no filesystem mounted\n");
		return;
	}
	if (m->fs_type == FS_TYPE_FAT32)
		fat32_ls(m, argc >= 2 ? argv[1] : "/");
	else
		ext4_ls(m, argc >= 2 ? argv[1] : "/");
}

static void cmd_cat(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	fs_mount_t *m = fs_current();

	if (!m) {
		printf("  no filesystem mounted\n");
		return;
	}
	if (argc < 2) {
		printf("  usage: cat <path>\n");
		return;
	}
	if (m->fs_type == FS_TYPE_FAT32)
		fat32_cat(m, argv[1]);
	else
		ext4_cat(m, argv[1]);
}

static void cmd_slab(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	if (argc >= 2 && str_eq(argv[1], "test")) {
		void *p[8];
		for (uint32_t i = 0; i < 8; i++) {
			p[i] = kmalloc(64 + i * 32);
			if (!p[i]) {
				printf("  kmalloc failed at %d\n", i);
				return;
			}
			*(volatile uint64_t *)p[i] = 0x5a5a0000UL + i;
		}
		printf("  allocated 8 objects; first=0x%lX value=0x%lX\n",
		       (uint64_t)(uintptr_t)p[0],
		       *(volatile uint64_t *)p[0]);
		kfree(p[2]);
		kfree(p[5]);
		printf("  freed 2 objects\n");
	}
	slub_dump();
}

static void cmd_draw(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	if (virtio_gpu_scanout_count() > 1) {
		virtio_gpu_draw_demo(1);
		/* Push only screen 1 so the demo overwrites its old console text. */
		virtio_gpu_flush_one(1);
		printf("  graphics demo drawn on screen 1\n");
	} else {
		printf("  no secondary screen\n");
	}
}

static void cmd_mm(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)bi;
	uint64_t va, pa, n;

	if (argc < 2) {
		printf("  usage: mm info|test|walk <va>|map <va> <pa> <n>|unmap <va> <n>\n");
		return;
	}
	if (str_eq(argv[1], "info")) {
		printf("  satp=0x%016lX root=0x%016lX pages=%d\n",
		       read_satp(), mm_root(), mm_pages_used());
	} else if (str_eq(argv[1], "test")) {
		va = 0x10000000000ULL;          /* 1TB, outside identity map */
		pa = mm_demo_paddr();
		if (mm_map(va, pa, 4096, RVA23_PTE_R | RVA23_PTE_W)) {
			printf("  map failed\n");
			return;
		}
		mm_dump(va);
		{
			uint64_t tp = 0;
			mm_translate(va, &tp);
			printf("  translate -> 0x%lX\n", tp);
		}
		*(volatile uint64_t *)(uintptr_t)va = 0xA5A5A5A5UL;
		printf("  write/read via 1TB VA: 0x%lX\n",
		       *(volatile uint64_t *)(uintptr_t)va);
		mm_dump(va);
		mm_unmap(va, 4096);
		printf("  unmapped, pages used=%d\n", mm_pages_used());
	} else if (str_eq(argv[1], "walk") && argc >= 3) {
		if (!parse_u64(argv[2], &va))
			printf("  bad address\n");
		else
			mm_dump(va);
	} else if (str_eq(argv[1], "map") && argc >= 5) {
		if (!parse_u64(argv[2], &va) || !parse_u64(argv[3], &pa) ||
		    !parse_u64(argv[4], &n) || (n & 4095))
			printf("  bad arguments (size must be 4KB multiple)\n");
		else
			printf("  mm_map -> %d\n", mm_map(va, pa, n,
			       RVA23_PTE_R | RVA23_PTE_W | RVA23_PTE_X));
	} else if (str_eq(argv[1], "unmap") && argc >= 4) {
		if (!parse_u64(argv[2], &va) || !parse_u64(argv[3], &n) || (n & 4095))
			printf("  bad arguments\n");
		else
			printf("  mm_unmap -> %d\n", mm_unmap(va, n));
	} else {
		printf("  unknown mm command\n");
	}
}

void cmd_screen(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv;

	if (!bi || !bi->gop_count) {
		printf("  no GOP screen reported by firmware\n");
		return;
	}

	printf("\n  %d screen(s) reported by firmware\n", bi->gop_count);
	for (uint32_t i = 0; i < bi->gop_count && i < RVA23_MAX_GOP; i++) {
		const rva23_gop_info_t *g = &bi->gop[i];

		printf("  Screen %d: current %d x %d, pitch %d, format %d (mode %d)\n",
		       i, g->current_width, g->current_height, g->current_pitch,
		       g->current_format, g->current_mode);
		printf("    supported modes (%d):\n", g->mode_count);
		for (uint32_t m = 0; m < g->mode_count; m++)
			printf("      %2d: %5d x %5d  pitch %5d  fmt %d  %s\n",
			       m, g->modes[m].width, g->modes[m].height,
			       g->modes[m].pitch, g->modes[m].format,
			       (m == g->current_mode) ? "*" : "");
	}
}

static void cmd_reboot(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	printf("  SBI system reset: reboot\r\n");
	printf("  SBI returned error %d (firmware may not implement SRST; use QEMU monitor 'system_reset')\n", sbi_system_reset(1));
}

static void cmd_poweroff(int argc, char **argv, const rva23_boot_info_t *bi)
{
	(void)argc; (void)argv; (void)bi;
	printf("  SBI system reset: shutdown\n");
	printf("  SBI returned error %d (firmware may not implement SRST; use Ctrl+A X)\n", sbi_system_reset(0));
}

void shell_loop(const rva23_boot_info_t *bi)
{
	static const struct {
		const char *name;
		cmd_fn fn;
	} commands[] = {
		{"help",	cmd_help},
		{"info",	cmd_info},
		{"satp",	cmd_satp},
		{"csr",		cmd_csr},
		{"time",	cmd_time},
		{"task",	cmd_task},
		{"pcie",	cmd_pcie},
		{"screen",	cmd_screen},
		{"mm",		cmd_mm},
		{"draw",	cmd_draw},
		{"slab",	cmd_slab},
		{"blk",		cmd_blk},
		{"part",	cmd_part},
		{"mkfs",	cmd_mkfs},
		{"mount",	cmd_mount},
		{"umount",	cmd_umount},
		{"ls",		cmd_ls},
		{"cat",		cmd_cat},
		{"exec",	cmd_exec},
		{"res",		cmd_res},
		{"hart",	cmd_hart},
		{"mem",		cmd_mem},
		{"fdt",		cmd_fdt},
		{"echo",	cmd_echo},
		{"clear",	cmd_clear},
		{"reboot",	cmd_reboot},
		{"poweroff",	cmd_poweroff},
	};

	printf("\n==============================================================================\n");
	printf("  Type 'help' for commands.\n");

	for (;;) {
		char line[256];
		char *argv[16];
		int argc = 0;
		char *p;

		printf("Kernel# ");
		read_line(line, sizeof(line));

		p = line;
		while (*p) {
			while (*p == ' ' || *p == '\t')
				p++;
			if (!*p)
				break;
			if (argc < (int)(sizeof(argv) / sizeof(argv[0])))
				argv[argc++] = p;
			while (*p && *p != ' ' && *p != '\t')
				p++;
			if (*p)
				*p++ = '\0';
		}

		if (argc == 0)
			continue;

		int found = 0;
		for (unsigned i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
			if (str_eq(argv[0], commands[i].name)) {
				commands[i].fn(argc, argv, bi);
				found = 1;
				break;
			}
		}
		if (!found)
			printf("  unknown command: %s  (try 'help')\n", argv[0]);
	}
}

