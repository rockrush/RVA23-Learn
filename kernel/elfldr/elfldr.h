/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFILDR_H
#define RVA23_EFILDR_H

/* Load and execute an ELF64 file from the currently mounted filesystem.
 * Returns the program's exit status, or a negative value on error. */
int elf_exec(const char *path);

#endif /* RVA23_EFILDR_H */
