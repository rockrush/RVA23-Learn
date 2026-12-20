/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * stdio.c - tiny printf built on uart_putc().
 *
 * No libc is linked; all output goes through the single character sink,
 * which kernel.c implements as UART0 plus framebuffer mirroring.
 *
 * '0' flag: hex (%x/%X) and %p are zero-filled; strings, chars and decimal
 * integers (%d/%i/%u) are right-aligned but padded with spaces.
 * Numbers are right-aligned by default ('-' left-aligns); strings/chars are
 * left-aligned by default ('0' right-aligns them).
 */
#include <stdint.h>
#include <stdarg.h>
#include "stdio.h"

static void print_padded(const char *s, uint32_t len, int width, char pad, int right)
{
	int n = width - (int)len;

	if (right) {
		while (n-- > 0)
			uart_putc(pad);
		while (*s)
			uart_putc(*s++);
	} else {
		while (*s)
			uart_putc(*s++);
		while (n-- > 0)
			uart_putc(pad);
	}
}

static void print_number(uint64_t v, uint32_t base, int upper, int negative, int width, char pad, int right)
{
	char buf[32];
	int i = (int)sizeof(buf) - 1;
	const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

	buf[i] = '\0';
	if (v == 0)
		buf[--i] = '0';
	while (v) {
		buf[--i] = digits[v % base];
		v /= base;
	}
	if (negative)
		buf[--i] = '-';
	print_padded(&buf[i], (uint32_t)(((int)sizeof(buf) - 1) - i), width, pad, right);
}

void printf(const char *fmt, ...)
{
	va_list ap;
	const char *p = fmt;

	va_start(ap, fmt);
	while (*p) {
		char c = *p++;

		if (c != '%') {
			uart_putc(c);
			continue;
		}

		int left = 0, zero = 0, width = 0, long_mod = 0;
		for (;;) {
			if (*p == '-') { left = 1; p++; }
			else if (*p == '0') { zero = 1; p++; }
			else break;
		}
		while (*p >= '0' && *p <= '9') {
			width = width * 10 + (*p++ - '0');
			if (width > 256)
				width = 256;
		}
		if (*p == 'l') {
			long_mod = 1;
			p++;
			if (*p == 'l')
				p++;
		}

		c = *p++;
		if (c == '\0')
			break;

		/* "%0lX" / "%0p" with no explicit width: zero-pad to the natural
		 * width of the value (64-bit for long/pointer, 32-bit otherwise). */
		if (zero && width == 0) {
			switch (c) {
			case 'd': case 'i': case 'u': case 'x': case 'X':
				width = long_mod ? 16 : 8;
				break;
			case 'p':
				width = 16;
				break;
			default:
				break;
			}
		}

		switch (c) {
		case '%':
			uart_putc('%');
			break;
		case 'c': {
			char s[2] = { (char)va_arg(ap, int), '\0' };
			/* '0' only selects right alignment; pad is always a space. */
			/* strings/chars: '0' -> right-align, otherwise left */
			print_padded(s, 1, width, ' ', zero ? 1 : 0);
			break;
		}
		case 's': {
			const char *s = va_arg(ap, const char *);
			uint32_t len = 0;
			if (!s)
				s = "(null)";
			while (s[len] && len < 512)
				len++;
			print_padded(s, len, width, ' ', zero ? 1 : 0);
			break;
		}
		case 'd':
		case 'i': {
			int64_t v = long_mod ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
			int neg = v < 0;
			uint64_t u = neg ? (uint64_t)(-(v + 1)) + 1 : (uint64_t)v;
			print_number(u, 10, 0, neg, width, ' ', left ? 0 : 1);
			break;
		}
		case 'u': {
			uint64_t u = long_mod ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
			print_number(u, 10, 0, 0, width, ' ', left ? 0 : 1);
			break;
		}
		case 'x': {
			uint64_t u = long_mod ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
			print_number(u, 16, 0, 0, width, zero ? '0' : ' ', left ? 0 : 1);
			break;
		}
		case 'p':
			print_number((uint64_t)va_arg(ap, uint64_t), 16, 0, 0, width, zero ? '0' : ' ', left ? 0 : 1);
			break;
		case 'X': {
			uint64_t u = long_mod ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned int);
			print_number(u, 16, 1, 0, width, zero ? '0' : ' ', left ? 0 : 1);
			break;
		}
		default:
			uart_putc('%');
			uart_putc(c);
			break;
		}
	}
	va_end(ap);
}
