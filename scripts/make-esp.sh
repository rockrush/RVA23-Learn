#!/usr/bin/env bash
set -euo pipefail
export PATH="$PATH:/usr/sbin:/sbin"
cd "$(dirname "$0")/.."

IMG=esp.img
rm -f $IMG
truncate -s 64M $IMG

mkfs.fat -F32 -n "RVA23ESP" "$IMG" >/dev/null
mmd -i "$IMG" ::EFI
mmd -i "$IMG" ::EFI/BOOT
mcopy -i "$IMG" -o bootloader/boot.efi ::EFI/BOOT/BOOTRISCV64.EFI
mcopy -i "$IMG" -o kernel/kernel.elf ::kernel.elf
if [ -f user/hello ]; then
	mcopy -i "$IMG" -o user/hello ::hello
fi

# UEFI Shell auto-runs startup.nsh, which launches the bootloader from FS0:.
#printf 'FS0:\r\n\\EFI\\BOOT\\BOOTRISCV64.EFI\r\n' > startup.nsh
#mcopy -i "$IMG" -o startup.nsh ::startup.nsh
#rm -f startup.nsh

echo "ESP created: $IMG"
