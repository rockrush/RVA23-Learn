/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Minimal Flattened Device Tree reader.
 *
 * Only the few properties needed to identify an RVA23 hart are extracted:
 *   - number of cpu nodes
 *   - riscv,isa / riscv,isa-extensions
 *   - mmu-type
 *   - model / compatible
 *
 * The FDT is big-endian; all parsing is bounds-checked against totalsize.
 */
#include "fdt.h"
#include "boot.h"

#define FDT_MAGIC			  0xd00dfeedU
#define FDT_BEGIN_NODE		 1U
#define FDT_END_NODE		   2U
#define FDT_PROP			   3U
#define FDT_NOP				4U
#define FDT_END				9U

static uint32_t be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
		   ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static int ascii_ncmp(const char *a, const char *b, uint32_t n)
{
	while (n--) {
		if (*a != *b)
			return 1;
		if (*a == '\0')
			return 0;
		a++;
		b++;
	}
	return 0;
}

static int ascii_cmp(const char *a, const char *b)
{
	while (*a && (*a == *b)) { a++; b++; }
	return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

/* Substring search inside a (possibly non-NUL-terminated) byte range. */
static int has_substr(const char *s, uint32_t len, const char *needle)
{
	uint32_t nl = 0;
	while (needle[nl]) nl++;
	if (nl == 0 || nl > len)
		return 0;
	for (uint32_t i = 0; i + nl <= len; i++) {
		uint32_t j = 0;
		while (j < nl && s[i + j] == needle[j]) j++;
		if (j == nl)
			return 1;
	}
	return 0;
}

static uint64_t decode_isa(const char *isa, uint32_t len,
						   const char *ext, uint32_t ext_len)
{
	uint64_t f = 0;

	/* Single-letter base extensions in riscv,isa (e.g. rv64imafdcv). */
	if (has_substr(isa, len, "m")) f |= RVA23_ISA_M;
	if (has_substr(isa, len, "a")) f |= RVA23_ISA_A;
	if (has_substr(isa, len, "f")) f |= RVA23_ISA_F;
	if (has_substr(isa, len, "d")) f |= RVA23_ISA_D;
	if (has_substr(isa, len, "c")) f |= RVA23_ISA_C;
	if (has_substr(isa, len, "v")) f |= RVA23_ISA_V;
	if (has_substr(isa, len, "_zba") || has_substr(isa, len, "zba")) f |= RVA23_ISA_ZBA;
	if (has_substr(isa, len, "_zbb") || has_substr(isa, len, "zbb")) f |= RVA23_ISA_ZBB;
	if (has_substr(isa, len, "_zbs") || has_substr(isa, len, "zbs")) f |= RVA23_ISA_ZBS;
	if (has_substr(isa, len, "zicsr"))	 f |= RVA23_ISA_ZICSR;
	if (has_substr(isa, len, "zifencei"))  f |= RVA23_ISA_ZIFENCE;
	if (has_substr(isa, len, "sv57"))	  f |= RVA23_ISA_SV57;

	/* Multi-letter extensions in riscv,isa-extensions string list. */
	if (ext && ext_len) {
		if (has_substr(ext, ext_len, "zba")) f |= RVA23_ISA_ZBA;
		if (has_substr(ext, ext_len, "zbb")) f |= RVA23_ISA_ZBB;
		if (has_substr(ext, ext_len, "zbs")) f |= RVA23_ISA_ZBS;
		if (has_substr(ext, ext_len, "zicbom")) f |= RVA23_ISA_ZICSR;
		if (has_substr(ext, ext_len, "zicsr")) f |= RVA23_ISA_ZICSR;
		if (has_substr(ext, ext_len, "zifencei")) f |= RVA23_ISA_ZIFENCE;
		if (has_substr(ext, ext_len, "sv57")) f |= RVA23_ISA_SV57;
	}
	return f;
}

/* Decimal value after "cpu@" in a node name (fallback when "reg" is absent). */
static uint64_t hart_id_from_name(const char *name)
{
	uint64_t v = 0;
	const char *at = name;

	while (*at && *at != '@') at++;
	if (*at != '@')
		return 0;
	at++;
	while (*at >= '0' && *at <= '9')
		v = v * 10 + (uint64_t)(*at++ - '0');
	return v;
}

int rva23_fdt_parse(const void *fdt, rva23_fdt_info_t *out)
{
	const uint8_t *base = (const uint8_t *)fdt;
	const uint8_t *p, *end;
	uint32_t totalsize, struct_off, strings_off;
	const char *isa = 0, *ext = 0, *mmu = 0, *model = 0, *compat = 0;
	uint32_t isa_len = 0, ext_len = 0;
	uint32_t depth = 0, cpu_depth = 0, in_cpu = 0;
	rva23_hart_info_t cur;

	if (!fdt || !out)
		return -1;
	if (be32(base + 0) != FDT_MAGIC)
		return -1;

	totalsize   = be32(base + 4);
	struct_off  = be32(base + 8);
	strings_off = be32(base + 12);

	if (totalsize < 40 || struct_off >= totalsize || strings_off >= totalsize)
		return -1;

	out->cpu_count = 0;
	out->isa = out->mmu = out->model = out->compat = 0;
	out->decoded_flags = 0;
	out->hart_count = 0;

	p = base + struct_off;
	end = base + totalsize;

	while (p + 4 <= end) {
		uint32_t token = be32(p);
		p += 4;

		if (token == FDT_BEGIN_NODE) {
			const char *name = (const char *)p;
			uint32_t n = 0;
			while (p + n < end && name[n] != '\0') n++;
			if (p + n >= end)
				return -1;

			depth++;
			if (ascii_ncmp(name, "cpu@", 4) == 0) {
				out->cpu_count++;
				in_cpu = 1;
				cpu_depth = depth;
				for (uint32_t i = 0; i < sizeof(cur); i++)
					((uint8_t *)&cur)[i] = 0;
				cur.hart_id = hart_id_from_name(name);
			}
			p += n + 1;
			p = (const uint8_t *)(((uintptr_t)p + 3UL) & ~(uintptr_t)3UL);
		} else if (token == FDT_END_NODE) {
			if (in_cpu && depth == cpu_depth) {
				if (out->hart_count < RVA23_FDT_MAX_HARTS) {
					out->harts[out->hart_count++] = cur;
					if (out->hart_count == 1) {
						out->isa = cur.isa;
						out->mmu = cur.mmu;
					}
				}
				in_cpu = 0;
			}
			if (depth)
				depth--;
		} else if (token == FDT_PROP) {
			uint32_t len, nameoff;
			const char *name;
			if (p + 8 > end)
				return -1;
			len = be32(p);
			nameoff = be32(p + 4);
			p += 8;
			if ((uintptr_t)(base + strings_off + nameoff) >= (uintptr_t)end ||
				p + len > end)
				return -1;
			name = (const char *)(base + strings_off + nameoff);

			if (ascii_cmp(name, "riscv,isa") == 0 && len > 1) {
				isa = (const char *)p;
				isa_len = len - 1;
				if (in_cpu && depth == cpu_depth) {
					cur.isa = (const char *)p;
					cur.isa_flags = decode_isa((const char *)p, len - 1, 0, 0);
				}
			} else if (ascii_cmp(name, "riscv,isa-extensions") == 0 && len > 1) {
				ext = (const char *)p;
				ext_len = len - 1;
				if (in_cpu && depth == cpu_depth)
					cur.isa_flags |= decode_isa(0, 0, (const char *)p, len - 1);
			} else if (ascii_cmp(name, "mmu-type") == 0 && len > 1) {
				mmu = (const char *)p;
				if (in_cpu && depth == cpu_depth)
					cur.mmu = (const char *)p;
			} else if (ascii_cmp(name, "reg") == 0 && len >= 4 &&
					   in_cpu && depth == cpu_depth) {
				cur.hart_id = be32(p);
			} else if (ascii_cmp(name, "status") == 0 && len > 1 &&
					   in_cpu && depth == cpu_depth) {
				cur.status = (const char *)p;
			} else if (ascii_cmp(name, "model") == 0 && len > 1) {
				model = (const char *)p;
			} else if (ascii_cmp(name, "compatible") == 0 && len > 1) {
				compat = (const char *)p;
			}

			p += len;
			p = (const uint8_t *)(((uintptr_t)p + 3UL) & ~(uintptr_t)3UL);
		} else if (token == FDT_NOP) {
			/* no payload */
		} else if (token == FDT_END) {
			break;
		} else {
			return -1;
		}
	}

	out->isa = isa;
	out->mmu = mmu;
	out->model = model;
	out->compat = compat;
	out->decoded_flags = decode_isa(isa, isa_len, ext, ext_len);
	return 0;
}

uint64_t rva23_fdt_isa_flags(const rva23_fdt_info_t *info)
{
	return info ? info->decoded_flags : 0;
}
