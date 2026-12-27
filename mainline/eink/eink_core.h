/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Portable e-ink engine core for the Bigme B6 (docs/eink-engine.md, step E1): waveform parser, mode map,
 * temperature range, control-line template, per-pixel index / last image and waveform frame generation.
 * No kernel or libc dependencies beyond fixed-width types and memset/memcpy, so the same file builds into the
 * kernel driver and into the host test harness, which checks it byte for byte against tools/eink_frames.py
 * (itself byte-exact against the stock captures).
 *
 * Coordinates: the driver layer (landscape) LW x LH, row = DSI data line, column = pixel along the line
 * (docs/eink-driver.md, frame model). The portrait screen maps to it with eink_screen_to_layer().
 */
#ifndef EINK_CORE_H
#define EINK_CORE_H

#ifdef __KERNEL__
#include <linux/types.h>
#else
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#endif

#define EINK_LW		1448	/* layer width (pixels per data line) */
#define EINK_LH		1072	/* layer height (data lines) */
#define EINK_READ_W	1472	/* pixels the stock decoder emits per line (368 clocks) */
#define EINK_FW		432	/* DSI frame: clocks per line (lsl + lbl + ldl + lel) */
#define EINK_FH		1089	/* DSI frame: lines (fsl + fbl + fdl + fel) */
#define EINK_FRAME_SIZE	(EINK_FW * EINK_FH * 3)
#define EINK_TAB	1024	/* drive values per waveform frame: index old5 << 5 | new5 */

/* DT /eink timing (stock DT, analysis/boot_a-dtb.dts) */
struct eink_timing {
	int lsl, lbl, ldl, lel, gdck_sta, lgonl, fsl, fbl, fdl, fel;
};
extern const struct eink_timing eink_b6_timing;

/* waveform slots, in file order (tools/awf_dump.py SLOTS) */
enum eink_slot {
	EINK_INIT, EINK_GC16, EINK_GC4, EINK_DU, EINK_A2, EINK_GC16_LOCAL, EINK_GC4_LOCAL, EINK_A2_IN,
	EINK_A2_OUT, EINK_GL16, EINK_GLR16, EINK_GLD16, EINK_GCC16, EINK_GCCU16, EINK_NSLOTS
};

struct eink_wf {
	const u8 *p;		/* plain payload (MTK partition header stripped) */
	u32 len;
	u8 version;
	int ntemps;
	u8 temps[32];		/* temperature breakpoints, deg C */
	u32 block[EINK_NSLOTS];	/* block offsets, 0 = slot absent */
};

struct eink_rect {
	int l, t, r, b;		/* inclusive, layer coordinates */
};

/* error codes (negative), kernel-compatible values */
#define EINK_EINVAL	(-22)
#define EINK_ENOENT	(-2)
#define EINK_EOPNOTSUPP	(-95)

/* Parse a waveform partition / .awf file. Obfuscated files (version byte not 4/5) are refused. */
int eink_wf_parse(struct eink_wf *wf, const u8 *data, u32 len);
/* Table of slot at temperature range ti: *frames -> nframes x 1024 drive values. 0 or a negative error. */
int eink_wf_table(const struct eink_wf *wf, int slot, int ti, const u8 **frames, int *nframes);
/* Every drive value of every table must be 0..2 (3 and above are not valid drives): 0 or EINK_EINVAL. */
int eink_wf_check(const struct eink_wf *wf);
/*
 * The waveform was made for this panel type: its file name (payload 0x01.., NUL-terminated) contains panel.
 * Timing, bridge table and power sequence of the kernel belong to one panel type. 0 or EINK_EINVAL.
 */
int eink_wf_panel(const struct eink_wf *wf, const char *panel);
/* Stock temperature rule: clamp to 1..48 C, range i with breakpoint i < t <= breakpoint i+1, at most 13. */
int eink_temp_range(const struct eink_wf *wf, int temp_c);
/* Bigme / einkd mode code -> slot (docs/eink-engine.md): HD falls back to GC16, A2 from the file, 0x11 refused. */
int eink_mode_slot(u32 mode);

/* Control-line template, one byte per clock (EINK_FW x EINK_FH), as init_eink_ctrl_data_std builds it. */
void eink_template(const struct eink_timing *t, u8 *ctrl);
/* Driver alignment of an update area: left & ~7, right | 7 (clamped to the layer). */
struct eink_rect eink_align(struct eink_rect a);
int eink_rect_valid(const struct eink_rect *a);

/*
 * Per-pixel index for one update inside the (aligned) area: idx = (last >> 3) << 5 | new >> 3, then
 * last = new & 0xf0 (the driver keeps 16 levels). idx and last are EINK_LW x EINK_LH; img is the new layer
 * image (8-bit grey). Pixels outside the area are not touched.
 */
void eink_index(u16 *idx, u8 *last, const u8 *img, const struct eink_rect *area);

/*
 * One DSI frame (EINK_FRAME_SIZE bytes) for waveform frame tab (1024 drive values): byte 0 = 0, byte 1 =
 * drive, 4 px per clock MSB first, byte 2 = ctrl. area = NULL for the full screen; pixels outside the aligned
 * area get drive 0. Full-width updates read 1472 px per line at stride 1448 (the 24 pad pixels are the next
 * row's first 24; last row: 0), partial ones have pad 0 (stock behaviour, frame model).
 */
void eink_frame(u8 *out, const u8 *ctrl, const u8 *tab, const u16 *idx, const struct eink_rect *area);

/*
 * Fast path, same output as eink_frame(): eink_frame_init() once per scanout buffer (byte 0 = 0, byte 1 = 0,
 * byte 2 = ctrl), then per waveform frame eink_frame_rows() for layer rows [r0, r1) (split across threads by
 * row range). It rewrites every drive byte of those rows, so no clearing is needed between frames or areas.
 */
void eink_frame_init(u8 *out, const u8 *ctrl);
void eink_frame_rows(u8 *out, const u8 *tab, const u16 *idx, const struct eink_rect *area, int r0, int r1);

/*
 * Layer rows of a frame in which a drive byte can be set (t > b: none). A small area needs only these rows built and
 * copied, as long as each buffer's own rows are remembered: rows of its previous content are cleared by building or
 * copying the union of both.
 */
struct eink_rows {
	int t, b;
};
#define EINK_ROWS_NONE	((struct eink_rows){ EINK_LH, -1 })
struct eink_rows eink_area_rows(const struct eink_rect *area);	/* + the row above: its pad clocks */
struct eink_rows eink_rows_union(struct eink_rows a, struct eink_rows b);
unsigned long eink_rows_off(struct eink_rows r);	/* their bytes in a frame, whole lines */
unsigned long eink_rows_len(struct eink_rows r);

/* Portrait screen (EINK_LH wide x EINK_LW high) -> layer: screen (cx, cy) = layer (cy, EINK_LH - 1 - cx). */
void eink_screen_to_layer(u8 *layer, const u8 *screen);
struct eink_rect eink_screen_rect_to_layer(struct eink_rect s);

/* FNV-1a 64 (checks, as b6play / eink_frames.py); _add continues a hash (start with EINK_FNV_INIT) */
#define EINK_FNV_INIT	0xcbf29ce484222325ULL
unsigned long long eink_fnv64(const u8 *p, unsigned long n);
unsigned long long eink_fnv64_add(unsigned long long h, const u8 *p, unsigned long n);

#endif
