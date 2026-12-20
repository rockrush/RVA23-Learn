/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Helpers provided by kernel.c and used by shell.c.
 */
#ifndef RVA23_EFIBOOT_KERNEL_H
#define RVA23_EFIBOOT_KERNEL_H

#include <stdint.h>
#include "../bootloader/boot.h"

uint64_t read_satp(void);
uint64_t read_sstatus(void);
uint64_t read_time(void);

uint64_t sbi_system_reset(uint64_t type);
int sbi_hart_get_status(uint64_t hartid, uint64_t *state);
const char *sbi_hart_state_name(uint64_t state);

const char *mem_type(uint32_t type);
uint64_t mem_map_count(const rva23_boot_info_t *bi);
void print_mem_entry(const rva23_boot_info_t *bi, uint64_t idx);

int str_eq(const char *a, const char *b);
int read_line(char *buf, int max);
int parse_u64(const char *s, uint64_t *out);
int read_csr_name(const char *name, uint64_t *out);

#endif /* RVA23_EFIBOOT_KERNEL_H */
