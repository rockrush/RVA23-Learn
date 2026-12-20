/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Flow:
 *   1. Report firmware, current satp mode, FDT (RVA23 ISA / MMU), MP and GOP.
 *   2. Load an ELF64 RISC-V kernel from the ESP at its physical load address.
 *   3. Build Sv57 page tables (0..512GB identity map, 1GB huge pages).
 *   4. Copy the EFI memory map into loader-owned pages and fill boot info.
 *   5. ExitBootServices, install Sv57 satp, jump to kernel(a0=info, a1=stack).
 *
 * Built with gnu-efi for riscv64; output uses ConOut (serial) before handoff.
 */
#include <efi.h>
#include <efilib.h>
#include <stdint.h>

#include "boot.h"
#include "fdt.h"

#ifndef BOOT_KERNEL_FILENAME
#define BOOT_KERNEL_FILENAME  L"kernel.elf"
#endif

/* Device Tree configuration table GUID (UEFI spec, "Device Tree Blob"). */
static EFI_GUID gFdtTableGuid = {
	0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}
};
static EFI_GUID gGopGuid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
static EFI_GUID gMpGuid  = EFI_MP_SERVICES_PROTOCOL_GUID;

/* FDT totalsize field offset in the header (big endian). */
static UINT32 FdtTotalSize(const VOID *fdt)
{
	const UINT8 *b = (const UINT8 *)fdt;
	return ((UINT32)b[4] << 24) | ((UINT32)b[5] << 16) | ((UINT32)b[6] << 8) | (UINT32)b[7];
}

/* ---------------- minimal ELF64 definitions (no host elf.h) -------------- */
#define ELFCLASS64	2
#define EM_RISCV	243
#define ET_EXEC		2
#define PT_LOAD		1

typedef struct {
	unsigned char e_ident[16];
	UINT16 e_type;
	UINT16 e_machine;
	UINT32 e_version;
	UINT64 e_entry;
	UINT64 e_phoff;
	UINT64 e_shoff;
	UINT32 e_flags;
	UINT16 e_ehsize;
	UINT16 e_phentsize;
	UINT16 e_phnum;
	UINT16 e_shnum;
	UINT16 e_shentsize;
	UINT16 e_shstrndx;
} Elf64_Ehdr;

typedef struct {
	UINT32 p_type;
	UINT32 p_flags;
	UINT64 p_offset;
	UINT64 p_vaddr;
	UINT64 p_paddr;
	UINT64 p_filesz;
	UINT64 p_memsz;
	UINT64 p_align;
} Elf64_Phdr;

/* ---------------- utility ------------------------------------------------ */
static UINT64 ReadSatp(VOID)
{
	UINT64 v;
	__asm__ volatile ("csrr %0, satp" : "=r" (v));
	return v;
}

static UINT64 ReadSstatus(VOID)
{
	UINT64 v;
	__asm__ volatile ("csrr %0, sstatus" : "=r" (v));
	return v;
}

/* SBI HSM: sbi_hart_get_status (EID 0x48534D "HSM", FID 2).
 * Returns 0 on success and writes the HSM state to *State.
 * HSM state 0 = STARTED, 1 = STOPPED. */
static EFI_STATUS SbiHartGetStatus(UINT64 HartId, UINT64 *State)
{
	register UINT64 a0 __asm__("a0") = HartId;
	register UINT64 a1 __asm__("a1") = 0;
	register UINT64 a6 __asm__("a6") = 2;
	register UINT64 a7 __asm__("a7") = 0x48534DU;
	__asm__ volatile ("ecall"
			  : "+r" (a0), "+r" (a1), "+r" (a6), "+r" (a7)
			  : : "memory");
	if (a0)
		return EFI_DEVICE_ERROR;
	*State = a1;
	return EFI_SUCCESS;
}

/* The executing hart cannot read mhartid in S-mode (illegal instruction).
 * Find it by asking SBI which hart is currently STARTED. */
static UINT64 DetectBootHart(VOID)
{
	for (UINT64 hart = 0; hart < 64; hart++) {
		UINT64 state = 1;
		if (!EFI_ERROR(SbiHartGetStatus(hart, &state)) && state == 0)
			return hart;
	}
	return 0;
}

/* Count harts that SBI accepts (fallback when FDT/MP services are absent). */
static UINT64 CountSbiHarts(VOID)
{
	UINT64 count = 0;
	for (UINT64 hart = 0; hart < 64; hart++) {
		UINT64 state;
		if (!EFI_ERROR(SbiHartGetStatus(hart, &state)))
			count++;
	}
	return count;
}

static const CHAR16 *PagingName(UINTN mode)
{
	switch (mode) {
	case 0:  return L"Bare";
	case 8:  return L"Sv39";
	case 9:  return L"Sv48";
	case 10: return L"Sv57 (RVA23 target)";
	default: return L"unknown";
	}
}

static VOID Hdr(const CHAR16 *title)
{
	Print(L"\r\n------------------------------------------------------------------------------\r\n");
	Print(L"%s\r\n", title);
	Print(L"------------------------------------------------------------------------------\r\n");
}

static VOID PrintAscii(const char *s)
{
	CHAR16 buf[512];
	UINTN i;

	if (!s) {
		Print(L"(none)");
		return;
	}
	for (i = 0; i < 510 && s[i]; i++)
		buf[i] = (CHAR16)(unsigned char)s[i];
	buf[i] = 0;
	Print(L"%s", buf);
}

static BOOLEAN GuidEqual(const EFI_GUID *a, const EFI_GUID *b)
{
	if (!a || !b)
		return FALSE;
	return a->Data1 == b->Data1 && a->Data2 == b->Data2 && a->Data3 == b->Data3 &&
		a->Data4[0] == b->Data4[0] && a->Data4[1] == b->Data4[1] &&
		a->Data4[2] == b->Data4[2] && a->Data4[3] == b->Data4[3] &&
		a->Data4[4] == b->Data4[4] && a->Data4[5] == b->Data4[5] &&
		a->Data4[6] == b->Data4[6] && a->Data4[7] == b->Data4[7];
}

/* ---------------- firmware / FDT / MP / GOP reporting ------------------- */

static VOID ReportFirmware(EFI_SYSTEM_TABLE *ST)
{
	UINT32 major = (ST->Hdr.Revision >> 16) & 0xffff;
	UINT32 minor = ST->Hdr.Revision & 0xffff;
	UINT64 satp = ReadSatp();

	Hdr(L"1. Firmware and CPU state");
	Print(L"  UEFI	  : %s %d.%02d (Hdr.Revision=0x%08lx)\r\n", ST->FirmwareVendor ? ST->FirmwareVendor : L"(null)",
		major, minor, (UINT64)ST->Hdr.Revision);
	Print(L"  satp	  : 0x%016lx (MODE=%lu -> %s)\r\n",
		satp, (UINT64)((satp >> 60) & 0xf), PagingName((satp >> 60) & 0xf));
	Print(L"  sstatus : 0x%016lx (UXL=%lu)\r\n", ReadSstatus(), (UINT64)((ReadSstatus() >> 32) & 3));
	Print(L"  Note	  : we use OWN Sv57 tables before handoff, above is only informational\r\n");
}

static VOID ReportFdt(EFI_SYSTEM_TABLE *ST, VOID **FdtOut, UINT64 *IsaFlagsOut, UINT64 *CpuCountOut)
{
	UINTN i;
	VOID *fdt = NULL;
	rva23_fdt_info_t info;

	Hdr(L"2. RVA23 / Sv57 device tree (EFI configuration table)");
	for (i = 0; i < ST->NumberOfTableEntries; i++) {
		if (GuidEqual(&ST->ConfigurationTable[i].VendorGuid, &gFdtTableGuid)) {
			fdt = ST->ConfigurationTable[i].VendorTable;
			break;
		}
	}
	if (!fdt) {
		Print(L"  !! No FDT configuration table found. Installed tables:\r\n");
		for (i = 0; i < ST->NumberOfTableEntries; i++) {
			EFI_GUID *g = &ST->ConfigurationTable[i].VendorGuid;
			Print(L"	 [%02lu] %08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x\r\n",
				(UINT64)i, (UINT64)g->Data1, g->Data2, g->Data3,
				g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3],
				g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
		}
		*FdtOut = NULL;
		*IsaFlagsOut = 0;
		*CpuCountOut = 0;
		return;
	}

	Print(L"  FDT at	 : 0x%016lx\r\n", (UINT64)(UINTN)fdt);
	if (rva23_fdt_parse(fdt, &info) != 0) {
		Print(L"  !! Malformed FDT.\r\n");
		*FdtOut = fdt;
		*IsaFlagsOut = 0;
		*CpuCountOut = 0;
		return;
	}

	Print(L"  model	  : "); PrintAscii(info.model); Print(L"\r\n");
	Print(L"  compatible : "); PrintAscii(info.compat); Print(L"\r\n");
	Print(L"  CPU nodes  : %lu\r\n", (UINT64)info.cpu_count);
	Print(L"  riscv,isa  : "); PrintAscii(info.isa); Print(L"\r\n");
	Print(L"  mmu-type   : "); PrintAscii(info.mmu); Print(L"\r\n");

	UINT64 f = info.decoded_flags;
	Print(L"  ISA flags  : 0x%04lx [ %s%s%s%s%s%s%s%s%s%s ]\r\n", f,
		(f & RVA23_ISA_M)  ? L"M "  : L"",
		(f & RVA23_ISA_A)  ? L"A "  : L"",
		(f & RVA23_ISA_F)  ? L"F "  : L"",
		(f & RVA23_ISA_D)  ? L"D "  : L"",
		(f & RVA23_ISA_C)  ? L"C "  : L"",
		(f & RVA23_ISA_V)  ? L"V "  : L"",
		(f & RVA23_ISA_ZBA)? L"Zba ": L"",
		(f & RVA23_ISA_ZBB)? L"Zbb ": L"",
		(f & RVA23_ISA_ZBS)? L"Zbs ": L"",
		(f & RVA23_ISA_SV57)? L"Sv57": L"");

	*FdtOut = fdt;
	*IsaFlagsOut = info.decoded_flags;
	*CpuCountOut = (UINT64)info.cpu_count;
}

static VOID ReportMp(EFI_SYSTEM_TABLE *ST, UINT64 *CpuCountOut, UINT64 *BspHartOut)
{
	EFI_MP_SERVICES_PROTOCOL *mp = NULL;
	EFI_STATUS st;
	UINTN total = 0, enabled = 0, i;

	Hdr(L"3. Multiprocessor information (EFI MP Services)");
	*BspHartOut = DetectBootHart();
	Print(L"  Boot hart (SBI HSM): %lu\r\n", (UINT64)*BspHartOut);

	st = ST->BootServices->LocateProtocol(&gMpGuid, NULL, (VOID **)&mp);
	if (EFI_ERROR(st) || !mp) {
		Print(L"  EFI_MP_SERVICES_PROTOCOL unavailable (Status=%r).\r\n", st);
		if (*CpuCountOut == 0) {
			*CpuCountOut = CountSbiHarts();
			Print(L"  Hart count (SBI HSM): %lu\r\n", (UINT64)*CpuCountOut);
		}
		return;
	}
	st = mp->GetNumberOfProcessors(mp, &total, &enabled);
	if (EFI_ERROR(st)) {
		Print(L"  GetNumberOfProcessors failed (Status=%r).\r\n", st);
		if (*CpuCountOut == 0) {
			*CpuCountOut = CountSbiHarts();
			Print(L"  Hart count (SBI HSM): %lu\r\n", (UINT64)*CpuCountOut);
		}
		return;
	}
	Print(L"  Processors : %lu (enabled %lu)\r\n", (UINT64)total, (UINT64)enabled);
	*CpuCountOut = (UINT64)enabled;

	/* APs are left in their firmware state; the kernel starts them via SBI HSM. */
	for (i = 0; i < total && i < 64; i++) {
		EFI_PROCESSOR_INFORMATION pi;
		if (EFI_ERROR(mp->GetProcessorInfo(mp, i, &pi)))
			continue;
		if (pi.StatusFlag & PROCESSOR_AS_BSP_BIT)
			Print(L"  MP-service BSP ProcessorId=0x%016lx (hart id taken from SBI HSM)\r\n",
			      (UINT64)pi.ProcessorId);
	}
	if (*CpuCountOut == 0) {
		*CpuCountOut = CountSbiHarts();
		Print(L"  Hart count (SBI HSM): %lu\r\n", (UINT64)*CpuCountOut);
	}
	Print(L"  Harts are handed to the kernel via boot info; AP startup is the kernel's job.\r\n");
}

static VOID ReportGop(EFI_BOOT_SERVICES *BS, rva23_boot_info_t *bi)
{
	EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
	EFI_HANDLE *handles = NULL;
	UINTN count = 0, i;
	EFI_STATUS st;

	st = BS->LocateHandleBuffer(ByProtocol, &gGopGuid, NULL, &count, &handles);
	if (EFI_ERROR(st) || !count || !handles)
		return;

	if (count > RVA23_MAX_GOP)
		count = RVA23_MAX_GOP;
	bi->gop_count = (UINT32)count;

	for (i = 0; i < count; i++) {
		EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *mi = NULL;
		rva23_gop_info_t *gi = &bi->gop[i];
		UINTN size = 0;
		UINT32 mode;

		st = BS->HandleProtocol(handles[i], &gGopGuid, (VOID **)&gop);
		if (EFI_ERROR(st) || !gop || !gop->Mode)
			continue;

		gi->current_mode = (UINT32)gop->Mode->Mode;
		gi->current_width = gop->Mode->Info->HorizontalResolution;
		gi->current_height = gop->Mode->Info->VerticalResolution;
		gi->current_pitch = gop->Mode->Info->PixelsPerScanLine;
		gi->current_format = (UINT32)gop->Mode->Info->PixelFormat;

		for (mode = 0; mode < (UINT32)gop->Mode->MaxMode &&
		                mode < RVA23_MAX_GOP_MODES; mode++) {
			if (EFI_ERROR(gop->QueryMode(gop, mode, &size, &mi)) || !mi)
				continue;
			gi->modes[mode].width = mi->HorizontalResolution;
			gi->modes[mode].height = mi->VerticalResolution;
			gi->modes[mode].pitch = mi->PixelsPerScanLine;
			gi->modes[mode].format = (UINT32)mi->PixelFormat;
			gi->mode_count = mode + 1;
			BS->FreePool(mi);
			mi = NULL;
		}

		/* Keep the mode configured by QEMU/the firmware.  The mode list is
		 * still handed to the kernel so `res` can select another one. */

		/* The kernel console uses the first GOP output. */
		if (i == 0) {
			bi->fb_base = (UINT64)gop->Mode->FrameBufferBase;
			bi->fb_size = (UINT64)gop->Mode->FrameBufferSize;
			bi->fb_width = gi->current_width;
			bi->fb_height = gi->current_height;
			bi->fb_pitch = gi->current_pitch;
			bi->fb_format = gi->current_format;
			bi->fb_bpp = 32;
		}
	}

	BS->FreePool(handles);

	if (bi->fb_base && bi->fb_size) {
		Hdr(L"4. Graphics output");
		Print(L"  Screens	: %lu (framebuffer 0x%016lx, %lu bytes, %lu x %lu)\r\n", (UINT64)bi->gop_count,
			bi->fb_base, bi->fb_size, (UINT64)bi->fb_width, (UINT64)bi->fb_height);
	}
}

/* ---------------- ELF loading ------------------------------------------- */
static EFI_STATUS ReadWholeFile(EFI_BOOT_SERVICES *BS, EFI_FILE_PROTOCOL *File, UINT8 **BufOut, UINTN *SizeOut)
{
	EFI_STATUS st;
	EFI_FILE_INFO *info = NULL;
	UINTN infoSize = 0, size, read;
	UINT8 *buf = NULL;

	st = File->GetInfo(File, &gEfiFileInfoGuid, &infoSize, NULL);
	if (st != EFI_BUFFER_TOO_SMALL)
		return st;
	st = BS->AllocatePool(EfiLoaderData, infoSize, (VOID **)&info);
	if (EFI_ERROR(st)) return st;
	st = File->GetInfo(File, &gEfiFileInfoGuid, &infoSize, info);
	if (EFI_ERROR(st)) { BS->FreePool(info); return st; }

	size = (UINTN)info->FileSize;
	BS->FreePool(info);
	if (size < sizeof(Elf64_Ehdr) || size > (64U << 20))
		return EFI_INVALID_PARAMETER;

	st = BS->AllocatePool(EfiLoaderData, size, (VOID **)&buf);
	if (EFI_ERROR(st)) return st;
	read = size;
	st = File->Read(File, &read, buf);
	if (EFI_ERROR(st) || read != size) {
		BS->FreePool(buf);
		return EFI_LOAD_ERROR;
	}

	*BufOut = buf;
	*SizeOut = size;
	return EFI_SUCCESS;
}

static EFI_STATUS LoadKernel(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *ST, rva23_boot_info_t *bi)
{
	EFI_BOOT_SERVICES *BS = ST->BootServices;
	EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
	EFI_FILE_PROTOCOL *root = NULL, *file = NULL;
	UINT8 *buf = NULL;
	UINTN size = 0;
	Elf64_Ehdr *eh;
	Elf64_Phdr *ph;
	UINTN i;
	EFI_STATUS st;
	BOOLEAN ok = FALSE;

	(void)ImageHandle;
	Hdr(L"5. Load ELF64 kernel from ESP");

	st = BS->LocateProtocol(&gEfiSimpleFileSystemProtocolGuid, NULL, (VOID **)&fs);
	if (EFI_ERROR(st) || !fs) {
		Print(L"  !! No simple filesystem protocol (Status=%r).\r\n", st);
		return EFI_NOT_FOUND;
	}
	st = fs->OpenVolume(fs, &root);
	if (EFI_ERROR(st)) { Print(L"  !! OpenVolume failed (%r).\r\n", st); return st; }
	st = root->Open(root, &file, (CHAR16 *)BOOT_KERNEL_FILENAME, EFI_FILE_MODE_READ, 0);
	if (EFI_ERROR(st)) {
		Print(L"  !! Cannot open %s (%r).\r\n", BOOT_KERNEL_FILENAME, st);
		root->Close(root);
		return st;
	}
	Print(L"  File	: %s\r\n", BOOT_KERNEL_FILENAME);

	st = ReadWholeFile(BS, file, &buf, &size);
	file->Close(file);
	root->Close(root);
	if (EFI_ERROR(st)) {
		Print(L"  !! Read file failed (%r).\r\n", st);
		return st;
	}
	Print(L"  Size	: %lu bytes\r\n", (UINT64)size);

	eh = (Elf64_Ehdr *)buf;
	if (eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' ||
		eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F' ||
		eh->e_ident[4] != ELFCLASS64 || eh->e_machine != EM_RISCV ||
		eh->e_type != ET_EXEC) {
		Print(L"  !! Not an ELF64 RISC-V executable.\r\n");
		st = EFI_INVALID_PARAMETER;
		goto out;
	}
	if (eh->e_phentsize != sizeof(Elf64_Phdr) ||
		(UINTN)eh->e_phoff + eh->e_phnum * eh->e_phentsize > size) {
		Print(L"  !! Invalid program header table.\r\n");
		st = EFI_INVALID_PARAMETER;
		goto out;
	}

	Print(L"  Entry   : 0x%016lx\r\n", eh->e_entry);
	bi->kernel_entry = eh->e_entry;

	ph = (Elf64_Phdr *)(buf + eh->e_phoff);
	for (i = 0; i < eh->e_phnum; i++) {
		Elf64_Phdr *p = &ph[i];
		UINT64 paddr = p->p_paddr ? p->p_paddr : p->p_vaddr;
		UINTN pages;
		EFI_PHYSICAL_ADDRESS dest;

		if (p->p_type != PT_LOAD || p->p_memsz == 0)
			continue;
		if (p->p_filesz > p->p_memsz ||	(p->p_offset + p->p_filesz) > size || (paddr & (EFI_PAGE_SIZE - 1)) != 0) {
			Print(L"  !! Invalid/unaligned PT_LOAD[%lu].\r\n", (UINT64)i);
			st = EFI_INVALID_PARAMETER;
			goto out;
		}
		if (p->p_vaddr != paddr) {
			Print(L"  !! PT_LOAD[%lu] vaddr != paddr; relocation unsupported.\r\n", (UINT64)i);
			st = EFI_UNSUPPORTED;
			goto out;
		}

		pages = EFI_SIZE_TO_PAGES((UINTN)p->p_memsz);
		dest = (EFI_PHYSICAL_ADDRESS)paddr;
		st = BS->AllocatePages(AllocateAddress, EfiLoaderCode, pages, &dest);
		if (EFI_ERROR(st)) {
			Print(L"  !! AllocatePages(0x%016lx, %lu pages) failed (%r).\r\n", paddr, (UINT64)pages, st);
			goto out;
		}
		if (p->p_filesz)
			CopyMem((VOID *)(UINTN)dest, buf + p->p_offset, (UINTN)p->p_filesz);
		if (p->p_memsz > p->p_filesz)
			SetMem((UINT8 *)(UINTN)dest + p->p_filesz, (UINTN)(p->p_memsz - p->p_filesz), 0);

		Print(L"  PT_LOAD[%lu]: 0x%016lx <- file 0x%lx, mem 0x%lx (%lu pages)\r\n",
			  (UINT64)i, paddr, (UINT64)p->p_filesz, (UINT64)p->p_memsz, (UINT64)pages);
	}
	ok = TRUE;
	st = EFI_SUCCESS;

out:
	BS->FreePool(buf);
	if (!ok)
		return st;

	Print(L"  >> Kernel loaded. Handoff entry 0x%016lx\r\n", bi->kernel_entry);
	return EFI_SUCCESS;
}

/* ---------------- Sv57 page tables -------------------------------------- */

/*
 * 3 pages, identity map 0..512GB using 1GB huge pages at level 2:
 *   L4[0] -> L3, L3[0] -> L2, L2[0..511] -> 1GB pages
 * All physical addresses used by firmware/kernel (DRAM, CLINT, UART, PCI) are inside this window.
 */
static UINT64 BuildSv57(EFI_BOOT_SERVICES *BS, UINT64 *RootPaddrOut)
{
	EFI_STATUS st;
	EFI_PHYSICAL_ADDRESS pa;
	volatile UINT64 *l4, *l3, *l2;
	UINTN i;

	Hdr(L"6. Set up Sv57 page tables");
	/* 3 pages: root L4, L3, and L2 with 512 x 1GB huge pages (0..512GB). */
	st = BS->AllocatePages(AllocateAnyPages, EfiLoaderData, 3, &pa);
	if (EFI_ERROR(st)) {
		Print(L"  !! AllocatePages(page tables) failed (%r).\r\n", st);
		return 0;
	}
	l4 = (volatile UINT64 *)(UINTN)pa;
	l3 = (volatile UINT64 *)(UINTN)(pa + 4096);
	l2 = (volatile UINT64 *)(UINTN)(pa + 8192);

	for (i = 0; i < 512; i++) {
		l4[i] = 0;
		l3[i] = 0;
		l2[i] = 0;
	}

	l4[0] = ((UINT64)(UINTN)l3 >> 2) | RVA23_PTE_V | RVA23_PTE_G;
	l3[0] = ((UINT64)(UINTN)l2 >> 2) | RVA23_PTE_V | RVA23_PTE_G;
	for (i = 0; i < 512; i++) {
		UINT64 phys = (UINT64)i << 30;
		/* PTE PPN = phys >> 12 (as for any PTE), encoded as phys >> 2.
		 * Low PPN bits are naturally zero because phys is 1GB-aligned. */
		l2[i] = (phys >> 2) | RVA23_PTE_V | RVA23_PTE_R | RVA23_PTE_W | RVA23_PTE_X | RVA23_PTE_G |
				RVA23_PTE_A | RVA23_PTE_PS;
	}
	__asm__ volatile ("fence rw, rw" ::: "memory");

	*RootPaddrOut = (UINT64)pa;
	Print(L"  Tables  : 0x%016lx (L4/L3/L2), 512 x 1GB identity pages\r\n", pa);
	Print(L"  satp	: 0x%016lx (MODE=10)\r\n", (RVA23_SV57_MODE << 60) | ((UINT64)pa >> 12));
	return (UINT64)pa;
}

/* ---------------- memory map / handoff ---------------------------------- */

/* Allocate one generously sized buffer up front.  Doing this before the
 * final refresh keeps GetMemoryMap -> ExitBootServices free of allocations. */
static EFI_STATUS AllocateMapBuffer(EFI_BOOT_SERVICES *BS, EFI_MEMORY_DESCRIPTOR **MapOut,
		UINTN *CapacityOut, UINTN *DescSizeOut)
{
	EFI_STATUS st;
	UINTN size = 0, ds = 0, key = 0;
	UINT32 dv = 0;
	EFI_PHYSICAL_ADDRESS pa;

	st = BS->GetMemoryMap(&size, NULL, &key, &ds, &dv);
	if (EFI_ERROR(st) && st != EFI_BUFFER_TOO_SMALL)
		return st;
	if (!ds)
		return EFI_INVALID_PARAMETER;

	size += ds * 32;
	st = BS->AllocatePages(AllocateAnyPages, EfiLoaderData, EFI_SIZE_TO_PAGES(size), &pa);
	if (EFI_ERROR(st))
		return st;

	*MapOut = (EFI_MEMORY_DESCRIPTOR *)(UINTN)pa;
	*CapacityOut = size;
	*DescSizeOut = ds;
	return EFI_SUCCESS;
}

/* Refresh into an existing buffer; performs no UEFI allocations. */
static EFI_STATUS RefreshMemoryMap(EFI_BOOT_SERVICES *BS, EFI_MEMORY_DESCRIPTOR *Map,
		UINTN Capacity, UINTN *SizeOut, UINTN *KeyOut, UINTN *DescSizeOut)
{
	EFI_STATUS st;
	UINTN size = Capacity, key = 0, ds = 0;
	UINT32 dv = 0;

	st = BS->GetMemoryMap(&size, Map, &key, &ds, &dv);
	if (EFI_ERROR(st))
		return st;
	*SizeOut = size;
	*KeyOut = key;
	*DescSizeOut = ds;
	return EFI_SUCCESS;
}

static const CHAR16 *MemTypeName(UINT32 type)
{
	switch (type) {
	case EfiReservedMemoryType:	return L"Reserved";
	case EfiLoaderCode:		return L"LoaderCode";
	case EfiLoaderData:		return L"LoaderData";
	case EfiBootServicesCode:	return L"BSCode";
	case EfiBootServicesData:	return L"BSData";
	case EfiRuntimeServicesCode:	return L"RTCode";
	case EfiRuntimeServicesData:	return L"RTData";
	case EfiConventionalMemory:	return L"Free";
	case EfiUnusableMemory:		return L"Unusable";
	case EfiACPIReclaimMemory:	return L"ACPIReclaim";
	case EfiACPIMemoryNVS:		return L"ACPI_NVS";
	case EfiMemoryMappedIO:		return L"MMIO";
	case EfiMemoryMappedIOPortSpace:return L"MMIOPort";
	case EfiPersistentMemory:	return L"Persistent";
	default:			return L"Other";
	}
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
	EFI_BOOT_SERVICES *BS = SystemTable->BootServices;
	EFI_STATUS st;
	VOID *fdt = NULL;
	UINT64 isa_flags = 0, cpu_count = 0, bsp_hart = 0, root_pa = 0;
	EFI_PHYSICAL_ADDRESS info_pa, stack_pa;
	rva23_boot_info_t *bi;
	EFI_MEMORY_DESCRIPTOR *map = NULL;
	UINTN map_size = 0, map_key = 0, desc_size = 0, map_capacity = 0, count, i;
	UINT64 satp;
	typedef VOID (*KernelEntry)(UINT64, UINT64);
	KernelEntry jump;

	InitializeLib(ImageHandle, SystemTable);

	Print(L"\r\n==============================================================================\r\n");
	Print(L"\tBootloader for RVA23 + Sv57 UEFI Device\r\n");
	Print(L"==============================================================================");
	ReportFirmware(SystemTable);
	ReportFdt(SystemTable, &fdt, &isa_flags, &cpu_count);
	ReportMp(SystemTable, &cpu_count, &bsp_hart);

	/* Boot info page. */
	st = BS->AllocatePages(AllocateAnyPages, EfiLoaderData, 2, &info_pa);
	if (EFI_ERROR(st)) {
		Print(L"  !! AllocatePages(boot info) failed (%r).\r\n", st);
		return st;
	}
	bi = (rva23_boot_info_t *)(UINTN)info_pa;
	SetMem(bi, 8192, 0);
	bi->magic = RVA23_BOOT_MAGIC;
	bi->version = RVA23_BOOT_VERSION;
	bi->size = sizeof(*bi);
	bi->hart_id = bsp_hart;
	bi->cpu_count = cpu_count;
	bi->isa_flags = isa_flags;

	/* The firmware's FDT lives in boot-services memory, which the kernel may reuse.
	 * Copy it into loader-owned pages so it remains valid after ExitBootServices (and so the kernel shell can parse it). */
	if (fdt) {
		UINT32 fdt_size = FdtTotalSize(fdt);
		EFI_PHYSICAL_ADDRESS fdt_pa;
		if (fdt_size >= 40 && fdt_size <= (1U << 20) &&
			!EFI_ERROR(BS->AllocatePages(AllocateAnyPages, EfiLoaderData, EFI_SIZE_TO_PAGES(fdt_size), &fdt_pa))) {
			CopyMem((VOID *)(UINTN)fdt_pa, fdt, fdt_size);
			bi->fdt_addr = (UINT64)fdt_pa;
			Print(L"  FDT copied to 0x%016lx (%lu bytes)\r\n", (UINT64)fdt_pa, (UINT64)fdt_size);
		} else {
			bi->fdt_addr = (UINT64)(UINTN)fdt;
			Print(L"  !! FDT copy failed; using original address\r\n");
		}
	}
	ReportGop(BS, bi);

	/* Kernel image and Sv57 tables. */
	st = LoadKernel(ImageHandle, SystemTable, bi);
	if (EFI_ERROR(st))
		return st;

	root_pa = BuildSv57(BS, &root_pa);
	if (!root_pa)
		return EFI_OUT_OF_RESOURCES;
	bi->satp = (RVA23_SV57_MODE << 60) | (root_pa >> 12);

	/* BSP stack: 16KB, handed to the kernel in a1. */
	st = BS->AllocatePages(AllocateAnyPages, EfiLoaderData, 4, &stack_pa);
	if (EFI_ERROR(st)) {
		Print(L"  !! AllocatePages(stack) failed (%r).\r\n", st);
		return st;
	}
	bi->kernel_stack_top = (UINT64)stack_pa + 16384;

	/* One buffer for both the summary and the handoff.  Allocate it first,
	 * then only refresh (no allocations) before ExitBootServices. */
	st = AllocateMapBuffer(BS, &map, &map_capacity, &desc_size);
	if (EFI_ERROR(st)) {
		Print(L"  !! AllocateMapBuffer failed (%r).\r\n", st);
		return st;
	}
	st = RefreshMemoryMap(BS, map, map_capacity, &map_size, &map_key, &desc_size);
	if (!EFI_ERROR(st)) {
		Hdr(L"7. EFI memory map (summary; full map passed to kernel)");
		count = map_size / desc_size;
		Print(L"  Descriptors: %lu, size %lu, MapKey 0x%lx\r\n", (UINT64)count, (UINT64)desc_size, (UINT64)map_key);
		for (i = 0; i < count && i < 12; i++) {
			EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)map + i * desc_size);
			Print(L"  [%02lu] %-12s phys 0x%016lx pages %lu attr 0x%lx\r\n", (UINT64)i, MemTypeName(d->Type),
				d->PhysicalStart, (UINT64)d->NumberOfPages, (UINT64)d->Attribute);
		}
		if (count > 12)
			Print(L"  ... (%lu more descriptors; full map passed to kernel)\r\n", (UINT64)(count - 12));
	}

	Hdr(L"8. Handoff");
	Print(L"  boot_info  : 0x%016lx\r\n", info_pa);
	Print(L"  stack top  : 0x%016lx\r\n", bi->kernel_stack_top);
	Print(L"  kernel ent : 0x%016lx\r\n", bi->kernel_entry);
	Print(L"  fdt		: 0x%016lx\r\n", bi->fdt_addr);
	Print(L"  Switching to Sv57 and leaving boot services ...\r\n");

	/* EDK2 signals EFI_EVENT_BEFORE_EXIT_BOOT_SERVICES on the first call; handlers there may change the memory map
	 * and invalidate the key.  Retry with a freshly fetched map, as Linux/GRUB do. */
	for (i = 0; i < 8; i++) {
		st = RefreshMemoryMap(BS, map, map_capacity, &map_size, &map_key, &desc_size);
		if (EFI_ERROR(st)) {
			Print(L"  !! GetMemoryMap failed (%r).\r\n", st);
			return st;
		}
		bi->memory_map = (UINT64)(UINTN)map;
		bi->memory_map_size = (UINT64)map_size;
		bi->memory_descriptor_size = (UINT64)desc_size;
		bi->memory_map_key = (UINT64)map_key;

		st = BS->ExitBootServices(ImageHandle, map_key);
		if (!EFI_ERROR(st))
			break;
		if (st != EFI_INVALID_PARAMETER)
			break;
	}
	if (EFI_ERROR(st)) {
		Print(L"  !! ExitBootServices failed (%r) after %lu attempts.\r\n", st, (UINT64)(i + 1));
		for (;;) __asm__ volatile ("wfi");
	}

	/* No UEFI calls after this point.  Install our Sv57 page tables. */
	satp = (RVA23_SV57_MODE << 60) | (root_pa >> 12);
	__asm__ volatile ("csrw satp, %0" : : "r" (satp) : "memory");
	__asm__ volatile ("sfence.vma x0, x0" ::: "memory");
	__asm__ volatile ("fence.i" ::: "memory");

	jump = (KernelEntry)(UINTN)bi->kernel_entry;
	jump((UINT64)(UINTN)bi, bi->kernel_stack_top);

	for (;;) __asm__ volatile ("wfi");	/* Kernel must not return. */
	return EFI_SUCCESS;
}
