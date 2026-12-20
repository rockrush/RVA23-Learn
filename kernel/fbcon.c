/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * fbcon.c - multi-screen framebuffer text console for the RVA23 test kernel.
 *
 * Renders the same byte stream as UART0 onto every registered framebuffer
 * (e.g. each virtio-gpu output).  Uses the EDK2 8x19 ASCII font (font.h).
 */
#include "fbcon.h"
#include "font.h"

#define FG_COLOR   0x00D0D0D0U
#define BG_COLOR   0x00000000U

typedef struct {
	volatile uint8_t *base;
	uint64_t size;
	uint32_t width, height, pitch, bpp, format;
} fb_screen_t;

static fb_screen_t screens[8];
static uint32_t screen_count;

/* Terminal cursor/geometry comes from screen 0. */
static struct {
	uint32_t cols, rows;
	uint32_t col, row;
	int ready;
	int esc_state;		  /* 0=normal 1=after ESC 2=CSI params */
} fb;

static void (*flush_cb)(void);

static uint32_t fb_pixel_word(const fb_screen_t *s, uint32_t rgb)
{
	uint32_t r = (rgb >> 16) & 0xff;
	uint32_t g = (rgb >> 8) & 0xff;
	uint32_t b = rgb & 0xff;

	/* EFI_GRAPHICS_PIXEL_FORMAT: 0 = RGBA, 1 = BGRA (byte order in memory). */
	if (s->format == 0)
		return (b << 16) | (g << 8) | r;	/* little-endian: R,G,B,res */
	return (r << 16) | (g << 8) | b;		/* little-endian: B,G,R,res */
}

static void fb_set_pixel(uint32_t x, uint32_t y, uint32_t rgb)
{
	for (uint32_t i = 0; i < screen_count; i++) {
		const fb_screen_t *s = &screens[i];
		uint32_t w;

		if (x >= s->width || y >= s->height)
			continue;
		w = fb_pixel_word(s, rgb);
		if (s->bpp == 32) {
			volatile uint32_t *p = (volatile uint32_t *)
				(s->base + (uint64_t)y * s->pitch * 4 + (uint64_t)x * 4);
			*p = w;
		} else if (s->bpp == 24) {
			volatile uint8_t *p = s->base +
				(uint64_t)y * s->pitch * 3 + (uint64_t)x * 3;
			p[0] = (uint8_t)(w & 0xff);
			p[1] = (uint8_t)((w >> 8) & 0xff);
			p[2] = (uint8_t)((w >> 16) & 0xff);
		} else if (s->bpp == 16) {
			uint16_t c = (uint16_t)((((w >> 16) & 0xf8) << 8) |
									(((w >> 8) & 0xfc) << 3) |
									((w & 0xf8) >> 3));
			volatile uint16_t *p = (volatile uint16_t *)
				(s->base + (uint64_t)y * s->pitch * 2 + (uint64_t)x * 2);
			*p = c;
		}
	}
}

static void fb_fill_rect(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                         uint32_t rgb)
{
	for (uint32_t y = y0; y <= y1; y++)
		for (uint32_t x = x0; x <= x1; x++)
			fb_set_pixel(x, y, rgb);
}

/* Move every text row up by one on every screen, clear the new last row. */
static void fb_scroll(void)
{
	if (!fb.ready || !fb.rows)
		return;

	for (uint32_t i = 0; i < screen_count; i++) {
		fb_screen_t *s = &screens[i];
		uint32_t row_bytes = s->pitch * (s->bpp / 8);
		uint64_t needed = (uint64_t)s->height * row_bytes;

		if (needed > s->size || fb.rows * FONT_HEIGHT > s->height)
			continue;
		for (uint32_t y = 1; y < fb.rows; y++) {
			volatile uint8_t *dst = s->base +
				(uint64_t)(y - 1) * FONT_HEIGHT * row_bytes;
			volatile uint8_t *src = s->base +
				(uint64_t)y * FONT_HEIGHT * row_bytes;
			for (uint32_t k = 0; k < (uint32_t)(FONT_HEIGHT * row_bytes); k++)
				dst[k] = src[k];
		}
	}
	fb_fill_rect(0, (fb.rows - 1) * FONT_HEIGHT,
	             fb.cols * FONT_WIDTH - 1, fb.rows * FONT_HEIGHT - 1,
	             BG_COLOR);
}

static void fb_draw_glyph(char ch, uint32_t col, uint32_t row)
{
	uint8_t c = (uint8_t)ch;
	const unsigned char *glyph;

	if (c < FONT_FIRST || c > FONT_LAST)
		c = '?';
	glyph = &font_8x19[(c - FONT_FIRST) * FONT_HEIGHT];

	for (uint32_t y = 0; y < FONT_HEIGHT; y++) {
		for (uint32_t x = 0; x < FONT_WIDTH; x++) {
			uint32_t pixel = (glyph[y] & (1U << (7 - x))) ? FG_COLOR : BG_COLOR;
			fb_set_pixel(col * FONT_WIDTH + x, row * FONT_HEIGHT + y, pixel);
		}
	}
}

void fbcon_set_flush(void (*fn)(void))
{
	flush_cb = fn;
}

void fbcon_reset_screens(void)
{
	fb.ready = 0;
	screen_count = 0;
}

void fbcon_add_screen(uint64_t base, uint64_t size, uint32_t width,
                      uint32_t height, uint32_t pitch, uint32_t bpp,
                      uint32_t format)
{
	if (!base || !size || !width || !height || !pitch)
		return;
	if (bpp != 16 && bpp != 24 && bpp != 32)
		return;
	if (screen_count >= 8)
		return;
	for (uint32_t i = 0; i < screen_count; i++)
		if (screens[i].base == (volatile uint8_t *)(uintptr_t)base)
			return;                    /* duplicate output */

	screens[screen_count].base = (volatile uint8_t *)(uintptr_t)base;
	screens[screen_count].size = size;
	screens[screen_count].width = width;
	screens[screen_count].height = height;
	screens[screen_count].pitch = pitch;
	screens[screen_count].bpp = bpp;
	screens[screen_count].format = format;
	screen_count++;
}

void fbcon_commit(void)
{
	fb.ready = 0;
	fb.esc_state = 0;
	if (!screen_count)
		return;
	fb.cols = screens[0].width / FONT_WIDTH;
	fb.rows = screens[0].height / FONT_HEIGHT;
	if (!fb.cols || !fb.rows)
		return;
	fb.col = 0;
	fb.row = 0;
	fb.ready = 1;
	fbcon_clear();
}

void fbcon_set_screen(uint64_t base, uint64_t size, uint32_t width,
                      uint32_t height, uint32_t pitch, uint32_t bpp,
                      uint32_t format)
{
	fbcon_reset_screens();
	fbcon_add_screen(base, size, width, height, pitch, bpp, format);
	fbcon_commit();
}

void fbcon_clear(void)
{
	if (!fb.ready || !screen_count)
		return;
	fb_fill_rect(0, 0, screens[0].width - 1, screens[0].height - 1, BG_COLOR);
	fb.col = 0;
	fb.row = 0;
	fb.esc_state = 0;
	if (flush_cb)
		flush_cb();
}

void fbcon_init(const rva23_boot_info_t *bi)
{
	fbcon_reset_screens();
	if (!bi || !bi->fb_base || !bi->fb_size)
		return;
	fbcon_add_screen(bi->fb_base, bi->fb_size, bi->fb_width,
	                 bi->fb_height, bi->fb_pitch, bi->fb_bpp,
	                 bi->fb_format);
	fbcon_commit();
}

void fbcon_putc(char c)
{
	uint8_t ch = (uint8_t)c;

	if (!fb.ready)
		return;

	if (fb.esc_state == 1) {
		fb.esc_state = (ch == '[') ? 2 : 0;
		return;
	}
	if (fb.esc_state == 2) {
		if ((ch >= '0' && ch <= '9') || ch == ';' || ch == '?')
			return;                     /* still collecting parameters */
		if (ch == 'J' || ch == 'K')
			fbcon_clear();
		else if (ch == 'H' || ch == 'f') {
			fb.col = 0;
			fb.row = 0;
		}
		fb.esc_state = 0;
		return;
	}
	if (ch == 0x1b) {
		fb.esc_state = 1;
		return;
	}

	switch (ch) {
	case '\r':
		fb.col = 0;
		return;
	case '\n':
		fb.col = 0;
		fb.row++;
		if (flush_cb)
			flush_cb();
		break;
	case '\b':
		if (fb.col)
			fb.col--;
		return;
	case '\t':
		fb.col = (fb.col + 4) & ~(uint32_t)3;
		break;
	default:
		if (ch < 0x20 || ch >= 0x7f)
			return;
		fb_draw_glyph((char)ch, fb.col, fb.row);
		fb.col++;
		/* Make typed characters visible immediately (input echo). */
		if (flush_cb)
			flush_cb();
		break;
	}

	if (fb.col >= fb.cols) {
		fb.col = 0;
		fb.row++;
	}
	while (fb.row >= fb.rows) {
		fb_scroll();
		fb.row = fb.rows - 1;
	}
}
