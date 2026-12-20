# RVA23 + Sv57 EFI bootloader (gnu-efi/riscv64) and test payload.
CC      := riscv64-linux-gnu-gcc
LD      := riscv64-linux-gnu-ld
OBJCOPY := riscv64-linux-gnu-objcopy

# NOTE: do not force -march/-mabi for the EFI app: the prebuilt gnu-efi
# crt0/libs use the toolchain default (soft-float) and must match.
CFLAGS := -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -mcmodel=medany -fno-strict-aliasing -Wall -Wextra -O2
USER_ELF := user/hello

.PHONY: esp run clean kernel/kernel.elf bootloader/boot.efi

esp: bootloader/boot.efi kernel/kernel.elf $(USER_ELF)
	scripts/make-esp.sh

$(USER_ELF): user/hello.c user/linker.ld kernel/elfldr/elf_api.h
	$(CC) $(CFLAGS) -nostdlib -static -Wl,--build-id=none -Wl,-e,main -Wl,-T,user/linker.ld -Wl,-z,max-page-size=4096 $< -o $@

run: esp
	QEMU=/opt/qemu scripts/run-qemu.sh

clean:
	rm -f esp.img disk.qcow2 /tmp/vars.fd $(USER_ELF)
	make -C kernel clean
	make -C bootloader clean

bootloader/boot.efi:
	make -C bootloader

kernel/kernel.elf:
	make -C kernel
