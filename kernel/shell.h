/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_SHELL_H
#define RVA23_EFIBOOT_SHELL_H

#include <stdint.h>
#include "../bootloader/boot.h"

/* Interactive shell; never returns. */
void shell_loop(const rva23_boot_info_t *bi);

#endif /* RVA23_EFIBOOT_SHELL_H */
