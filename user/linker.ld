/* Linker script for freestanding guest ELF64 programs. */
SECTIONS
{
	. = 0x83000000;
	.text : {
		*(.text .text.startup .text*)
	}
	.rodata : {
		*(.rodata .rodata*)
	}
	.data : {
		*(.data .data*)
	}
	.bss : {
		*(.bss .bss* COMMON)
	}
	/DISCARD/ : {
		*(.note .note.* .comment .riscv.attributes .gnu.attributes)
	}
}
