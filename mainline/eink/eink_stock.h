/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Stock (Bigme) per-pixel paths of the e-ink pipeline, as the stock driver runs them on the B6
 * (docs/eink-driver.md "Stock mode pipeline"; reference: tools/eink_stock.py, oracle: kmod/b6idxsnap snapshots).
 * Portable like eink_core.c: builds into the kernel driver and the host harness eink_stock_host.c.
 *
 * Buffers are layer images (EINK_LW x EINK_LH, row = data line). "code" buffers hold one 4-bit transition per
 * pixel, old << 4 | new (0x0f = black -> white), for the 4-bit clean table 0x11.
 */
#ifndef EINK_STOCK_H
#define EINK_STOCK_H

#include "eink_core.h"

#ifndef __KERNEL__
typedef int8_t s8;
typedef int16_t s16;
#endif

/* Net drive of the clean table per 4-bit code (get_valid_Q_from_index): +1 per frame towards black, -1 towards
 * white, summed over the table's frames; truncated to s8 where the driver stores it. */
struct eink_xrapid_q {
	int f0, x0f, x3f, f3, x8f, f4;
};

/* One row band of sw_xrapid_4bit_af / sw_xrapid_4bit (af = 0) for pass inputs:
 *   new      the update's image (Y8, not dithered)
 *   last     the driver's last image (0 / 0xf0 after a pass), updated in place
 *   prev     the previous pass's codes (the other index buffer), read for the neighbours
 *   code     this pass's codes (output)
 *   st       4 bytes per pixel of clean state (DC accumulator, direction count, flip count, counters)
 *   ring     this band's error ring buffer, 3 x (EINK_LW + 16) s16, kept between calls: only its first two rows
 *            are cleared per call (stock memset of 4 * (w + 16) bytes)
 * Band rows y0..y1 and columns x0..x1 as the stock band (clamped like the stock loop: x >= 2, x <= w - 3,
 * y >= 1, y <= h - 2 at the bottom); pause = the "5 s since the last reset" flag (clears the flip count). */
void eink_xrapid4(const u8 *new, u8 *last, const u8 *prev, u8 *code, u8 *st, s16 *ring, int w, int h,
		  int x0, int y0, int x1, int y1, int af, int pause, int thr, const struct eink_xrapid_q *q);

/* Net drive per 5-bit index (old4 << 6 | new4 << 1) of the DU auto clean table (driver mode 2, clean). */
struct eink_du5_q {
	int q3c0, q1e, q15e, q280, q21e, q1c0;
};

/* sw_calc_clean_du_slow_5bit for one band (no dither; bands are independent): last := new, code (u16 5-bit
 * index) from the B/W transition, the DC accumulator st[4 * i] and the previous pass's codes (prev, own pixel
 * and its 4 neighbours). Grey transitions keep their plain index. Clamps as eink_xrapid4, without warm-up rows. */
void eink_du_slow5(const u8 *new, u8 *last, const u16 *prev, u16 *code, u8 *st, int w, int h,
		   int x0, int y0, int x1, int y1, int thr, const struct eink_du5_q *q);

#endif
