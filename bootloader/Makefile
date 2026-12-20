# RVA23 + Sv57 EFI bootloader (gnu-efi/riscv64) and test payload.
GNUEFI_DIR ?= ../gnuefi-riscv64
CC      := riscv64-linux-gnu-gcc
LD      := riscv64-linux-gnu-ld
OBJCOPY := riscv64-linux-gnu-objcopy

# NOTE: do not force -march/-mabi for the EFI app: the prebuilt gnu-efi
# crt0/libs use the toolchain default (soft-float) and must match.
CFLAGS := -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -mcmodel=medany -fno-strict-aliasing -Wall -Wextra -O2

EFI_CFLAGS := $(CFLAGS) -I$(GNUEFI_DIR)/include/efi -I. -DEFI_FUNCTION_WRAPPER -fno-merge-all-constants -fshort-wchar -fno-common
EFI_LDFLAGS := -shared -Bsymbolic -nostdlib -znocombreloc -T $(GNUEFI_DIR)/lib/elf_riscv64_efi.lds --defsym _entry=efi_main

EFI_SRCS := boot.c fdt.c
EFI_OBJS := $(EFI_SRCS:.c=.efi.o)

.PHONY: clean

boot.efi: boot.so
	$(OBJCOPY) -O efi-app-riscv64 -j .text -j .sdata -j .data -j .rodata -j .dynamic -j .dynsym -j .rel -j .rela -j .rela.rodata -j .reloc $< $@

clean:
	rm -f $(EFI_OBJS) boot.so boot.efi

%.efi.o: %.c boot.h fdt.h
	$(CC) $(EFI_CFLAGS) -c $< -o $@

boot.so: $(EFI_OBJS)
	$(LD) $(EFI_LDFLAGS) $(GNUEFI_DIR)/lib/crt0-efi-riscv64.o $(EFI_OBJS) -o $@ -L$(GNUEFI_DIR)/lib -lefi -lgnuefi
