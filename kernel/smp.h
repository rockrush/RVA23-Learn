/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_SMP_H
#define RVA23_EFIBOOT_SMP_H

#include <stdint.h>
#include "../bootloader/boot.h"

/* Start every other hart via SBI HSM and wait until all have checked in.
 * Started harts enter a task-scheduling loop. */
void smp_start_all(const rva23_boot_info_t *bi);

/* Task callback: arg is the opaque value passed to smp_queue_task(), hartid
 * is the hart that actually picked up and ran the task. */
typedef void (*smp_task_fn)(uint64_t arg, uint64_t hartid);

/* Enqueue a task for the harts.  Returns 0 on success, -1 if the queue is
 * full.  Tasks are executed one at a time by whichever hart picks them up. */
int smp_queue_task(smp_task_fn fn, uint64_t arg);

/* Wait until every queued task has been executed.  Returns 0 on success,
 * -1 if the timeout expires (e.g. no AP is running). */
int smp_wait_tasks(void);

/* Called by the AP assembly entry in entry.S. */
void ap_main(uint64_t hartid, uint64_t boot_info_pa);
extern void _ap_start(void);

/* Serialise console output between harts. */
void smp_print_lock(void);
void smp_print_unlock(void);

/* Per-hart stacks (64 KiB each in total is unnecessary; 4 KiB per hart). */
extern uint8_t ap_stacks[64][4096];

#endif /* RVA23_EFIBOOT_SMP_H */
