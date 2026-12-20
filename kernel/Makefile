# RVA23 + Sv57 EFI bootloader (gnu-efi/riscv64) and test payload.
CC      := riscv64-linux-gnu-gcc
LD      := riscv64-linux-gnu-ld

CFLAGS := -ffreestanding -fno-builtin -fno-stack-protector -fno-pic -fno-pie -mcmodel=medany -fno-strict-aliasing -Wall -Wextra -O2 -I.. -fno-common

.PHONY: clean
DRIVER_OBJS := drivers/gpu/virtio_gpu.o drivers/block/block.o drivers/block/virtio_blk.o drivers/block/nvme.o drivers/block/gpt.o drivers/usbkbd.o drivers/pci/pcie.o
FS_OBJS := fs/fs.o fs/ext4.o fs/fat32.o fs/mkfs.o
ELF_OBJS := elfldr/elfldr.o

kernel.elf: entry.o kernel.o fdt.o fbcon.o stdio.o smp.o mm.o slub.o shell.o $(DRIVER_OBJS) $(FS_OBJS) $(ELF_OBJS)
	$(LD) -T linker.ld -nostdlib -static -z max-page-size=4096 $^ -o $@

entry.o: entry.S
	$(CC) -c $^ -o $@

fdt.o: ../bootloader/fdt.c
	$(CC) $(CFLAGS) -c $^ -o $@

drivers/gpu/virtio_gpu.o: drivers/gpu/virtio_gpu.c drivers/gpu/virtio_gpu.h
	$(CC) $(CFLAGS) -c $< -o $@

drivers/usbkbd.o: drivers/usbkbd.c drivers/usbkbd.h
	$(CC) $(CFLAGS) -c $< -o $@

drivers/pci/pcie.o: drivers/pci/pcie.c drivers/pci/pcie.h ../bootloader/boot.h
	$(CC) $(CFLAGS) -c $< -o $@

drivers/block/block.o: drivers/block/block.c drivers/block/block.h
	$(CC) $(CFLAGS) -c $< -o $@

drivers/block/virtio_blk.o: drivers/block/virtio_blk.c drivers/block/virtio_blk.h drivers/block/block.h
	$(CC) $(CFLAGS) -c $< -o $@

drivers/block/nvme.o: drivers/block/nvme.c drivers/block/nvme.h drivers/block/block.h drivers/pci/pcie.h
	$(CC) $(CFLAGS) -c $< -o $@

drivers/block/gpt.o: drivers/block/gpt.c drivers/block/gpt.h drivers/block/block.h
	$(CC) $(CFLAGS) -c $< -o $@

fs/fs.o: fs/fs.c fs/fs.h fs/ext4.h
	$(CC) $(CFLAGS) -c $< -o $@

fs/ext4.o: fs/ext4.c fs/ext4.h fs/fs.h
	$(CC) $(CFLAGS) -c $< -o $@

fs/fat32.o: fs/fat32.c fs/fat32.h fs/fs.h
	$(CC) $(CFLAGS) -c $< -o $@

fs/mkfs.o: fs/mkfs.c fs/ext4.h fs/fs.h
	$(CC) $(CFLAGS) -c $< -o $@

elfldr/elfldr.o: elfldr/elfldr.c elfldr/elfldr.h elfldr/elf64.h elfldr/elf_api.h stdio.h
	$(CC) $(CFLAGS) -c $< -o $@

mm.o: mm.c mm.h kernel.h
	$(CC) $(CFLAGS) -c $< -o $@

slub.o: slub.c slub.h mm.h
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f *.o drivers/*.o drivers/gpu/*.o drivers/block/*.o fs/*.o elfldr/*.o kernel.elf
