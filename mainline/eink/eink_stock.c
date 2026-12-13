// SPDX-License-Identifier: GPL-2.0-only
/*
 * Stock (Bigme) per-pixel paths (eink_stock.h). Transcribed from the decompiled stock driver and checked pass by
 * pass against kmod/b6idxsnap snapshots of the stock driver (tools/tests/test_eink_stock_c.py).
 */
#include "eink_stock.h"

#ifndef __KERNEL__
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
		const u8 *pr = prev + y * w;
		u8 *cr = code + y * w;
		u8 *sr = st + (size_t)y * w * 4;

		/* the stock loop keeps the current row's two pending errors in registers: the ring row itself is
		 * only read, never written, which matters for the row a later call finds uncleared */
		int c0 = cur[x0 + 1], c1 = cur[x0 + 2];

		for (x = x0; x <= x1; x++) {
			int i = x + 1, n = nr[x], v, out, nib, e;

			if (af)
				v = s16w((n >> 1) + c0 + (n >> 2) + ((lr[x] + n) >> 3));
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
