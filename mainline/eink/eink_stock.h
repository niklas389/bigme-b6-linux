/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Stock (Bigme) mode pipeline of the e-ink driver, as the stock driver runs it on the B6 (docs/eink-driver.md
 * "Stock mode pipeline"; reference: tools/eink_stock.py, oracle: kmod/b6idxsnap / b6trace captures on V1).
 * Portable like eink_core.c: builds into the kernel driver and into host tests (tools/tests/test_eink_stock_c.py).
 *
 * A request (Bigme layer mode 0xb0..0xb4 or a driver mode, dither type, auto clean, anti-flicker, area) becomes a
 * job: driver mode, dither, clean flag, number of passes (eink_stock_plan). The job's image is pre-processed once
 * (dither, regal: eink_stock_prepare); every pass computes the per-pixel index into one of two ping-pong index
 * buffers and updates "last" (eink_stock_pass); eink_stock_table names the waveform frames of the pass (file
 * block or a built table). eink_stock_done records the job for the stock history rules.
 *
 * Buffers are layer images (EINK_LW x EINK_LH, row = data line). The 4-bit Video path keeps one byte per pixel
 * (old << 4 | new) in the first EINK_LW * EINK_LH bytes of a u16 index buffer, as stock; eink_stock_pass expands
 * them to u16 indices < 256 for the frame generator, which reads a 256-entry table padded to EINK_TAB entries.
 */
#ifndef EINK_STOCK_H
#define EINK_STOCK_H

#include "eink_core.h"

#ifndef __KERNEL__
typedef int8_t s8;
typedef int16_t s16;
typedef uint64_t u64;
#endif

/* ---- per-pixel paths (one band per call; verified against b6idxsnap) */

/* Net drive of a table per code (get_valid_Q_from_index): +1 per frame towards black, -1 towards white. */
struct eink_xrapid_q {
	int f0, x0f, x3f, f3, x8f, f4;
};

/* sw_xrapid_4bit_af (af = 1) / sw_xrapid_4bit (af = 0), Video: new (Y8, raw), last (0 / 0xf0, in place), prev
 * (previous pass's codes), code (this pass's codes), st (4 bytes per pixel), ring (this band's 3 x (EINK_LW + 16)
 * s16 error ring, kept between calls), band rows y0..y1, pause = 5 s flag, thr = dc_threadhold. */
void eink_xrapid4(const u8 *new, u8 *last, const u8 *prev, u8 *code, u8 *st, s16 *ring, int w, int h,
		  int x0, int y0, int x1, int y1, int af, int pause, int thr, const struct eink_xrapid_q *q);
/* the same with the warm-up rows' "last" (the 3 rows above y0, or fewer at the top) read from wl instead: lets the
 * bands of one pass run in parallel with the result of the stock order (each band's warm-up sees the band above
 * before that band rewrites it) */
void eink_xrapid4w(const u8 *new, u8 *last, const u8 *prev, u8 *code, u8 *st, s16 *ring, int w, int h,
		   int x0, int y0, int x1, int y1, int af, int pause, int thr, const struct eink_xrapid_q *q,
		   const u8 *wl);

struct eink_du5_q {
	int q3c0, q1e, q15e, q280, q21e, q1c0;
};

/* sw_calc_clean_du_slow_5bit, Default: new (dithered), last := new, code = 5-bit u16 index, st[4 i] = DC. */
void eink_du_slow5(const u8 *new, u8 *last, const u16 *prev, u16 *code, u8 *st, int w, int h,
		   int x0, int y0, int x1, int y1, int thr, const struct eink_du5_q *q);

/* sw_calc_glx16_mode over the whole layer (HD): idx (5-bit, border pixels untouched), last in place. */
void eink_hd_index(u16 *idx, u8 *last, const u8 *new, int w, int h);

/* ---- pre-processing */

/* dither types (dither_process) on img over the request area a (inclusive), with the stock driver's area rules: 1 and
 * 2 over the whole area; 3, 7, 8 leave the last row of a partial area undithered (7 even of the whole layer); 4
 * dithers the area's rows in 4 bands of which the last starts at 3/4 of the layer. hist != NULL: anti-flicker
 * variant (types 3 and 8), history updated. map: the 512 x 512 type-2 threshold map from the stock kernel. */
void eink_dither1(u8 *img, int w, struct eink_rect a);
void eink_dither2(u8 *img, const u8 *map, int w, struct eink_rect a);
void eink_dither3(u8 *img, u8 *hist, s16 *buf, int w, int h, struct eink_rect a);
void eink_dither4(u8 *img, s16 *buf, int w, int h, struct eink_rect a);
void eink_dither7(u8 *img, s16 *buf, int w, struct eink_rect a);
void eink_dither8(u8 *img, u8 *hist, s16 *buf, int w, int h, struct eink_rect a);
#define EINK_DITHER2_MAP	(512 * 512)	/* bytes of the type-2 threshold map */
#define EINK_DITHER_BUF	(5 * EINK_LW + 64)	/* s16 entries of the error buffer */

/* xrz_eink_regal_process (Comic): neighbour rule on the raw new image against last, rows 1..h-2, cols 1..w-2 */
void eink_regal(u8 *new, const u8 *last, int w, int h);

/* ---- built tables (create_*_data), frames of EINK_TAB bytes; 4-bit tables padded (entries >= 256 are 0) */

enum { EINK_B_DU_CLEAN, EINK_B_A2_CLEAN4, EINK_B_GLX16, EINK_B_N };
/* frames the builder writes from a source table of n frames (the clean ones play one less) */
int eink_built_frames(int kind, int n);
/* build into out (eink_built_frames(kind, n) * EINK_TAB bytes) from the source table src (n frames) */
void eink_build_table(int kind, const u8 *src, int n, u8 *out);
/* get_valid_Q_from_index on built table kind (source n frames): net drive of code over its played frames */
int eink_built_q(int kind, int n, int code);

/* ---- the pipeline */

#define EINK_HIST	10
#define EINK_BANDS	6
#define EINK_RING	(3 * (EINK_LW + 16))

/* driver modes */
#define EINK_M_INIT	0x01
#define EINK_M_DU	0x02
#define EINK_M_GC16	0x04
#define EINK_M_A2	0x10
#define EINK_M_A2C4	0x11
#define EINK_M_GL16	0x20
#define EINK_M_HD	0x21
#define EINK_M_GLR16	0x40
#define EINK_M_GU16	0x84

/* per-pixel path of a pass */
enum { EINK_P_PLAIN, EINK_P_HD, EINK_P_VIDEO, EINK_P_DEFAULT, EINK_P_REGAL };

struct eink_stock_req {
	u32 mode;		/* Bigme layer mode 0xb0..0xb4, or a driver mode */
	int dither;		/* as hwcomposer sends it (0 = driver default) */
	int clean;		/* eink_debug/clean_a2 ("auto clean") */
	int af;			/* eink_debug/anti_flicker */
	int own_dither;		/* not stock: a GC16 keeps this request's dither (stock: it takes the last job's,
				 * so a GC16 after Fast/Default updates is drawn 1 bit, Atkinson) */
	struct eink_rect area;
};

struct eink_stock_job {
	u32 seq;
	u32 req_mode, mode;	/* request, driver mode after the stock rules */
	int dither, clean, af, path, passes, pass;
	int requeued;		/* need_dither_again: 0x10/0x11 drawn as 0x84 */
	int fast;		/* fast window turned HD/Regal into 0x84 */
	int dc;			/* DC counter forced GC16 (1) or INIT (2) */
	int full;		/* request covered the whole layer */
	struct eink_rect area;	/* request area (pre-processing, merge, history) */
	struct eink_rect frame;	/* indexed and driven: the whole layer for the clean and HD paths */
};

struct eink_hist_entry {
	long seq;		/* -1 = free */
	u32 mode;
	int dither;
	struct eink_rect area;
};

struct eink_stock {
	/* buffers (eink_stock_init carves them from one block of eink_stock_bytes(), zeroed) */
	u8 *last;		/* the driver's last image (owned by the caller, shared with the engine) */
	u8 *work;		/* the job's pre-processed image */
	u8 *hist;		/* anti-flicker history, zero at boot */
	u8 *st;			/* 4 bytes per pixel clean state */
	u16 *idx[2];		/* ping-pong index buffers */
	u16 *out;		/* index handed to the frame generator (4-bit codes expanded) */
	s16 *ring[EINK_BANDS];
	s16 *dbuf;		/* dither error buffer */
	u8 *wl;			/* Video: per band the 3 warm-up rows of "last" at the start of the pass */
	const u8 *dmap;		/* type-2 threshold map (EINK_DITHER2_MAP bytes), NULL: type 2 unavailable */
	int cur;		/* index buffer of the last pass */
	int prev_full;		/* last pass covered the whole layer */
	int pc, pwhole, ppause;	/* the pass between eink_stock_pass_begin and _end: index buffer, whole, 5 s flag */
	/* stock globals */
	int last_dither;	/* cc60: dither of the last processed job */
	struct eink_hist_entry h[EINK_HIST];
	u64 fast_until_ms;	/* 3 s window after a 0x10/0x89 job */
	u64 flip_reset_ms;	/* Video: 5 s flip-counter reset timer */
	u32 dc_cnt;		/* clean passes (DC counter) */
	int thr;		/* dc_threadhold */
	struct eink_xrapid_q xq;
	struct eink_du5_q dq;
};

unsigned long eink_stock_bytes(void);
void eink_stock_init(struct eink_stock *s, void *mem, u8 *last);

/* stock rules: request -> job; reads the history / timers, changes the DC counter only */
void eink_stock_plan(struct eink_stock *s, const struct eink_stock_req *r, u32 seq, u64 now_ms,
		     struct eink_stock_job *j);
/* net drives of the clean tables at temperature range ti (before the passes of a clean job): 0 or an error */
int eink_stock_q(struct eink_stock *s, const struct eink_wf *wf, int ti);
/* copy the job area of img (current screen, layer) into work and pre-process it (dither, regal); work keeps the
 * pre-processed content of earlier jobs outside the area, as the stock new image */
void eink_stock_prepare(struct eink_stock *s, const struct eink_stock_job *j, const u8 *img);
/* next pass of j: per-pixel index (returned: EINK_LW x EINK_LH u16 for the frame generator) and last */
const u16 *eink_stock_pass(struct eink_stock *s, struct eink_stock_job *j, u64 now_ms);
/* the same in parts, as the stock driver's band threads: _begin returns the number of bands n; then
 * eink_stock_pass_band for k = 0..n-1, in any order or in parallel (the bands touch disjoint rows; the Video
 * warm-up rows come from the snapshot _begin takes); then _end */
int eink_stock_pass_begin(struct eink_stock *s, struct eink_stock_job *j, u64 now_ms);
void eink_stock_pass_band(struct eink_stock *s, const struct eink_stock_job *j, int k);
const u16 *eink_stock_pass_end(struct eink_stock *s, struct eink_stock_job *j);
/* table of job j: file slot (*slot >= 0, *built = -1) or built kind (*built >= 0, source slot in *slot) */
int eink_stock_table(const struct eink_stock_job *j, int *slot, int *built);
/* the newer job takes over the older one's remaining passes (try_to_merge_image) */
int eink_stock_merge(const struct eink_stock_job *older, const struct eink_stock_job *newer);
/* after a pass was shown: history (backup_update_meta), last dither, fast window */
void eink_stock_done(struct eink_stock *s, const struct eink_stock_job *j, u64 now_ms);
/* an update of area drawn without the engine (img = its target): keeps the engine's new image complete */
void eink_stock_external(struct eink_stock *s, const u8 *img, const struct eink_rect *area);

#endif
