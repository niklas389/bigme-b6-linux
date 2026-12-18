// SPDX-License-Identifier: GPL-2.0-only
/*
 * Stock (Bigme) mode pipeline (eink_stock.h). Transcribed from the decompiled stock driver; every per-pixel path and
 * dither is checked against kmod/b6idxsnap snapshots through tools/eink_stock.py (tools/tests/test_eink_stock_c.py
 * compares this file with the Python models).
 */
#include "eink_stock.h"

#ifdef __KERNEL__
#include <linux/string.h>
#else
#include <string.h>
#endif

static inline s16 s16w(int v)
{
	return (s16)(u16)v;
}

static inline int has_clean_neighbour(int l, int r, int u, int d)
{
	return l == 0xf2 || r == 0xf2 || u == 0xf2 || d == 0xf2 || l == 0x2f || r == 0x2f || u == 0x2f || d == 0x2f;
}

void eink_xrapid4(const u8 *new, u8 *last, const u8 *prev, u8 *code, u8 *st, s16 *ring, int w, int h,
		  int x0, int y0, int x1, int y1, int af, int pause, int thr, const struct eink_xrapid_q *q)
{
	eink_xrapid4w(new, last, prev, code, st, ring, w, h, x0, y0, x1, y1, af, pause, thr, q, NULL);
}

void eink_xrapid4w(const u8 *new, u8 *last, const u8 *prev, u8 *code, u8 *st, s16 *ring, int w, int h,
		   int x0, int y0, int x1, int y1, int af, int pause, int thr, const struct eink_xrapid_q *q,
		   const u8 *wl)
{
	int L = w + 16, ys, y, x;

	if (x0 < 3)
		x0 = 2;
	if (w <= x1 + 3)
		x1 = w - 3;
	if (y0 == 0)
		y0 = 1;
	ys = y0 > 3 ? y0 - 3 : y0;
	if (h <= y1 + 2)
		y1 = h - 2;
	memset(ring, 0, 2 * L * sizeof(s16));

	for (y = ys; y <= y1; y++) {
		s16 *cur = ring + (y % 3) * L, *nxt = ring + ((y + 1) % 3) * L, *nn = ring + ((y + 2) % 3) * L;
		const u8 *nr = new + y * w;
		u8 *lr = last + y * w;
		/* warm-up rows: "last" as it was before the band above rewrote it (wl, when given) */
		const u8 *lw = y < y0 && wl ? wl + (y - ys) * w : lr;
		const u8 *pr = prev + y * w;
		u8 *cr = code + y * w;
		u8 *sr = st + (size_t)y * w * 4;

		/* the stock loop keeps the current row's two pending errors in registers: the ring row itself is
		 * only read, never written, which matters for the row a later call finds uncleared */
		int c0 = cur[x0 + 1], c1 = cur[x0 + 2];

		for (x = x0; x <= x1; x++) {
			int i = x + 1, n = nr[x], v, out, nib, e;

			if (af)
				v = s16w((n >> 1) + c0 + (n >> 2) + ((lw[x] + n) >> 3));
			else
				v = s16w(n + c0);
			out = v > 0x95 ? 0xf0 : 0;
			nib = out ? 0xf : 0;
			e = s16w(v - out) >> 3;
			c0 = s16w(c1 + e);
			c1 = s16w(cur[i + 2] + e);
			nxt[i - 1] = s16w(nxt[i - 1] + e);
			nxt[i] = s16w(nxt[i] + e);
			nxt[i + 1] = s16w(nxt[i + 1] + e);
			nn[i] = s16w(e);
			if (y < y0)
				continue;
			{
				u8 *s = sr + x * 4;
				int c = lr[x] | nib, S = pr[x], Lc = pr[x - 1], R = pr[x + 1], U = pr[x - w],
				    D = pr[x + w], acc, c43, o, add = 0, has_add = 0;

				lr[x] = out;
				if (pause)
					s[2] = 0;
				c43 = (s8)s[2];
				acc = (s8)s[0];
				if (c == 0) {
					if (thr < acc) {
						o = 0;
					} else if (S == 0xf2) {
						o = 0xf1, add = q->f3, has_add = 1;
					} else if (S == 0xf0) {
						if ((s[3] & 0xf) == 0) {
							o = 0xf2;
						} else {
							o = 0xf0;
							s[3] = (s[3] & 0xf0) | ((s[3] - 1) & 0xf);
						}
						add = q->f3, has_add = 1;
					} else if (has_clean_neighbour(Lc, R, U, D)) {
						o = 0xf4, add = q->f4, has_add = 1;
					} else {
						o = 0;
					}
				} else if (c == 0x0f) {
					int b = s[3];

					s[3] = (b & 0xf) | 0x10;
					b &= 0xf;
					if (acc < -thr) {
						o = 0xff;
					} else if (acc < thr) {
						if (S == 0xf0) {
							o = 0x2f;
							s[3] = b;
						} else {
							o = 0x0f;
						}
						add = q->x0f, has_add = 1;
					} else {
						s[3] = b | 0xc0;
						add = c43 < 11 ? -20 : q->x0f, has_add = 1;
						o = 0x0f;
					}
				} else if (c == 0xf0) {
					int b = s[3] & 0xf0;

					s[3] = b | 1;
					if (thr < acc) {
						o = 0;
					} else if (-thr < acc) {
						if (S == 0x0f) {
							o = 0xf2;
							s[3] = b;
						} else {
							o = 0xf0;
						}
						add = q->f0, has_add = 1;
					} else {
						s[3] = b | 0xc;
						add = c43 < 11 ? 20 : q->f0, has_add = 1;
						o = 0xf0;
					}
				} else {	/* 0xff */
					if (acc < -thr) {
						o = 0xff;
					} else if (S == 0x2f) {
						o = 0x1f, add = q->x3f, has_add = 1;
					} else if (S == 0x0f) {
						if (s[3] < 0x10) {
							o = 0x2f;
						} else {
							o = 0x0f;
							s[3] -= 0x10;
						}
						add = q->x3f, has_add = 1;
					} else if (has_clean_neighbour(Lc, R, U, D)) {
						o = 0x8f, add = q->x8f, has_add = 1;
					} else {
						o = 0xff;
					}
				}
				if (has_add)
					s[0] = (u8)(acc + add);
				if ((o & 0xf) < (o >> 4)) {
					if ((s8)s[1] < 0) {
						s[1] = 1;
						s[2] = (u8)(c43 + 1);
					} else {
						s[1] = (u8)((s8)s[1] + 1);
					}
				} else if ((o >> 4) < (o & 0xf)) {
					if ((s8)s[1] > 0) {
						s[1] = (u8)-1;
						s[2] = (u8)(c43 + 1);
					} else {
						s[1] = (u8)((s8)s[1] - 1);
					}
				}
				cr[x] = o;
			}
		}
	}
}

static inline int du5_any(const u16 *p, int w, int a, int b)
{
	return p[-1] == a || p[1] == a || p[-w] == a || p[w] == a || p[-1] == b || p[1] == b || p[-w] == b ||
	       p[w] == b;
}

void eink_du_slow5(const u8 *new, u8 *last, const u16 *prev, u16 *code, u8 *st, int w, int h,
		   int x0, int y0, int x1, int y1, int thr, const struct eink_du5_q *q)
{
	int y, x;

	if (x0 < 3)
		x0 = 2;
	if (w <= x1 + 3)
		x1 = w - 3;
	if (y0 == 0)
		y0 = 1;
	if (h <= y1 + 2)
		y1 = h - 2;
	for (y = y0; y <= y1; y++) {
		for (x = x0; x <= x1; x++) {
			int i = y * w + x, n = new[i], c = (n >> 3 & 0x1e) | (last[i] >> 4) << 6, S = prev[i];
			u8 *s = st + (size_t)i * 4;
			int acc = (s8)s[0];

			last[i] = n;
			if (c == 0) {
				if (acc <= thr) {
					if (S == 0x3c0) {
						s[0] = (u8)(acc + q->q280);
						c = 0x280;
					} else if (du5_any(prev + i, w, 0x3c0, 0x1e)) {
						s[0] = (u8)(acc + q->q1c0);
						c = 0x1c0;
					}
				}
			} else if (c == 0x1e) {
				if (acc < -thr)
					c = 0x3de;
				else
					s[0] = acc >= thr ? 0 : (u8)(acc + q->q1e);
			} else if (c == 0x3c0) {
				if (acc > thr) {
					c = 0;
				} else {
					if (acc <= -thr)
						acc = 0;
					s[0] = (u8)(acc + q->q3c0);
				}
			} else if (c == 0x3de && acc >= -thr) {
				if (S == 0x1e) {
					s[0] = (u8)(acc + q->q15e);
					c = 0x15e;
				} else if (du5_any(prev + i, w, 0x1e, 0x3c0)) {
					s[0] = (u8)(acc + q->q21e);
					c = 0x21e;
				}
			}
			code[i] = c;
		}
	}
}

/* ------------------------------------------------------------------ HD (sw_calc_glx16_mode) */

void eink_hd_index(u16 *idx, u8 *last, const u8 *new, int w, int h)
{
	int b = h / 6, ys[EINK_BANDS], ye[EINK_BANDS], steps = 0, step, k, x;

	for (k = 0; k < EINK_BANDS; k++) {
		int y0 = k * b, y1 = k < EINK_BANDS - 1 ? (k + 1) * b - 1 : h - 1;

		ys[k] = y0 < 1 ? 1 : y0;
		ye[k] = h <= y1 + 2 ? h - 2 : y1;
		if (ye[k] - ys[k] + 1 > steps)
			steps = ye[k] - ys[k] + 1;
	}
	/* the six bands run in parallel threads: row i of every band in step i (byte-exact in captures) */
	for (step = 0; step < steps; step++)
		for (k = 0; k < EINK_BANDS; k++) {
			int y = ys[k] + step, r, up, dn, ll, ln;

			if (y > ye[k])
				continue;
			r = y * w;
			up = r - w;
			dn = r + w;
			ll = last[r + 1];
			ln = new[r + 1];
			for (x = 2; x <= w - 3; x++) {
				int o = r + x, lo = last[o], n = new[o];
				int c = (lo ^ n) < 0x10 &&
					((new[up + x] >> 4) != (last[up + x] >> 4) || (ln >> 4) != (ll >> 4) ||
					 (new[o + 1] >> 4) != (last[o + 1] >> 4) || (new[dn + x] >> 4) != (last[dn + x] >> 4));

				if (c) {
					int t = (n >> 4) << 1 | 1;

					idx[o] = (u16)((lo >> 4) << 6 | t);
					last[o] = (u8)(t << 3);
				} else {
					idx[o] = (u16)((lo >> 4) << 6 | (n >> 4) << 1);
					last[o] = (u8)n;
				}
				ll = lo;
				ln = n;
			}
		}
}

/* ------------------------------------------------------------------ dithers (dithering_Y8_to_Y1) */

void eink_dither1(u8 *img, int w, struct eink_rect a)
{
	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++) {
			u8 *p = img + y * w + x;

			if (*p && *p != 0xff)
				*p = *p < 0xa0 ? 0 : 0xff;
		}
}

/*
 * dithering_Y8_to_Y1, the register-cached loops (type 3; types 3 and 8 with anti-flicker): rows start..end-1, 3 warm-up
 * rows before start when warm (error only). Error buffer flat, row r at (r % 3) * L, L = x1 - x0 + 17, pixel x at
 * x + 1 (the rows of a partial area overlap); the current and next pixel's error of this row and two of the next row
 * live in registers, as in the stock loop (matters only where the rows overlap). Anti-flicker (hist):
 * v = b/2 + err + b/4 + (hist + b)/8, the output also written to hist.
 */
static int quant(int t, int v)
{
	switch (t) {
	case 3:
		return v > 0x95 ? 0xf0 : 0;
	case 4:
		return v >= 0xff ? 0xf0 : v < 1 ? 0 : v & 0xf0;
	case 7:
		return v >= 0xff ? 0xf0 : v < 1 ? 0 : (v >> 6) * 80;	/* table {0, 10, 20, 30} << 3 */
	default:						/* 8: DU3, 3 levels */
		return v > 0x66 ? (v < 0x9a ? 0x70 : 0xf0) : 0;
	}
}

static void reg_pass(u8 *img, u8 *hist, s16 *buf, int w, int x0, int x1, int start, int end, int t, int warm)
{
	int L = (x1 - x0) + 17, r = warm && start > 3 ? start - 3 : warm ? 0 : start;

	memset(buf, 0, EINK_DITHER_BUF * sizeof(s16));
	for (; r < end; r++) {
		s16 *cur = buf + (r % 3) * L + x0, *nxt = buf + ((r + 1) % 3) * L + x0, *nn = buf + ((r + 2) % 3) * L + x0;
		u8 *row = img + r * w, *hr = hist ? hist + r * w : NULL;
		int c0 = cur[1], c1 = cur[2], n_1 = nxt[0], n0 = nxt[1];

		for (int k = 0; k <= x1 - x0; k++) {
			int x = x0 + k, b = row[x], m1 = cur[3 + k], m2 = nxt[2 + k], v, q, e;

			if (hr)
				v = s16w((b >> 1) + c0 + (b >> 2) + ((hr[x] + b) >> 3));
			else
				v = s16w(c0 + b);
			q = quant(t, v);
			if (r >= start) {
				row[x] = (u8)q;
				if (hr)
					hr[x] = (u8)q;
			}
			e = (v - q) >> 3;
			c0 = s16w(c1 + e);
			c1 = s16w(m1 + e);
			cur[2 + k] = (s16)c0;
			cur[3 + k] = (s16)c1;
			nxt[k] = s16w(n_1 + e);
			n_1 = s16w(n0 + e);
			n0 = s16w(m2 + e);
			nxt[1 + k] = (s16)n_1;
			nxt[2 + k] = (s16)n0;
			nn[1 + k] = s16w(e);
		}
	}
}

/* cases 4, 7, 8 without anti-flicker: rows start..end-1, no warm-up, errors from memory, pixel x at x0 + 1 + x */
static void mem_pass(u8 *img, s16 *buf, int w, int x0, int x1, int start, int end, int t)
{
	int L = (x1 - x0) + 17;

	memset(buf, 0, EINK_DITHER_BUF * sizeof(s16));
	for (int r = start; r < end; r++) {
		s16 *cur = buf + (r % 3) * L, *nxt = buf + ((r + 1) % 3) * L, *nn = buf + ((r + 2) % 3) * L;
		u8 *row = img + r * w;

		for (int x = x0; x <= x1; x++) {
			int i = x0 + 1 + x, v = s16w(cur[i] + row[x]), q = quant(t, v), e;

			row[x] = (u8)q;
			e = s16w((v - q) >> 3);
			cur[i + 2] = s16w(cur[i + 2] + e);
			cur[i + 1] = s16w(cur[i + 1] + e);
			nxt[i + 1] = s16w(nxt[i + 1] + e);
			nxt[i - 1] = s16w(nxt[i - 1] + e);
			nxt[i] = s16w(nxt[i] + e);
			nn[i] = s16w(e);
		}
	}
}

static int rect_whole(struct eink_rect a, int w, int h)
{
	return a.l == 0 && a.t == 0 && a.r == w - 1 && a.b == h - 1;
}

/* the 4 threads of a whole-layer dither: [0, h/4), [h/4, h/2), [h/2, 3h/4), [3h/4, h) */
static void bands4(int y0, int y1, int b[5])
{
	int n = y1 - y0 + 1;

	b[0] = y0, b[1] = y0 + n / 4, b[2] = y0 + n / 2, b[3] = y0 + n * 3 / 4, b[4] = y1 + 1;
}

/* dither_process for types 3 and 8: the whole layer in 4 bands (bottom-up: a band's warm-up reads the band above
 * before that one is written), any other area in one call with y1 as its exclusive end (last row undithered) */
static void thread_dither(u8 *img, u8 *hist, s16 *buf, int w, int h, struct eink_rect a, int t, int warm)
{
	int b[5];

	if (rect_whole(a, w, h)) {
		bands4(0, h - 1, b);
		for (int k = 3; k >= 0; k--)
			reg_pass(img, hist, buf, w, 0, w - 1, b[k], b[k + 1], t, warm);
	} else {
		reg_pass(img, hist, buf, w, a.l, a.r, a.t, a.b, t, warm);
	}
}

void eink_dither2(u8 *img, const u8 *map, int w, struct eink_rect a)
{
	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++) {
			u8 *p = img + y * w + x;
			int v = *p, u = v >= 0x80 && v < 0xf8 ? v + 8 : v >= 9 && v <= 0x7e ? v - 8 : v;

			*p = (u8)(u >= 0x10 && u <= 0xf0 ? (map[(y & 511) * 512 + (x & 511)] <= u ? 0xff : 0) : u & 0xf0);
		}
}

void eink_dither3(u8 *img, u8 *hist, s16 *buf, int w, int h, struct eink_rect a)
{
	thread_dither(img, hist, buf, w, h, a, 3, 1);
}

void eink_dither4(u8 *img, s16 *buf, int w, int h, struct eink_rect a)
{
	/* do_effect_process runs type 4 with the whole layer as the dither area (4 threads), but the threads take
	 * their rows and columns from the job's rectangle; the main thread starts at 3/4 of the layer */
	int n = a.b - a.t + 1;
	int b0[4] = { a.t, a.t + (n >> 2), a.t + (n >> 1), h * 3 >> 2 };
	int b1[4] = { a.t + (n >> 2), a.t + (n >> 1), a.t + (n * 3 >> 2), a.b + 1 };

	for (int k = 0; k < 4; k++)
		mem_pass(img, buf, w, a.l, a.r, b0[k], b1[k], 4);
}

void eink_dither7(u8 *img, s16 *buf, int w, struct eink_rect a)
{
	mem_pass(img, buf, w, a.l, a.r, a.t, a.b, 7);	/* one call even for the whole layer: last row undithered */
}

void eink_dither8(u8 *img, u8 *hist, s16 *buf, int w, int h, struct eink_rect a)
{
	int b[5];

	if (hist) {
		thread_dither(img, hist, buf, w, h, a, 8, 0);
	} else if (rect_whole(a, w, h)) {
		bands4(0, h - 1, b);
		for (int k = 0; k < 4; k++)
			mem_pass(img, buf, w, 0, w - 1, b[k], b[k + 1], 8);
	} else {
		mem_pass(img, buf, w, a.l, a.r, a.t, a.b, 8);
	}
}

void eink_regal(u8 *new, const u8 *last, int w, int h)
{
	const int T = 0xe8;

	/* dark (< T) pixels of new never change and changed ones stay >= T, so in place equals the stock order */
	for (int y = 1; y < h - 1; y++)
		for (int x = 1; x < w - 1; x++) {
			int p = y * w + x, nd[4], ld[4], cnt = 0, anyn = 0, anyl = 0;

			if (new[p] < T || last[p] < T)
				continue;
			nd[0] = new[p - w] < T;
			nd[1] = new[p - 1] < T;
			nd[2] = new[p + 1] < T;
			nd[3] = new[p + w] < T;
			ld[0] = last[p - w] < T;
			ld[1] = last[p - 1] < T;
			ld[2] = last[p + 1] < T;
			ld[3] = last[p + w] < T;
			for (int k = 0; k < 4; k++) {
				cnt += nd[k] || ld[k];
				anyn |= nd[k];
				anyl |= ld[k];
			}
			if (cnt > 2)
				new[p] = 0xe8;
			else if (!anyn && anyl)
				new[p] = 0xf8;
		}
}

/* ------------------------------------------------------------------ built tables */

static int delt_q5(int a, int b, int m)
{
	int q = ((a - b) * m + 15) / 30;

	return m <= q + 1 ? m - 1 : q;
}

static int delt_q4(int a, int b, int m)
{
	int q = ((a - b) * m + 7) >> 4;

	return m <= q + 1 ? m - 1 : q;
}

int eink_built_frames(int kind, int n)
{
	int m;

	switch (kind) {
	case EINK_B_DU_CLEAN:
		m = n * 70 / 100;
		return m < 7 ? 7 : m;
	case EINK_B_A2_CLEAN4:
		m = 2 * n / 7;
		return m < 4 ? 4 : m;
	default:
		return n;
	}
}

/* drive of built table kind at frame f, cell (a, b) */
static int built_cell(int kind, int m, int f, int a, int b)
{
	int q, v;

	if (kind == EINK_B_DU_CLEAN) {
		if (b < a)
			q = delt_q5(a, b, m), v = 1;
		else
			q = delt_q5(b, a, m), v = 2;
	} else {
		if (b < a)
			q = delt_q4(a, b, m), v = 1;
		else
			q = delt_q4(b, a, m), v = 2;
	}
	return q <= f ? 0 : v;
}

void eink_build_table(int kind, const u8 *src, int n, u8 *out)
{
	int m = eink_built_frames(kind, n);

	for (int f = 0; f < m; f++) {
		u8 *t = out + (long)f * EINK_TAB;

		if (kind == EINK_B_GLX16) {
			memcpy(t, src + (long)f * EINK_TAB, EINK_TAB);
			for (int i = 0; i < 32; i++)
				t[i * 32 + i] = i & 1 ? t[i * 32 + i - 1] : 0;
			continue;
		}
		memset(t, 0, EINK_TAB);
		if (kind == EINK_B_DU_CLEAN) {
			for (int a = 0; a < 32; a++)
				for (int b = 0; b < 32; b++)
					t[a * 32 + b] = (u8)built_cell(kind, m, f, a, b);
		} else {
			for (int a = 0; a < 16; a++)
				for (int b = 0; b < 16; b++)
					t[a * 16 + b] = (u8)built_cell(kind, m, f, a, b);
		}
	}
}

/* get_valid_Q_from_index on a built clean table: net drive over its playable frames (one less than written) */
int eink_built_q(int kind, int n_du, int code)
{
	int m = eink_built_frames(kind, n_du), a, b, net = 0;

	if (kind == EINK_B_DU_CLEAN)
		a = code >> 5, b = code & 31;
	else
		a = code >> 4, b = code & 15;
	for (int f = 0; f < m - 1; f++) {
		int v = built_cell(kind, m, f, a, b);

		net += v == 1 ? 1 : v == 2 ? -1 : 0;
	}
	return net;
}

/* ------------------------------------------------------------------ pipeline */

#define PIX	((unsigned long)EINK_LW * EINK_LH)
#define FAST_MS	3000
#define FLIP_MS	5001
#define DC_CNT1	54000
#define DC_CNT2	108000

unsigned long eink_stock_bytes(void)
{
	return PIX * (1 + 1 + 4) + PIX * 2 * 3 + (unsigned long)EINK_BANDS * EINK_RING * 2 + EINK_DITHER_BUF * 2 +
	       (unsigned long)EINK_BANDS * 3 * EINK_LW;
}

void eink_stock_init(struct eink_stock *s, void *mem, u8 *last)
{
	u8 *p = mem;

	memset(s, 0, sizeof(*s));
	memset(mem, 0, eink_stock_bytes());
	s->last = last;
	s->work = p, p += PIX;
	s->hist = p, p += PIX;
	s->st = p, p += PIX * 4;
	s->idx[0] = (u16 *)p, p += PIX * 2;
	s->idx[1] = (u16 *)p, p += PIX * 2;
	s->out = (u16 *)p, p += PIX * 2;
	for (int k = 0; k < EINK_BANDS; k++)
		s->ring[k] = (s16 *)p, p += EINK_RING * 2;
	s->dbuf = (s16 *)p, p += EINK_DITHER_BUF * 2;
	s->wl = p;
	for (int k = 0; k < EINK_HIST; k++)
		s->h[k].seq = -1;
	s->thr = 100;
}

static int incl(struct eink_rect outer, struct eink_rect in)
{
	return outer.l <= in.l && outer.t <= in.t && outer.r >= in.r && outer.b >= in.b;
}

static int is_clean_mode(u32 m)
{
	return m == 2 || m == 3 || m == 0x10 || m == 0x11 || m == 0x89 || m == 0x90 || m == 0xb7;
}

void eink_stock_plan(struct eink_stock *s, const struct eink_stock_req *r, u32 seq, u64 now_ms,
		     struct eink_stock_job *j)
{
	u32 m = r->mode & 0xff;
	int d = r->dither;

	memset(j, 0, sizeof(*j));
	j->seq = seq;
	j->req_mode = r->mode;
	j->af = !!r->af;
	j->area = r->area;
	j->full = rect_whole(r->area, EINK_LW, EINK_LH);

	switch (m) {		/* remap_eink_mode, gray panel */
	case 0xb0: m = EINK_M_GC16; break;
	case 0xb1: m = EINK_M_HD; break;
	case 0xb2: m = EINK_M_DU; break;
	case 0xb3: m = r->clean ? EINK_M_A2C4 : EINK_M_A2; break;
	case 0xb4: m = EINK_M_GLR16; break;
	case 0x03: m = EINK_M_DU; break;		/* 4-bit DU clean: no preset reaches it */
	}
	/* DC counter: every clean pass counts; GC16 at cnt1, INIT at cnt2 */
	if (s->dc_cnt >= DC_CNT2) {
		m = EINK_M_INIT;
		j->dc = 2;
		s->dc_cnt = 0;
	} else if (s->dc_cnt >= DC_CNT1 && !(s->dc_cnt & 0x80000000u)) {
		m = EINK_M_GC16;
		j->dc = 1;
		s->dc_cnt |= 0x80000000u;		/* once per cycle */
	}
	/* fast window after 0x10 / 0x89 jobs: HD and Regal become GU16 */
	if (now_ms < s->fast_until_ms && (m == EINK_M_HD || m == EINK_M_GLR16 || m == 0x80)) {
		m = EINK_M_GU16;
		j->fast = 1;
	}
	/* clean flag (get_clean_a2_mode); clean modes drop to the plain path for a partial area */
	j->clean = m == EINK_M_HD || (r->clean && is_clean_mode(m));
	if (!j->full && m == EINK_M_A2C4)
		m = EINK_M_A2;
	if (!j->full && m != EINK_M_HD)
		j->clean = 0;
	if (m == EINK_M_A2)
		j->clean = 0;				/* 5-bit A2 clean core: not used by the presets, not modelled */
	if (m == EINK_M_A2C4)
		j->clean = 1;
	/* default dither (get_default_dither_type), then GC16 inherits the last job's (do_effect_process) */
	if (d == 0 && (m == EINK_M_DU || m == 3 || m == EINK_M_A2 || m == EINK_M_A2C4 || m == 0x89))
		d = 3;
	if (m == EINK_M_GC16 && s->last_dither && !r->own_dither)
		d = s->last_dither;
	/* need_dither_again: A2 inside a GC16 history entry with the same dither -> GU16 */
	if (m == EINK_M_A2 || m == EINK_M_A2C4) {
		for (int k = 0; k < EINK_HIST; k++) {
			const struct eink_hist_entry *e = &s->h[k];

			if (e->seq < 0 || !incl(e->area, r->area))
				continue;
			if (e->dither != d)
				continue;
			if (e->mode == EINK_M_GC16 || e->mode == 7) {
				m = EINK_M_GU16;
				d = d ? d : 6;
				j->clean = 0;
				j->requeued = 1;
			}
			break;
		}
	}
	j->mode = m;
	j->dither = d;
	if (j->clean && (m == EINK_M_DU || m == 3))
		j->passes = 4;
	else if (j->clean && (m == EINK_M_A2 || m == EINK_M_A2C4))
		j->passes = 8;
	else
		j->passes = 1;
	if (m == EINK_M_HD)
		j->path = EINK_P_HD;
	else if (m == EINK_M_A2C4 && j->clean)
		j->path = EINK_P_VIDEO;
	else if (m == EINK_M_DU && j->clean)
		j->path = EINK_P_DEFAULT;
	else if (m == EINK_M_GLR16)
		j->path = EINK_P_REGAL;
	else
		j->path = EINK_P_PLAIN;
	j->frame = j->path == EINK_P_PLAIN || j->path == EINK_P_REGAL ? eink_align(j->area) :
		   (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };
}

int eink_stock_q(struct eink_stock *s, const struct eink_wf *wf, int ti)
{
	const u8 *f;
	int n, r = eink_wf_table(wf, EINK_DU, ti, &f, &n);

	if (r)
		return r;
	s->xq.f0 = eink_built_q(EINK_B_A2_CLEAN4, n, 0xf0);
	s->xq.x0f = eink_built_q(EINK_B_A2_CLEAN4, n, 0x0f);
	s->xq.x3f = eink_built_q(EINK_B_A2_CLEAN4, n, 0x3f);
	s->xq.f3 = eink_built_q(EINK_B_A2_CLEAN4, n, 0xf3);
	s->xq.x8f = eink_built_q(EINK_B_A2_CLEAN4, n, 0x8f);
	s->xq.f4 = eink_built_q(EINK_B_A2_CLEAN4, n, 0xf4);
	s->dq.q3c0 = eink_built_q(EINK_B_DU_CLEAN, n, 0x3c0);
	s->dq.q1e = eink_built_q(EINK_B_DU_CLEAN, n, 0x1e);
	s->dq.q15e = eink_built_q(EINK_B_DU_CLEAN, n, 0x15e);
	s->dq.q280 = eink_built_q(EINK_B_DU_CLEAN, n, 0x280);
	s->dq.q21e = eink_built_q(EINK_B_DU_CLEAN, n, 0x21e);
	s->dq.q1c0 = eink_built_q(EINK_B_DU_CLEAN, n, 0x1c0);
	return 0;
}

/*
 * An update drawn outside the engine (the driver's waveform path: the first update after an enable, INIT, GC16
 * over unknown content): its target becomes the engine's new image in that area, as it became "last". The
 * whole-layer paths (HD, Default, Video) read work for every pixel of the layer; left stale, the next partial job
 * of such a path redrew the image of the last stock job outside its own area (the sleep screen came back at
 * KOReader's next clock tick after a wake, 2026-12-18). Values as the waveform path leaves them in last.
 */
void eink_stock_external(struct eink_stock *s, const u8 *img, const struct eink_rect *area)
{
	struct eink_rect a = area ? eink_align(*area) : (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };

	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++)
			s->work[(long)y * EINK_LW + x] = img[(long)y * EINK_LW + x] & 0xf0;
}

void eink_stock_prepare(struct eink_stock *s, const struct eink_stock_job *j, const u8 *img)
{
	/* plain paths copy their aligned frame; the clean and HD paths their request area */
	struct eink_rect c = j->path == EINK_P_PLAIN || j->path == EINK_P_REGAL ? j->frame : j->area, a = j->area;

	for (int y = c.t; y <= c.b; y++)
		memcpy(s->work + (long)y * EINK_LW + c.l, img + (long)y * EINK_LW + c.l, c.r - c.l + 1);
	if (j->path == EINK_P_VIDEO)
		return;					/* dithered inline, every pass */
	switch (j->dither) {
	case 1:
		eink_dither1(s->work, EINK_LW, a);
		break;
	case 3:
		eink_dither3(s->work, j->af ? s->hist : NULL, s->dbuf, EINK_LW, EINK_LH, a);
		break;
	case 2:
		if (s->dmap)
			eink_dither2(s->work, s->dmap, EINK_LW, a);
		break;
	case 4:
		eink_dither4(s->work, s->dbuf, EINK_LW, EINK_LH, a);
		break;
	case 7:
		eink_dither7(s->work, s->dbuf, EINK_LW, a);
		break;
	case 8:
		eink_dither8(s->work, j->af ? s->hist : NULL, s->dbuf, EINK_LW, EINK_LH, a);
		break;
	default:					/* 0; 5 unsupported; 6 a no-op on this panel type */
		break;
	}
	if (j->path == EINK_P_REGAL)
		eink_regal(s->work, s->last, EINK_LW, EINK_LH);
}

static void band_rows(int k, int *y0, int *y1)
{
	int b = EINK_LH / EINK_BANDS;

	*y0 = k * b;
	*y1 = k < EINK_BANDS - 1 ? (k + 1) * b - 1 : EINK_LH - 1;
}

int eink_stock_pass_begin(struct eink_stock *s, struct eink_stock_job *j, u64 now_ms)
{
	int whole = rect_whole(j->frame, EINK_LW, EINK_LH);

	/* sync_last_index_buffer: a partial pass after a whole-layer one starts from the other buffer */
	if (s->prev_full && !whole)
		memcpy(s->idx[s->cur ^ 1], s->idx[s->cur], PIX * 2);
	s->pc = s->cur ^ 1;
	s->pwhole = whole;
	s->ppause = 0;
	if (j->path == EINK_P_VIDEO) {
		if (now_ms - s->flip_reset_ms >= FLIP_MS) {
			s->ppause = 1;
			s->flip_reset_ms = now_ms;
		}
		/* each band's warm-up reads the band above's "last" before that band rewrites it */
		for (int k = 1; k < EINK_BANDS; k++) {
			int y0, y1;

			band_rows(k, &y0, &y1);
			memcpy(s->wl + (long)k * 3 * EINK_LW, s->last + (long)(y0 - 3) * EINK_LW, 3 * EINK_LW);
		}
	}
	return j->path == EINK_P_VIDEO || j->path == EINK_P_DEFAULT ? EINK_BANDS : 1;
}

void eink_stock_pass_band(struct eink_stock *s, const struct eink_stock_job *j, int k)
{
	u16 *idx = s->idx[s->pc], *prev = s->idx[s->pc ^ 1];
	struct eink_rect a = j->frame;
	int y0, y1;

	band_rows(k, &y0, &y1);
	switch (j->path) {
	case EINK_P_HD:
		eink_hd_index(idx, s->last, s->work, EINK_LW, EINK_LH);
		break;
	case EINK_P_DEFAULT:
		eink_du_slow5(s->work, s->last, prev, idx, s->st, EINK_LW, EINK_LH, 0, y0, EINK_LW - 1, y1, s->thr,
			      &s->dq);
		break;
	case EINK_P_VIDEO:
		eink_xrapid4w(s->work, s->last, (const u8 *)prev, (u8 *)idx, s->st, s->ring[k], EINK_LW, EINK_LH, 0, y0,
			      EINK_LW - 1, y1, j->af, s->ppause, s->thr, &s->xq, k ? s->wl + (long)k * 3 * EINK_LW : NULL);
		for (long i = (long)y0 * EINK_LW; i < (long)(y1 + 1) * EINK_LW; i++)
			s->out[i] = ((const u8 *)idx)[i];
		break;
	default:
		for (int y = a.t; y <= a.b; y++)
			for (int x = a.l; x <= a.r; x++) {
				int o = y * EINK_LW + x, n = s->work[o] & 0xf0;	/* regal_process / dither 0: & 0xf0 */

				idx[o] = (u16)((s->last[o] >> 3) << 5 | n >> 3);
				s->last[o] = (u8)n;
			}
		break;
	}
}

const u16 *eink_stock_pass_end(struct eink_stock *s, struct eink_stock_job *j)
{
	struct eink_rect a = j->frame;
	u16 *idx = s->idx[s->pc], *prev = s->idx[s->pc ^ 1];

	/* backup_ping_pong_index_buffer: a partial pass is copied into the other buffer, then the buffers swap */
	if (!s->pwhole)
		for (int y = a.t; y <= a.b; y++)
			memcpy(prev + (long)y * EINK_LW + a.l, idx + (long)y * EINK_LW + a.l, (a.r - a.l + 1) * 2);
	s->cur = s->pc;
	s->prev_full = s->pwhole;
	if (j->clean)
		s->dc_cnt++;
	j->pass++;
	return j->path == EINK_P_VIDEO ? s->out : idx;
}

const u16 *eink_stock_pass(struct eink_stock *s, struct eink_stock_job *j, u64 now_ms)
{
	int n = eink_stock_pass_begin(s, j, now_ms);

	for (int k = 0; k < n; k++)
		eink_stock_pass_band(s, j, k);
	return eink_stock_pass_end(s, j);
}

int eink_stock_table(const struct eink_stock_job *j, int *slot, int *built)
{
	*built = -1;
	switch (j->path) {
	case EINK_P_HD:
		*slot = EINK_GC16;
		*built = EINK_B_GLX16;
		return 0;
	case EINK_P_VIDEO:
		*slot = EINK_DU;
		*built = EINK_B_A2_CLEAN4;
		return 0;
	case EINK_P_DEFAULT:
		*slot = EINK_DU;
		*built = EINK_B_DU_CLEAN;
		return 0;
	}
	switch (j->mode) {
	case EINK_M_INIT: *slot = EINK_INIT; break;
	case EINK_M_DU: case 0x05: case 0xb5: *slot = EINK_DU; break;
	case 0x08: *slot = EINK_GC4; break;
	case EINK_M_A2: case 0x89: *slot = EINK_A2; break;
	case EINK_M_GL16: *slot = EINK_GL16; break;
	case EINK_M_GLR16: *slot = EINK_GLR16; break;
	case EINK_M_GU16: case 0x06: *slot = EINK_GC16_LOCAL; break;
	default: *slot = EINK_GC16; break;	/* 4, and "This mode is not support" */
	}
	return 0;
}

int eink_stock_merge(const struct eink_stock_job *older, const struct eink_stock_job *newer)
{
	u32 m = older->mode;

	return older->mode == newer->mode && older->af == newer->af && m != 4 && m != 5 && m != 6 &&
	       incl(newer->area, older->area);
}

void eink_stock_done(struct eink_stock *s, const struct eink_stock_job *j, u64 now_ms)
{
	int k, slot = -1;
	long oldest = 0x7fffffff;

	s->last_dither = j->dither;
	if (j->mode == 0x05 || j->mode == 0x06 || j->mode == EINK_M_A2 || j->mode == 0x89)
		s->fast_until_ms = now_ms + FAST_MS;
	for (k = 0; k < EINK_HIST; k++)
		if (s->h[k].seq == (long)j->seq) {
			s->h[k].mode = j->mode;
			s->h[k].dither = j->dither;
			s->h[k].area = j->area;
			return;
		}
	for (k = 0; k < EINK_HIST; k++)
		if (s->h[k].seq >= 0 && incl(j->area, s->h[k].area) && s->h[k].seq < (long)j->seq)
			s->h[k].seq = -1;
	for (k = 0; k < EINK_HIST; k++) {
		if (s->h[k].seq < 0) {
			slot = k;
			break;
		}
		if (s->h[k].seq < oldest) {
			oldest = s->h[k].seq;
			slot = k;
		}
	}
	s->h[slot] = (struct eink_hist_entry){ .seq = j->seq, .mode = j->mode, .dither = j->dither, .area = j->area };
}
