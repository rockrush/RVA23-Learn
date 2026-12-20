/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * smp.c - start secondary harts with SBI HSM and run a tiny task scheduler.
 *
 * SBI starts each hart in S-mode with satp=0, a0=hartid and a1=opaque (we
 * pass the boot-info physical address).  The assembly entry in entry.S sets
 * up a per-hart stack, installs the Sv57 satp handed over by the bootloader,
 * and calls ap_main().  APs then spin in a task queue; the BSP (running the
 * shell) can dispatch work with smp_queue_task().
 */
#include <stdint.h>
#include "smp.h"
#include "stdio.h"

#define SBI_EID_HSM  0x48534DU   /* "HSM" */
#define SBI_FID_HART_START 0
#define SBI_FID_HART_GET_STATUS 2

#define MAX_TASKS 16

static struct {
	smp_task_fn fn;
	uint64_t arg;
} task_queue[MAX_TASKS];

static volatile uint32_t task_head, task_tail, tasks_pending;
static volatile uint32_t queue_lock;
static volatile uint32_t print_lock;
static volatile uint32_t ap_ready[64];

uint8_t ap_stacks[64][4096] __attribute__((aligned(64)));

/* amoswap.w based spinlock (Zalrsc, part of RVA23). */
static void spin_lock(volatile uint32_t *lock)
{
	uint32_t old;
	for (;;) {
		__asm__ volatile ("amoswap.w %0, %1, (%2)"
				  : "=r" (old)
				  : "r" (1u), "r" (lock)
				  : "memory");
		if (old == 0)
			return;
		while (*lock)
			__asm__ volatile ("nop");
	}
}

static void spin_unlock(volatile uint32_t *lock)
{
	__asm__ volatile ("fence rw, w" ::: "memory");
	*lock = 0;
}

void smp_print_lock(void)
{
	spin_lock(&print_lock);
}

void smp_print_unlock(void)
{
	spin_unlock(&print_lock);
}

static int sbi_hart_get_status(uint64_t hartid, uint64_t *state)
{
	register uint64_t a0 __asm__("a0") = hartid;
	register uint64_t a1 __asm__("a1") = 0;
	register uint64_t a6 __asm__("a6") = SBI_FID_HART_GET_STATUS;
	register uint64_t a7 __asm__("a7") = SBI_EID_HSM;
	__asm__ volatile ("ecall"
			  : "+r" (a0), "+r" (a1), "+r" (a6), "+r" (a7)
			  : : "memory");
	if (a0)
		return (int)a0;
	*state = a1;
	return 0;
}

static int sbi_hart_start(uint64_t hartid, uint64_t start_addr, uint64_t opaque)
{
	register uint64_t a0 __asm__("a0") = hartid;
	register uint64_t a1 __asm__("a1") = start_addr;
	register uint64_t a2 __asm__("a2") = opaque;
	register uint64_t a6 __asm__("a6") = SBI_FID_HART_START;
	register uint64_t a7 __asm__("a7") = SBI_EID_HSM;
	__asm__ volatile ("ecall"
			  : "+r" (a0), "+r" (a1), "+r" (a2), "+r" (a6), "+r" (a7)
			  : : "memory");
	return (int)a0;
}

int smp_queue_task(smp_task_fn fn, uint64_t arg)
{
	if (!fn)
		return -1;
	spin_lock(&queue_lock);
	if ((task_tail + 1) % MAX_TASKS == task_head) {
		spin_unlock(&queue_lock);
		return -1;
	}
	task_queue[task_tail].fn = fn;
	task_queue[task_tail].arg = arg;
	task_tail = (task_tail + 1) % MAX_TASKS;
	tasks_pending++;
	spin_unlock(&queue_lock);
	return 0;
}

/* One scheduling pass.  Returns 1 if a task was executed. */
static int run_one_task(uint64_t hartid)
{
	smp_task_fn fn = 0;
	uint64_t arg = 0;
	int ran = 0;

	spin_lock(&queue_lock);
	if (task_head != task_tail) {
		fn = task_queue[task_head].fn;
		arg = task_queue[task_head].arg;
		task_head = (task_head + 1) % MAX_TASKS;
		ran = 1;
	}
	spin_unlock(&queue_lock);

	if (ran) {
		fn(arg, hartid);
		spin_lock(&queue_lock);
		tasks_pending--;
		spin_unlock(&queue_lock);
	}
	return ran;
}

int smp_wait_tasks(void)
{
	for (uint32_t i = 0; i < 4000000 && tasks_pending; i++) {
		for (volatile uint32_t j = 0; j < 100; j++)
			__asm__ volatile ("nop");
	}
	return tasks_pending ? -1 : 0;
}

void ap_main(uint64_t hartid, uint64_t boot_info_pa)
{
	(void)boot_info_pa;
	if (hartid < 64)
		ap_ready[hartid] = 1;

	/* Wait for work; tasks are picked up by whichever hart gets there first. */
	for (;;) {
		if (!run_one_task(hartid)) {
			/* IPI/wakeup is not configured for this test kernel; use a
			 * short busy wait so a freshly queued task is seen soon. */
			for (volatile uint32_t i = 0; i < 2000; i++)
				__asm__ volatile ("nop");
		}
	}
}

void smp_start_all(const rva23_boot_info_t *bi)
{
	uint64_t self = bi ? bi->hart_id : 0;
	uint64_t state = 1;
	uint32_t started = 0, ready = 0;

	for (uint64_t hart = 0; hart < 64; hart++) {
		if (hart == self)
			continue;
		if (sbi_hart_get_status(hart, &state) != 0 || state != 1)
			continue;                       /* absent or already running */

		/* SBI HART_START: S-mode entry, MMU off, a0=hartid, a1=opaque. */
		int err = sbi_hart_start(hart, (uint64_t)(uintptr_t)_ap_start,
		                         (uint64_t)(uintptr_t)bi);
		if (err == 0)
			started++;
	}

	/* Wait for all started APs to check in. */
	for (uint32_t i = 0; i < 2000000 && ready < started; i++) {
		ready = 0;
		for (uint64_t hart = 0; hart < 64; hart++)
			if (ap_ready[hart])
				ready++;
	}

	printf("  %12s: %d started, %d ready\n", "APs", started, ready);
}
