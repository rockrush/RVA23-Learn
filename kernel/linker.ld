OUTPUT_ARCH(riscv)
ENTRY(_start)

/* QEMU virt DRAM starts at 0x80000000; 0x80200000 is the classic load point. */
SECTIONS
{
	. = 0x80200000;

	.text : {
		*(.text.init)
		*(.text*)
		*(.rodata*)
	}

	. = ALIGN(4096);
	.data : {
		*(.data*)
	}

	. = ALIGN(4096);
	.bss : {
		__bss_start = .;
		*(.bss*)
		*(COMMON)
		__bss_end = .;
	}

	_end = .;

	/DISCARD/ : {
		*(.eh_frame*)
		*(.comment)
		*(.note*)
	}
}
