/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * BSP entry:
 *   a0 = physical address of rva23_boot_info_t
 *   a1 = physical address of BSP stack top
 *
 * AP entry (_ap_start), invoked by SBI HART_START in S-mode with MMU off:
 *   a0 = hartid
 *   a1 = opaque = physical address of rva23_boot_info_t
 */
	.section .text.init
	.global _start

_start:
	mv	  sp, a1
	mv	  s0, a0
	call	kernel_main

1:
	wfi
	j	   1b

	.size _start, .-_start

/* ---------------- AP entry ---------------------------------------------- */
	.global _ap_start
_ap_start:
	mv	  s0, a0			/* hartid */
	mv	  s1, a1			/* boot info physical address */
	andi  s0, s0, 63		/* ap_stacks has 64 entries */

	/* sp = ap_stacks[hartid] + 4096 */
	la	  t0, ap_stacks
	slli  t1, s0, 12
	add	  sp, t0, t1
	li	  t3, 4096
	add	  sp, sp, t3

	/* Install the same Sv57 page table used by the BSP (identity mapped). */
	ld	  t2, 16(s1)		/* rva23_boot_info_t.satp */
	csrw  satp, t2
	sfence.vma x0, x0
	fence.i

	mv	  a0, s0
	mv	  a1, s1
	call  ap_main

2:
	wfi
	j	   2b

	.size _ap_start, .-_ap_start
