#!/usr/bin/env bash
# Boot the RVA23 + Sv57 EFI bootloader under QEMU with the compiled OVMF.
#
# Environment overrides:
#   SMP     number of harts (default 8)
#   MEM     guest RAM (default 4G)
#   GFX     1 = ramfb + graphical window (default), 0 = serial only
#   FB_DISPLAY  QEMU display backend (default gtk; use none for headless)
#   USB     1 = qemu-xhci + USB keyboard/mouse (default), 0 = none
#   EXTRA   extra QEMU arguments (shell word splitting is intentional)
set -euo pipefail
cd "$(dirname "$0")/.."

: "${SMP:=10}"
: "${MEM:=4G}"
: "${GFX:=1}"
: "${FB_DISPLAY:=gtk,zoom-to-fit=off,show-tabs=on}"
: "${EXTRA:=}"
: "${QEMU:=/opt/qemu}"

echo $QEMU

GFX_ARGS=()
if [ "$GFX" = "1" ]; then
	#GFX_ARGS=(-device ramfb -display "$FB_DISPLAY")
	GFX_ARGS=(-display "$FB_DISPLAY" -device '{
	"driver": "virtio-vga",
	"max_outputs": 2,
	"id": "vga",
	"outputs": [
		{"name": "Large", "xres": 1920, "yres": 1080},
		{"name": "Small", "xres": 1080, "yres": 1920}
	]
}')
fi

PCI_TEST=(-device pci-testdev \
	--device pcie-root-port,id=rp1,chassis=1,slot=1,hotplug=on \
	-drive file=disk.qcow2,if=none,id=nvmedrv,format=qcow2 \
	-device nvme,drive=nvmedrv,serial=nvme,bus=rp1
)

CODE=$QEMU/share/qemu/edk2-riscv64-code.fd
VARS=$QEMU/share/qemu/edk2-riscv64-vars.fd
for f in "$CODE" "$VARS" esp.img; do
	if [ ! -f "$f" ]; then
		echo "missing file: $f" >&2
		exit 1
	fi
done

echo "Firmware CODE : $CODE"
echo "Firmware VARS : $VARS (copy)"
echo "CPU           : rva23s64,sv57=on   SMP=$SMP   RAM=$MEM"
echo "Serial output : stdio (Ctrl+A X to quit)"
echo "USB           : qemu-xhci + usb-kbd + usb-mouse"
if [ "$GFX" = "1" ]; then
	echo "Graphics      : virtio-vga, display=$FB_DISPLAY (shell mirrored on screen)"
fi

# shellcheck disable=SC2086
cp -f $VARS /tmp/ovmf-vars.fd
if [ ! -f disk.qcow2 ]; then
	qemu-img create -f qcow2 disk.qcow2 4G
fi
exec $QEMU/bin/qemu-system-riscv64 -M virt,pflash0=pflash0,pflash1=pflash1,acpi=on \
	-m "$MEM" -smp "$SMP" -cpu rva23s64,sv57=on -serial mon:stdio -monitor vc \
	-blockdev node-name=pflash0,driver=file,read-only=on,filename="$CODE" \
	-blockdev node-name=pflash1,driver=file,filename="/tmp/ovmf-vars.fd" \
	-device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0 \
	-drive file=esp.img,format=raw,index=0,if=none,id=esp -device virtio-blk-device,drive=esp \
	"${GFX_ARGS[@]}" "${PCI_TEST[@]}" $EXTRA "$@"
