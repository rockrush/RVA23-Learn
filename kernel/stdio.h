/* SPDX-License-Identifier: BSD-2-Clause */
#ifndef RVA23_EFIBOOT_STDIO_H
#define RVA23_EFIBOOT_STDIO_H

/* Output sink provided by kernel.c (UART0, mirrored to the framebuffer). */
void uart_putc(char c);

/* Minimal printf built on uart_putc.
 *
 * Supported: %% %c %s %d %i %u %x %X %p, decimal width, 0/- flags and
 * optional l/ll length modifiers.
 *
 * Field alignment convention for this project:
 *   %5s   -> left-aligned  in a 5-column field ("abc  ")
 *   %05s  -> right-aligned in a 5-column field, space-filled ("  abc")
 *   %05d  -> right-aligned, space-filled ("   42")
 *   %05x  -> right-aligned, zero-filled  ("0002a")
 *   %05p  -> right-aligned, zero-filled
 * With the '0' flag but no width (e.g. %0lX / %0p), numeric conversions pad
 * to the natural type width: 16 digits for long/pointer, 8 otherwise.
 * So '0' means right-align for strings/chars/decimal integers, and means
 * zero-fill for hexadecimal and pointers.  Numbers are right-aligned by
 * default, strings/chars left-aligned by default; '-' left-aligns.
 */
void printf(const char *fmt, ...);

#endif /* RVA23_EFIBOOT_STDIO_H */
