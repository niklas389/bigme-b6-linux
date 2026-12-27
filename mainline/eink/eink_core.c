// SPDX-License-Identifier: GPL-2.0-only
/*
 * Portable e-ink engine core for the Bigme B6: see eink_core.h. Reference implementation in Python:
 * tools/awf_dump.py (parser), tools/b6trace_check.py (control template), tools/eink_frames.py (index, frames).
 */
#ifdef __KERNEL__
#include <linux/string.h>
#else
#include <string.h>
#endif
#include "eink_core.h"

const struct eink_timing eink_b6_timing = {
	.lsl = 18, .lbl = 12, .ldl = 362, .lel = 40, .gdck_sta = 84, .lgonl = 288,
	.fsl = 1, .fbl = 4, .fdl = 1072, .fel = 12,
};

#define MTK_MAGIC	0x58881688u
#define MTK_HDR		0x200

static u32 le32(const u8 *p)
{
	return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static u32 le16(const u8 *p)
{
	return p[0] | (u32)p[1] << 8;
}

int eink_wf_parse(struct eink_wf *wf, const u8 *data, u32 len)
{
	int i;

	memset(wf, 0, sizeof(*wf));
	if (len >= 8 && le32(data) == MTK_MAGIC) {
		u32 size = le32(data + 4);

		if (len < MTK_HDR || size > len - MTK_HDR)
			return EINK_EINVAL;
		data += MTK_HDR;
		len = size;
	}
	if (len < 0xa0 + 4 * EINK_NSLOTS)
		return EINK_EINVAL;
	if (data[0] != 4 && data[0] != 5)
		return EINK_EOPNOTSUPP;		/* obfuscated (OTA file): key not supported here */
	wf->p = data;
	wf->len = len;
	wf->version = data[0];
	for (i = 0; i < 32; i++) {
		if (i && !data[0x80 + i])
			break;
		wf->temps[i] = data[0x80 + i];
	}
	wf->ntemps = i;
	for (i = 0; i < EINK_NSLOTS; i++) {
		u32 b = le32(data + 0xa0 + 4 * i);

		if (b && (b > len || len - b < 32 * 4))
			return EINK_EINVAL;
		wf->block[i] = b;
	}
	return 0;
}

int eink_wf_table(const struct eink_wf *wf, int slot, int ti, const u8 **frames, int *nframes)
{
	u32 b, x, n;

	if (slot < 0 || slot >= EINK_NSLOTS || ti < 0 || ti >= 32)
		return EINK_EINVAL;
	b = wf->block[slot];
	if (!b)
		return EINK_ENOENT;
	x = le32(wf->p + b + 4 * ti);
	if (!x)
		return EINK_ENOENT;
	if (x > wf->len - b || wf->len - b - x < 4)
		return EINK_EINVAL;
	n = le16(wf->p + b + x);
	if (!n || (u32)(wf->len - b - x - 4) / EINK_TAB < n)
		return EINK_EINVAL;
	*frames = wf->p + b + x + 4;
	*nframes = (int)n;
	return 0;
}

int eink_wf_check(const struct eink_wf *wf)
{
	for (int slot = 0; slot < EINK_NSLOTS; slot++)
		for (int ti = 0; ti < 32 && wf->block[slot]; ti++) {
			const u8 *f;
			int n, r = eink_wf_table(wf, slot, ti, &f, &n);

			if (r == EINK_ENOENT)
				continue;
			if (r)
				return r;
			for (long i = 0; i < (long)n * EINK_TAB; i++)
				if (f[i] > 2)
					return EINK_EINVAL;
		}
	return 0;
}

int eink_wf_panel(const struct eink_wf *wf, const char *panel)
{
	u32 n = strlen(panel);

	if (!wf->p || wf->len < 0x80 || !n)
		return EINK_EINVAL;
	for (u32 i = 1; i + n <= 0x80 && wf->p[i]; i++)
		if (!memcmp(wf->p + i, panel, n))
			return 0;
	return EINK_EINVAL;
}

int eink_temp_range(const struct eink_wf *wf, int temp_c)
{
	int t = temp_c < 1 ? 1 : temp_c > 48 ? 48 : temp_c, i = 0;

	while (i + 1 < wf->ntemps && wf->temps[i + 1] < t)
		i++;
	return i > 13 ? 13 : i;
}

int eink_mode_slot(u32 mode)
{
	switch (mode & 0xff) {
	case 0x01:
		return EINK_INIT;
	case 0x02: case 0x05: case 0xb2: case 0xb5:
		return EINK_DU;
	case 0x08:
		return EINK_GC4;
	case 0x20:
		return EINK_GL16;
	case 0x40: case 0xb4:
		return EINK_GLR16;
	case 0x10: case 0x89: case 0xb3:	/* A2: the file's table, general index path (stock captures 2026-12-13) */
		return EINK_A2;
	case 0x11:				/* built auto-clean A2 4-bit table: not reverse-engineered */
		return EINK_EOPNOTSUPP;
	case 0x21: case 0xb1:			/* HD: built GLX16 table, not reverse-engineered yet */
	case 0x04: case 0xb0:
	default:				/* stock: "This mode is not support" -> GC16 */
		return EINK_GC16;
	}
}

static u8 ctrl_byte(const struct eink_timing *t, int y, int x)
{
	int ltl = t->lsl + t->lbl + t->ldl + t->lel;
	int v0 = t->fsl + t->fbl, v1 = v0 + t->fdl, half = t->lgonl >> 1;
	u8 b = 0;

	if (v0 < y && y < v1 && x < t->lsl)
		b |= 0x04;
	if (v0 <= y && y < v1 && t->lsl + t->lbl <= x && x < t->lsl + t->lbl + t->ldl)
		b |= 0x08;
	if (y < v1 && t->lsl + t->gdck_sta <= x && x < t->lsl + t->gdck_sta + t->lgonl)
		b |= 0x10;
	if (y == 1) {
		if (x >= t->gdck_sta + half)
			b |= 0x20;
	} else if (y >= 2) {
		if (y < t->fsl)
			b |= 0x20;
		else if (y == 2 && x < ltl - t->gdck_sta - half)
			b |= 0x20;
	}
	if (y == 0) {
		int edge = t->lsl + t->gdck_sta + t->lgonl;

		if (x < edge && !(y == v1 && x < t->gdck_sta))
			b |= 0x02 | 0x01;
	}
	return b;
}

void eink_template(const struct eink_timing *t, u8 *ctrl)
{
	int ltl = t->lsl + t->lbl + t->ldl + t->lel, ftl = t->fsl + t->fbl + t->fdl + t->fel;

	for (int y = 0; y < ftl; y++)
		for (int x = 0; x < ltl; x++)
			ctrl[y * ltl + x] = ctrl_byte(t, y, x);
}

struct eink_rect eink_align(struct eink_rect a)
{
	a.l &= ~7;
	a.r |= 7;
	if (a.r > EINK_LW - 1)
		a.r = EINK_LW - 1;
	return a;
}

int eink_rect_valid(const struct eink_rect *a)
{
	return a->l >= 0 && a->l <= a->r && a->r < EINK_LW && a->t >= 0 && a->t <= a->b && a->b < EINK_LH;
}

void eink_index(u16 *idx, u8 *last, const u8 *img, const struct eink_rect *area)
{
	struct eink_rect a = area ? eink_align(*area) : (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };

	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++) {
			int i = y * EINK_LW + x;

			idx[i] = (u16)((last[i] >> 3) << 5 | img[i] >> 3);
			last[i] = img[i] & 0xf0;
		}
}

void eink_frame(u8 *out, const u8 *ctrl, const u8 *tab, const u16 *idx, const struct eink_rect *area)
{
	const struct eink_timing *t = &eink_b6_timing;
	int x0 = t->lsl + t->lbl, y0 = t->fsl + t->fbl;
	struct eink_rect a = { 0, 0, EINK_LW - 1, EINK_LH - 1 };
	int full_width = 1;
	u8 row[EINK_READ_W];

	if (area) {
		a = eink_align(*area);
		full_width = a.l == 0 && a.r == EINK_LW - 1;
	}
	memset(out, 0, EINK_FRAME_SIZE);
	for (int y = 0; y < EINK_LH; y++) {
		u8 *o = out + ((size_t)(y0 + y) * EINK_FW + x0) * 3 + 1;

		for (int x = 0; x < EINK_READ_W; x++) {
			int yy = y, xx = x;

			row[x] = 0;
			if (xx >= EINK_LW) {		/* pad clocks: next row's first pixels, full width only */
				if (!full_width)
					continue;
				yy++;
				xx -= EINK_LW;
				if (yy >= EINK_LH)
					continue;
			}
			if (yy < a.t || yy > a.b || xx < a.l || xx > a.r)
				continue;
			row[x] = tab[idx[yy * EINK_LW + xx] & (EINK_TAB - 1)];
		}
		for (int c = 0; c < EINK_READ_W / 4; c++)
			o[c * 3] = (u8)((row[4 * c] & 3) << 6 | (row[4 * c + 1] & 3) << 4 |
					(row[4 * c + 2] & 3) << 2 | (row[4 * c + 3] & 3));
	}
	for (int i = 0; i < EINK_FW * EINK_FH; i++)
		out[i * 3 + 2] = ctrl[i];
}

void eink_frame_init(u8 *out, const u8 *ctrl)
{
	memset(out, 0, EINK_FRAME_SIZE);
	for (int i = 0; i < EINK_FW * EINK_FH; i++)
		out[i * 3 + 2] = ctrl[i];
}

void eink_frame_rows(u8 *out, const u8 *tab, const u16 *idx, const struct eink_rect *area, int r0, int r1)
{
	const struct eink_timing *t = &eink_b6_timing;
	int x0 = t->lsl + t->lbl, y0 = t->fsl + t->fbl;
	struct eink_rect a = { 0, 0, EINK_LW - 1, EINK_LH - 1 };
	int full_width = 1;

	if (area) {
		a = eink_align(*area);
		full_width = a.l == 0 && a.r == EINK_LW - 1;
	}
	if (r0 < 0)
		r0 = 0;
	if (r1 > EINK_LH)
		r1 = EINK_LH;
	for (int y = r0; y < r1; y++) {
		u8 *o = out + ((size_t)(y0 + y) * EINK_FW + x0) * 3 + 1;
		const u16 *row = idx + (size_t)y * EINK_LW;
		int in = y >= a.t && y <= a.b, c, c0, c1;

		if (!in) {
			/* row outside the area: only its pad clocks can carry the next row's first pixels */
			for (c = 0; c < EINK_READ_W / 4; c++)
				o[c * 3] = 0;
			if (full_width && y + 1 == a.t)
				for (c = EINK_LW / 4; c < EINK_READ_W / 4; c++) {
					const u16 *p = row + EINK_LW + (c * 4 - EINK_LW);

					o[c * 3] = (u8)((tab[p[0] & 1023] & 3) << 6 | (tab[p[1] & 1023] & 3) << 4 |
							(tab[p[2] & 1023] & 3) << 2 | (tab[p[3] & 1023] & 3));
				}
			continue;
		}
		/* clocks fully inside the aligned area (l and r + 1 are multiples of 8, so of 4) */
		c0 = a.l / 4;
		c1 = (a.r + 1) / 4;
		for (c = 0; c < c0; c++)
			o[c * 3] = 0;
		for (c = c0; c < c1; c++) {
			const u16 *p = row + c * 4;

			o[c * 3] = (u8)((tab[p[0] & 1023] & 3) << 6 | (tab[p[1] & 1023] & 3) << 4 |
					(tab[p[2] & 1023] & 3) << 2 | (tab[p[3] & 1023] & 3));
		}
		for (; c < EINK_LW / 4; c++)
			o[c * 3] = 0;
		/* pad clocks: next row's first 24 pixels, full-width updates only, if that row is in the area */
		for (c = EINK_LW / 4; c < EINK_READ_W / 4; c++) {
			const u16 *p = row + EINK_LW + (c * 4 - EINK_LW);

			o[c * 3] = full_width && y + 1 <= a.b ?
				(u8)((tab[p[0] & 1023] & 3) << 6 | (tab[p[1] & 1023] & 3) << 4 |
				     (tab[p[2] & 1023] & 3) << 2 | (tab[p[3] & 1023] & 3)) : 0;
		}
	}
}

struct eink_rows eink_area_rows(const struct eink_rect *area)
{
	struct eink_rect a = eink_align(*area);
	struct eink_rows r = { a.t > 0 ? a.t - 1 : 0, a.b < EINK_LH ? a.b : EINK_LH - 1 };

	return r;
}

struct eink_rows eink_rows_union(struct eink_rows a, struct eink_rows b)
{
	struct eink_rows r = { a.t < b.t ? a.t : b.t, a.b > b.b ? a.b : b.b };

	return r;
}

unsigned long eink_rows_off(struct eink_rows r)
{
	const struct eink_timing *t = &eink_b6_timing;

	return r.t > r.b ? 0 : (unsigned long)(t->fsl + t->fbl + r.t) * EINK_FW * 3;
}

unsigned long eink_rows_len(struct eink_rows r)
{
	return r.t > r.b ? 0 : (unsigned long)(r.b - r.t + 1) * EINK_FW * 3;
}

void eink_screen_to_layer(u8 *layer, const u8 *screen)
{
	for (int py = 0; py < EINK_LH; py++)
		for (int px = 0; px < EINK_LW; px++)
			layer[py * EINK_LW + px] = screen[px * EINK_LH + (EINK_LH - 1 - py)];
}

struct eink_rect eink_screen_rect_to_layer(struct eink_rect s)
{
	return (struct eink_rect){ .l = s.t, .t = EINK_LH - 1 - s.r, .r = s.b, .b = EINK_LH - 1 - s.l };
}

unsigned long long eink_fnv64_add(unsigned long long h, const u8 *p, unsigned long n)
{
	for (unsigned long i = 0; i < n; i++)
		h = (h ^ p[i]) * 0x100000001b3ULL;
	return h;
}

unsigned long long eink_fnv64(const u8 *p, unsigned long n)
{
	return eink_fnv64_add(EINK_FNV_INIT, p, n);
}
