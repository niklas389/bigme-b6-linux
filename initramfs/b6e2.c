// SPDX-License-Identifier: GPL-2.0-only
/*
 * b6e2: E2a test client for the e-ink engine (docs/m4-display-safety.md "E2 review and plan", step E2a).
 * Rails stay off in E2a: the engine's power calls are a stub; this tool refuses to run when the engine reports a
 * real power path ("power on" in b6eink/state) or /dev/b6-epd-pmic exists.
 *
 * It drives the e-ink CRTC only through the atomic KMS UAPI (as einkd will): modeset with a white R8 buffer,
 * then a fixed script of updates with FB_DAMAGE_CLIPS and the plane properties "eink waveform" / "eink full
 * refresh", an XRGB8888 buffer, fault injection (b6eink/fault), a CRTC disable during an update and the
 * re-enable, and atomic TEST_ONLY checks that must be refused. For every update it keeps its own model of the
 * engine (same rules, same portable core eink_core.c, which test_eink_core.py checks against tools/eink_frames.py)
 * and compares b6eink/last: waveform, forced flag, area, range, frame count, FNV of all frames, status, timing.
 *
 *   b6e2 [run]               E2a: the script on /dev/dri/card0 (power-stub builds only); exit 0 = all passed
 *   b6e2 model TEMP          the script's expected updates without KMS (host self-test)
 *   b6e2 steps STEP...       E2b (rails on, the owner watching): one update per step in one process; before every
 *                            step after the first it waits for the file B6E2_GO (/tmp/b6e2.go, deleted when
 *                            taken), after the last one for a final go, then exits (the CRTC is disabled with the
 *                            frame buffer). Steps: init white ramp (full screen; the first step must be one of
 *                            them), square unsquare (DU, 200 x 200 black square in the centre / back to white),
 *                            text textr (GL16 / GLR16, text-like pattern in the lower part). Refuses a fault-
 *                            injection build, a stub build and /dev/b6-epd-pmic. Per step: report vs model, rails
 *                            not tripped, PG reached, PMIC INT1/INT2 without fault bits (driver sysfs, read only).
 *   b6e2 stepmodel TEMP STEP...  the steps' expected updates without KMS (host self-test)
 * Env: B6E2_WF waveform (/lib/firmware/b6/waveform.bin), B6E2_DBG (/sys/kernel/debug/b6eink), B6E2_GO,
 *      B6E2_PMIC (/sys/bus/i2c/devices/1-0068/registers).
 */
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "eink_core.h"

#define SW	EINK_LH		/* screen width 1072 */
#define SH	EINK_LW		/* screen height 1448 */
#define PIX	((size_t)EINK_LW * EINK_LH)
#define INIT_RANGE 13
#define FRAME_US 12130

enum { WF_AUTO, WF_GC16, WF_DU, WF_INIT, WF_GL16, WF_GLR16, WF_N };
static const char *const wf_name[WF_N] = { "auto", "gc16", "du", "init", "gl16", "glr16" };
static const int wf_slot[WF_N] = { -1, EINK_GC16, EINK_DU, EINK_INIT, EINK_GL16, EINK_GLR16 };

static const char *dbg;
static struct eink_wf wf;
static u8 *wfdata, *ctrl, *frame;
static int fails;

#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static const char *env(const char *k, const char *d)
{
	const char *v = getenv(k);

	return v && *v ? v : d;
}

static long long now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

/* ------------------------------------------------------------------ engine model */

static struct {
	u8 *cur, *last;
	u16 *idx;
	int known, unk_valid;
	struct eink_rect unk;
} M;

struct expect {
	int wf, forced, slot, range, n, fail;
	struct eink_rect area;
	unsigned long long fnv;
};

static struct eink_rect runion(struct eink_rect a, struct eink_rect b)
{
	return (struct eink_rect){ a.l < b.l ? a.l : b.l, a.t < b.t ? a.t : b.t, a.r > b.r ? a.r : b.r,
				   a.b > b.b ? a.b : b.b };
}

static int overlap(struct eink_rect a, struct eink_rect b)
{
	return a.l <= b.r && b.l <= a.r && a.t <= b.b && b.t <= a.b;
}

static int area_bw(struct eink_rect a)
{
	a = eink_align(a);
	for (int y = a.t; y <= a.b; y++)
		for (int x = a.l; x <= a.r; x++) {
			size_t i = (size_t)y * EINK_LW + x;
			u8 n = M.cur[i], l = M.last[i];

			if ((n >= 0x10 && n < 0xf0) || (l != 0x00 && l != 0xf0))
				return 0;
		}
	return 1;
}

/* screen image (portrait, 8 bit) rectangle [x1,x2) x [y1,y2) into the model's cur */
static void model_copy(const u8 *screen, int x1, int y1, int x2, int y2)
{
	for (int cy = y1; cy < y2; cy++)
		for (int cx = x1; cx < x2; cx++)
			M.cur[(size_t)(EINK_LH - 1 - cx) * EINK_LW + cy] = screen[(size_t)cy * SW + cx];
}

/* one update as the engine does it; fail = the update will be aborted (fault injection) */
static struct expect model_update(struct eink_rect area, int w, int full, int temp, int fail)
{
	struct expect x = { .wf = w, .fail = fail };
	const u8 *tabs;

	if (!M.known) {
		x.wf = WF_INIT;
		x.forced = 1;
	}
	if (full || x.wf == WF_INIT)
		area = (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 };
	if (M.unk_valid && overlap(area, M.unk) && x.wf != WF_INIT) {
		area = runion(area, M.unk);
		x.wf = WF_GC16;
		x.forced = 1;
	}
	if (x.wf == WF_AUTO)
		x.wf = area_bw(area) ? WF_DU : WF_GC16;
	x.slot = wf_slot[x.wf];
	x.range = x.wf == WF_INIT ? INIT_RANGE : eink_temp_range(&wf, temp);
	x.area = area;
	if (eink_wf_table(&wf, x.slot, x.range, &tabs, &x.n)) {
		x.n = -1;
		return x;
	}
	eink_index(M.idx, M.last, M.cur, &area);
	x.fnv = EINK_FNV_INIT;
	eink_frame_init(frame, ctrl);
	for (int f = 0; f < x.n; f++) {
		eink_frame_rows(frame, tabs + (size_t)f * EINK_TAB, M.idx, &area, 0, EINK_LH);
		x.fnv = eink_fnv64_add(x.fnv, frame, EINK_FRAME_SIZE);
	}
	if (fail) {
		M.unk = M.unk_valid ? runion(M.unk, area) : area;
		M.unk_valid = 1;
	} else {
		M.known = 1;
		if (M.unk_valid && area.l <= M.unk.l && area.r >= M.unk.r && area.t <= M.unk.t && area.b >= M.unk.b)
			M.unk_valid = 0;
	}
	return x;
}

/* ------------------------------------------------------------------ KMS */

static int drm = -1;
static uint32_t crtc_id, conn_id, plane_id, mode_blob;
static struct drm_mode_modeinfo mode;
static struct { uint32_t active, mode_id, crtc_id, fb, pcrtc, sx, sy, sw, sh, cx, cy, cw, ch, damage, wf, full; } P;

struct buf {
	uint32_t handle, fb, pitch, bpp;
	uint8_t *map;
	uint64_t size;
};
static struct buf b8, b32;
static u8 *screen;	/* the 8-bit image the engine should see (R8, or Y of XRGB) */

static int xioctl(unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(drm, req, arg);
	while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r;
}

static uint32_t prop_id(uint32_t obj, uint32_t type, const char *name)
{
	struct drm_mode_obj_get_properties op = { .obj_id = obj, .obj_type = type };
	uint32_t ids[64];
	uint64_t vals[64];

	if (xioctl(DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op) || op.count_props > 64)
		return 0;
	op.props_ptr = (uintptr_t)ids;
	op.prop_values_ptr = (uintptr_t)vals;
	if (xioctl(DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op))
		return 0;
	for (uint32_t i = 0; i < op.count_props; i++) {
		struct drm_mode_get_property gp = { .prop_id = ids[i] };

		if (!xioctl(DRM_IOCTL_MODE_GETPROPERTY, &gp) && !strcmp(gp.name, name))
			return ids[i];
	}
	printf("FAIL: property \"%s\" missing on object %u\n", name, obj);
	fails++;
	return 0;
}

static int make_buf(struct buf *b, uint32_t bpp, uint32_t fourcc)
{
	struct drm_mode_create_dumb cd = { .width = SW, .height = SH, .bpp = bpp };
	struct drm_mode_map_dumb md = { 0 };
	struct drm_mode_fb_cmd2 fb = { .width = SW, .height = SH, .pixel_format = fourcc };

	if (xioctl(DRM_IOCTL_MODE_CREATE_DUMB, &cd))
		return -1;
	md.handle = cd.handle;
	if (xioctl(DRM_IOCTL_MODE_MAP_DUMB, &md))
		return -1;
	b->map = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm, md.offset);
	if (b->map == MAP_FAILED)
		return -1;
	b->handle = cd.handle;
	b->pitch = cd.pitch;
	b->size = cd.size;
	b->bpp = bpp;
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(DRM_IOCTL_MODE_ADDFB2, &fb))
		return -1;
	b->fb = fb.fb_id;
	return 0;
}

static int kms_init(void)
{
	struct drm_set_client_cap cap = { DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1 };
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8];
	struct drm_mode_get_plane_res pr = { 0 };
	uint32_t planes[16];
	struct drm_mode_create_blob blob = { 0 };

	drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	if (drm < 0 || xioctl(DRM_IOCTL_SET_CLIENT_CAP, &cap))
		return -1;
	cap.capability = DRM_CLIENT_CAP_ATOMIC;
	if (xioctl(DRM_IOCTL_SET_CLIENT_CAP, &cap))
		return -1;
	if (xioctl(DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors < 1 || res.count_connectors > 8)
		return -1;
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.count_fbs = res.count_encoders = 0;
	if (xioctl(DRM_IOCTL_MODE_GETRESOURCES, &res))
		return -1;
	crtc_id = crtcs[0];			/* the e-ink CRTC is CRTC 0 */
	for (uint32_t i = 0; i < res.count_connectors && !conn_id; i++) {
		struct drm_mode_get_connector c = { .connector_id = conns[i] };
		struct drm_mode_modeinfo modes[8];

		if (xioctl(DRM_IOCTL_MODE_GETCONNECTOR, &c) || !c.count_modes || c.count_modes > 8)
			continue;
		c.modes_ptr = (uintptr_t)modes;
		c.count_props = c.count_encoders = 0;
		if (xioctl(DRM_IOCTL_MODE_GETCONNECTOR, &c))
			continue;
		for (uint32_t m = 0; m < c.count_modes; m++)
			if (modes[m].hdisplay == SW && modes[m].vdisplay == SH) {
				mode = modes[m];
				conn_id = conns[i];
			}
	}
	if (!conn_id) {
		printf("FAIL: no connector with the logical mode %dx%d\n", SW, SH);
		return -1;
	}
	if (xioctl(DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) || !pr.count_planes || pr.count_planes > 16)
		return -1;
	pr.plane_id_ptr = (uintptr_t)planes;
	if (xioctl(DRM_IOCTL_MODE_GETPLANERESOURCES, &pr))
		return -1;
	for (uint32_t i = 0; i < pr.count_planes && !plane_id; i++) {
		struct drm_mode_get_plane gp = { .plane_id = planes[i] };

		if (!xioctl(DRM_IOCTL_MODE_GETPLANE, &gp) && (gp.possible_crtcs & 1))
			plane_id = planes[i];
	}
	if (!plane_id)
		return -1;
	P.active = prop_id(crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE");
	P.mode_id = prop_id(crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID");
	P.crtc_id = prop_id(conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
	P.fb = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "FB_ID");
	P.pcrtc = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
	P.sx = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_X");
	P.sy = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_Y");
	P.sw = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_W");
	P.sh = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "SRC_H");
	P.cx = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_X");
	P.cy = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_Y");
	P.cw = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_W");
	P.ch = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "CRTC_H");
	P.damage = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "FB_DAMAGE_CLIPS");
	P.wf = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "eink waveform");
	P.full = prop_id(plane_id, DRM_MODE_OBJECT_PLANE, "eink full refresh");
	if (fails)
		return -1;
	blob.data = (uintptr_t)&mode;
	blob.length = sizeof(mode);
	if (xioctl(DRM_IOCTL_MODE_CREATEPROPBLOB, &blob))
		return -1;
	mode_blob = blob.blob_id;
	if (make_buf(&b8, 8, DRM_FORMAT_R8) || make_buf(&b32, 32, DRM_FORMAT_XRGB8888))
		return -1;
	printf("kms: crtc %u connector %u plane %u mode %ux%u %u kHz %u Hz\n", crtc_id, conn_id, plane_id,
	       mode.hdisplay, mode.vdisplay, mode.clock, mode.vrefresh);
	return 0;
}

/* one atomic commit; modeset: 1 = enable with the mode, -1 = disable; clip NULL = no damage clips */
struct commit {
	int modeset, wf, full, test_only, nonblock;
	struct buf *b;
	const struct drm_mode_rect *clip;
	uint32_t crtc_w;
};

static int commit(const struct commit *c)
{
	uint32_t objs[3], cnt[3], props[24], no = 0, np = 0;
	uint64_t vals[24];
	struct drm_mode_atomic a = { 0 };
	uint32_t dblob = 0;
	int r;

#define ADD(obj, p, v) do { props[np] = (p); vals[np] = (v); np++; cnt[no - 1]++; } while (0)
#define OBJ(o) do { objs[no] = (o); cnt[no] = 0; no++; } while (0)
	if (c->clip) {
		struct drm_mode_create_blob blob = { .data = (uintptr_t)c->clip, .length = sizeof(*c->clip) };

		if (xioctl(DRM_IOCTL_MODE_CREATEPROPBLOB, &blob))
			return -errno;
		dblob = blob.blob_id;
	}
	if (c->modeset) {
		OBJ(crtc_id);
		ADD(crtc_id, P.active, c->modeset > 0);
		ADD(crtc_id, P.mode_id, c->modeset > 0 ? mode_blob : 0);
		OBJ(conn_id);
		ADD(conn_id, P.crtc_id, c->modeset > 0 ? crtc_id : 0);
	}
	if (c->modeset >= 0) {
		OBJ(plane_id);
		ADD(plane_id, P.fb, c->b->fb);
		ADD(plane_id, P.pcrtc, crtc_id);
		ADD(plane_id, P.sx, 0);
		ADD(plane_id, P.sy, 0);
		ADD(plane_id, P.sw, (uint64_t)SW << 16);
		ADD(plane_id, P.sh, (uint64_t)SH << 16);
		ADD(plane_id, P.cx, 0);
		ADD(plane_id, P.cy, 0);
		ADD(plane_id, P.cw, c->crtc_w ? c->crtc_w : SW);
		ADD(plane_id, P.ch, SH);
		ADD(plane_id, P.damage, dblob);
		ADD(plane_id, P.wf, (uint64_t)c->wf);
		ADD(plane_id, P.full, c->full);
	} else {
		OBJ(plane_id);
		ADD(plane_id, P.fb, 0);
		ADD(plane_id, P.pcrtc, 0);
	}
	a.flags = (c->modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0) | (c->test_only ? DRM_MODE_ATOMIC_TEST_ONLY : 0) |
		  (c->nonblock ? DRM_MODE_ATOMIC_NONBLOCK : 0);
	a.count_objs = no;
	a.objs_ptr = (uintptr_t)objs;
	a.count_props_ptr = (uintptr_t)cnt;
	a.props_ptr = (uintptr_t)props;
	a.prop_values_ptr = (uintptr_t)vals;
	r = xioctl(DRM_IOCTL_MODE_ATOMIC, &a) ? -errno : 0;
	if (dblob) {
		struct drm_mode_destroy_blob d = { dblob };

		xioctl(DRM_IOCTL_MODE_DESTROYPROPBLOB, &d);
	}
	return r;
#undef ADD
#undef OBJ
}

/* ------------------------------------------------------------------ debugfs */

static int slurp(const char *name, char *b, size_t n)
{
	char p[256];
	int fd, len;

	snprintf(p, sizeof(p), "%s/%s", dbg, name);
	fd = open(p, O_RDONLY);
	if (fd < 0)
		return -1;
	len = read(fd, b, n - 1);
	close(fd);
	if (len < 0)
		return -1;
	b[len] = 0;
	return len;
}

static int put(const char *name, const char *v)
{
	char p[256];
	int fd, r;

	snprintf(p, sizeof(p), "%s/%s", dbg, name);
	fd = open(p, O_WRONLY);
	if (fd < 0)
		return -1;
	r = write(fd, v, strlen(v)) == (ssize_t)strlen(v) ? 0 : -1;
	close(fd);
	return r;
}

/* value of "key" (at line start or after a space), idx-th number after it */
static int field(const char *res, const char *key, int idx, long long *v)
{
	char k[48];
	const char *p;

	snprintf(k, sizeof(k), "\n%s ", key);
	p = strncmp(res, k + 1, strlen(k + 1)) ? strstr(res, k) : res - 1;
	if (!p) {
		snprintf(k, sizeof(k), " %s ", key);
		p = strstr(res, k);
	}
	if (!p)
		return -1;
	p += strlen(k);
	for (int i = 0; i <= idx; i++) {
		char *e;

		*v = strtoll(p, &e, 0);
		if (e == p)
			return -1;
		p = e;
	}
	return 0;
}

static long long getf(const char *res, const char *key, int idx)
{
	long long v = -999999;

	field(res, key, idx, &v);
	return v;
}

/* wait until update seq is finished (seq reached, not busy, nothing pending); 0 or -1 */
static int wait_seq(long long seq, int ms)
{
	char st[256];
	long long t0 = now_us();

	while (now_us() - t0 < ms * 1000LL) {
		if (slurp("state", st, sizeof(st)) > 0 && getf(st, "seq", 0) >= seq && getf(st, "busy", 0) == 0 &&
		    getf(st, "pending", 0) == 0)
			return 0;
		usleep(2000);
	}
	return -1;
}

static long long cur_seq(void)
{
	char st[256];

	return slurp("state", st, sizeof(st)) > 0 ? getf(st, "seq", 0) : -1;
}

/* ------------------------------------------------------------------ drawing (screen coordinates) */

static void draw(struct buf *b, int x1, int y1, int x2, int y2, int kind)
{
	for (int y = y1; y < y2; y++)
		for (int x = x1; x < x2; x++) {
			u8 v;

			switch (kind) {
			case 0: v = 0xff; break;					/* white */
			case 1: v = 0x00; break;					/* black */
			case 2: v = (u8)(((x - x1) * 16 / (x2 - x1)) * 17); break;	/* 16-step ramp */
			case 4: v = (u8)((y * 16 / SH) * 17); break;			/* 16 bands top to bottom */
			case 5: case 6: {						/* text-like, black on white */
				unsigned int cx = (unsigned int)x / 14, cy = (unsigned int)y / 24, gx = x % 14, gy = y % 24;
				unsigned int h = (cx * 2654435761u) ^ (cy * 40503u) ^ (kind == 6 ? 0x9e37u : 0);

				h ^= h >> 13;
				v = gx >= 2 && gx < 12 && gy >= 4 && gy < 20 && (h % 7) &&
				    ((h >> ((gx - 2) / 2 + 5 * ((gy - 4) / 4))) & 1) ? 0x00 : 0xff;
				break;
			}
			default: v = (u8)((x * 7 + y * 3) & 0xff); break;		/* 8-bit noise */
			}
			if (b->bpp == 8) {
				b->map[(size_t)y * b->pitch + x] = v;
				screen[(size_t)y * SW + x] = v;
			} else {
				/* colour pixel whose luma (76 R + 150 G + 29 B) >> 8 the engine computes */
				u8 r = v, g = (u8)(255 - v), bl = (u8)(v ^ 0x5a), *p = b->map + (size_t)y * b->pitch + x * 4;

				p[0] = bl;
				p[1] = g;
				p[2] = r;
				p[3] = 0;
				screen[(size_t)y * SW + x] = (u8)((76 * r + 150 * g + 29 * bl) >> 8);
			}
		}
}

/* ------------------------------------------------------------------ the script */

struct step {
	const char *name;
	int x1, y1, x2, y2;	/* drawn rectangle (screen) */
	int kind;		/* drawing */
	int wf, full, clip;	/* clip: damage clip = drawn rectangle; else no clips (whole plane) */
	int xrgb;		/* switch to the XRGB8888 buffer (it is redrawn fully first) */
	const char *fault;	/* b6eink/fault command before the commit */
	int disable_ms;		/* > 0: commit nonblocking, disable the CRTC after this many ms, re-enable */
};

static const struct step script[] = {
	{ "modeset: first update is INIT", 0, 0, SW, SH, 0, WF_AUTO, 0, 0, 0, NULL, 0 },
	{ "gc16 ramp", 100, 200, 700, 900, 2, WF_GC16, 0, 1, 0, NULL, 0 },
	{ "auto black on white -> du", 300, 1000, 500, 1100, 1, WF_AUTO, 0, 1, 0, NULL, 0 },
	{ "auto ramp -> gc16", 600, 1100, 1000, 1400, 2, WF_AUTO, 0, 1, 0, NULL, 0 },
	{ "gl16 noise", 50, 50, 250, 150, 3, WF_GL16, 0, 1, 0, NULL, 0 },
	{ "glr16 noise", 800, 40, 1060, 180, 3, WF_GLR16, 0, 1, 0, NULL, 0 },
	{ "du explicit", 10, 1200, 90, 1440, 1, WF_DU, 0, 1, 0, NULL, 0 },
	{ "full refresh gc16", 400, 400, 410, 410, 0, WF_GC16, 1, 1, 0, NULL, 0 },
	{ "xrgb8888 whole plane auto", 0, 0, SW, SH, 3, WF_AUTO, 0, 0, 1, NULL, 0 },
	{ "fault: copy skipped -> underrun", 200, 300, 600, 600, 2, WF_GC16, 0, 1, 1, "skip_copy 5", 0 },
	{ "after underrun: du forced gc16", 500, 500, 700, 700, 1, WF_DU, 0, 1, 1, NULL, 0 },
	{ "fault: vblanks stalled -> watchdog", 100, 900, 300, 1100, 2, WF_GC16, 0, 1, 1, "stall_ms 100", 0 },
	{ "after watchdog: auto forced gc16", 150, 950, 200, 1000, 0, WF_AUTO, 0, 1, 1, NULL, 0 },
	{ "disable during update", 700, 200, 1000, 500, 2, WF_GC16, 0, 1, 1, NULL, 120 },
};

static int skip_fnv;	/* E2b, first step of a later process: the engine's previous image is not modelled */

static int report_check(const char *name, const struct expect *x, int temp_from_report)
{
	char rep[1200], exp_wf[48];
	long long v;
	unsigned long long fnv = 0;
	const char *p;
	int ok = 1, f0 = fails;

	if (slurp("last", rep, sizeof(rep)) < 0) {
		CHECK(0, "%s: no report", name);
		return -1;
	}
	snprintf(exp_wf, sizeof(exp_wf), "\nwaveform %s%s slot", wf_name[x->wf], x->forced ? " (forced)" : "");
	CHECK(strstr(rep, exp_wf), "%s: waveform, expected \"%s\"", name, exp_wf + 1);
	CHECK(getf(rep, "area", 0) == x->area.l && getf(rep, "area", 1) == x->area.t &&
	      getf(rep, "area", 2) == x->area.r && getf(rep, "area", 3) == x->area.b,
	      "%s: area, expected %d %d %d %d", name, x->area.l, x->area.t, x->area.r, x->area.b);
	CHECK(getf(rep, "range", 0) == x->range, "%s: range %lld, expected %d (temp %d)", name, getf(rep, "range", 0),
	      x->range, temp_from_report);
	CHECK(getf(rep, "frames", 0) == x->n, "%s: frames %lld, expected %d", name, getf(rep, "frames", 0), x->n);
	p = strstr(rep, " fnv ");
	if (p)
		fnv = strtoull(p + 5, NULL, 16);
	if (skip_fnv)
		printf("     fnv %016llx not compared (previous image from an earlier process)\n", fnv);
	else
		CHECK(fnv == x->fnv, "%s: fnv %016llx, expected %016llx", name, fnv, x->fnv);
	if (x->fail) {
		CHECK(strstr(rep, "\nstatus fail"), "%s: expected status fail", name);
	} else {
		CHECK(strstr(rep, "\nstatus ok"), "%s: status not ok", name);
		CHECK(getf(rep, "latched", 0) == x->n + 1, "%s: latched %lld", name, getf(rep, "latched", 0));
		CHECK(getf(rep, "underruns", 0) == 0, "%s: underruns", name);
		v = getf(rep, "interval_us", 0);
		CHECK(v >= FRAME_US - 600 && getf(rep, "interval_us", 1) <= FRAME_US + 600,
		      "%s: frame interval %lld..%lld us", name, v, getf(rep, "interval_us", 1));
	}
	ok = fails == f0;
	printf("%s %s\n%s", ok ? "ok  " : "FAIL", name, ok ? "" : rep);
	if (ok) {
		printf("     waveform %s%s area %d %d %d %d range %d frames %d gen_us %lld copy_us_max %lld\n",
		       wf_name[x->wf], x->forced ? " (forced)" : "", x->area.l, x->area.t, x->area.r, x->area.b,
		       x->range, x->n, getf(rep, "gen_us", 0), getf(rep, "copy_us_max", 0));
	}
	return ok ? 0 : -1;
}

static int load(void)
{
	const char *path = env("B6E2_WF", "/lib/firmware/b6/waveform.bin");
	FILE *f = fopen(path, "rb");
	long n;

	if (!f) {
		perror(path);
		return -1;
	}
	fseek(f, 0, SEEK_END);
	n = ftell(f);
	rewind(f);
	wfdata = malloc(n);
	if (!wfdata || fread(wfdata, 1, n, f) != (size_t)n) {
		fclose(f);
		return -1;
	}
	fclose(f);
	if (eink_wf_parse(&wf, wfdata, (u32)n) || eink_wf_check(&wf)) {
		printf("FAIL: waveform %s not valid\n", path);
		return -1;
	}
	ctrl = malloc(EINK_FW * EINK_FH);
	frame = malloc(EINK_FRAME_SIZE);
	M.cur = malloc(PIX);
	M.last = malloc(PIX);
	M.idx = calloc(PIX, sizeof(*M.idx));
	screen = malloc((size_t)SW * SH);
	if (!ctrl || !frame || !M.cur || !M.last || !M.idx || !screen)
		return -1;
	eink_template(&eink_b6_timing, ctrl);
	memset(M.cur, 0xff, PIX);
	memset(M.last, 0xf0, PIX);
	memset(screen, 0xff, (size_t)SW * SH);
	return 0;
}

static struct eink_rect step_area(const struct step *s)
{
	return eink_screen_rect_to_layer((struct eink_rect){ s->x1, s->y1, s->x2 - 1, s->y2 - 1 });
}

/* host self-test: the script's expected updates at a fixed temperature, drawing into a memory R8/XRGB buffer */
static int model_only(int temp)
{
	static struct buf mb8, mb32;

	mb8.bpp = 8;
	mb8.pitch = SW;
	mb8.map = calloc((size_t)SW * SH, 1);
	mb32.bpp = 32;
	mb32.pitch = SW * 4;
	mb32.map = calloc((size_t)SW * SH, 4);
	if (!mb8.map || !mb32.map)
		return 1;
	for (size_t i = 0; i < sizeof(script) / sizeof(script[0]); i++) {
		const struct step *s = &script[i];
		struct buf *b = s->xrgb ? &mb32 : &mb8;
		struct expect x;

		if (s->xrgb && i && !script[i - 1].xrgb)
			draw(b, 0, 0, SW, SH, 3);
		draw(b, s->x1, s->y1, s->x2, s->y2, s->kind);
		model_copy(screen, s->full || !s->clip ? 0 : s->x1, s->full || !s->clip ? 0 : s->y1,
			   s->full || !s->clip ? SW : s->x2, s->full || !s->clip ? SH : s->y2);
		x = model_update(s->full || !s->clip ? (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 } :
			 step_area(s), s->wf, s->full, temp, s->fault != NULL);
		printf("step %zu %s: waveform %s%s area %d %d %d %d range %d frames %d fnv %016llx%s\n", i, s->name,
		       wf_name[x.wf], x.forced ? " (forced)" : "", x.area.l, x.area.t, x.area.r, x.area.b, x.range, x.n,
		       x.fnv, x.fail ? " fail" : "");
	}
	return 0;
}

/* ------------------------------------------------------------------ E2b steps (rails on) */

struct estep {
	const char *name;
	int x1, y1, x2, y2, kind, wf, fullscreen;
	const char *expect;	/* what the owner should see */
};

static const struct estep esteps[] = {
	{ "init", 0, 0, SW, SH, 0, WF_INIT, 1, "INIT flashing, ends white (whole screen)" },
	{ "white", 0, 0, SW, SH, 0, WF_GC16, 1, "GC16 to white (whole screen)" },
	{ "ramp", 0, 0, SW, SH, 4, WF_GC16, 1, "16 grey bands, black at the top to white at the bottom" },
	{ "square", 436, 624, 636, 824, 1, WF_DU, 0, "DU: black 200 x 200 square in the centre, nothing else" },
	{ "unsquare", 436, 624, 636, 824, 0, WF_DU, 0, "DU: the square back to white, nothing else" },
	{ "text", 100, 1080, 972, 1320, 5, WF_GL16, 0, "GL16: text-like black pattern in the lower part" },
	{ "textr", 100, 1080, 972, 1320, 6, WF_GLR16, 0, "GLR16: the pattern changes, same region" },
};

static const struct estep *estep_find(const char *n)
{
	for (size_t i = 0; i < sizeof(esteps) / sizeof(esteps[0]); i++)
		if (!strcmp(esteps[i].name, n))
			return &esteps[i];
	return NULL;
}

static int steps_valid(int n, char **names)
{
	for (int i = 0; i < n; i++) {
		const struct estep *s = estep_find(names[i]);

		if (!s) {
			printf("refused: unknown step %s\n", names[i]);
			return 0;
		}
		if (!i && !s->fullscreen) {
			printf("refused: the first step must be init, white or ramp\n");
			return 0;
		}
	}
	return n > 0;
}

static struct expect estep_model(const struct estep *s, int temp)
{
	struct eink_rect area = eink_screen_rect_to_layer((struct eink_rect){ s->x1, s->y1, s->x2 - 1, s->y2 - 1 });

	model_copy(screen, s->x1, s->y1, s->x2, s->y2);
	return model_update(area, s->wf, 0, temp, 0);
}

static int stepmodel(int temp, int n, char **names)
{
	static struct buf mb8;

	if (!steps_valid(n, names))
		return 2;
	mb8.bpp = 8;
	mb8.pitch = SW;
	mb8.map = calloc((size_t)SW * SH, 1);
	if (!mb8.map)
		return 1;
	for (int i = 0; i < n; i++) {
		const struct estep *s = estep_find(names[i]);
		struct expect x;

		draw(&mb8, s->x1, s->y1, s->x2, s->y2, s->kind);
		x = estep_model(s, temp);
		printf("step %d %s: waveform %s%s area %d %d %d %d range %d frames %d fnv %016llx\n", i, s->name,
		       wf_name[x.wf], x.forced ? " (forced)" : "", x.area.l, x.area.t, x.area.r, x.area.b, x.range, x.n,
		       x.fnv);
	}
	return 0;
}

/* PMIC registers through the driver's read-only sysfs file: INT1 (0x07) / INT2 (0x08), -1 if unreadable */
static int pmic_ints(int *int1, int *int2)
{
	char b[1024], *p;
	const char *path = env("B6E2_PMIC", "/sys/bus/i2c/devices/1-0068/registers");
	int fd = open(path, O_RDONLY), n;

	*int1 = *int2 = -1;
	if (fd < 0)
		return -1;
	n = read(fd, b, sizeof(b) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	b[n] = 0;
	p = strstr(b, "07: ");
	if (p)
		*int1 = (int)strtol(p + 4, NULL, 16);
	p = strstr(b, "08: ");
	if (p)
		*int2 = (int)strtol(p + 4, NULL, 16);
	return *int1 < 0 || *int2 < 0 ? -1 : 0;
}

/* INT1: TSD (bit 6), HOT (5), UVLO (2); INT2: every bit but EOC (0) = undervoltage / VCOM fault */
static int pmic_check(const char *when)
{
	int i1, i2;

	if (pmic_ints(&i1, &i2)) {
		CHECK(0, "%s: PMIC registers not readable", when);
		return -1;
	}
	printf("     PMIC %s: INT1 0x%02x INT2 0x%02x\n", when, i1, i2);
	CHECK(!(i1 & 0x64) && !(i2 & 0xfe), "%s: PMIC fault bits INT1 0x%02x INT2 0x%02x", when, i1, i2);
	return 0;
}

static int wait_go(void)
{
	const char *go = env("B6E2_GO", "/tmp/b6e2.go");
	long long t0 = now_us();

	printf("waiting for %s\n", go);
	while (now_us() - t0 < 1800LL * 1000000) {
		if (!unlink(go))
			return 0;
		usleep(100000);
	}
	printf("no go within 30 min: ending\n");
	return -1;
}

static int run_steps(int n, char **names)
{
	char st[256], rep[1200];
	struct stat sb;

	if (!steps_valid(n, names))
		return 2;
	if (!stat("/dev/b6-epd-pmic", &sb)) {
		printf("refused: /dev/b6-epd-pmic exists (a second power owner)\n");
		return 2;
	}
	if (slurp("state", st, sizeof(st)) < 0 || !strstr(st, "faults 0 power on")) {
		printf("refused: E2b needs the engine with the power path and without fault injection: %s\n", st);
		return 2;
	}
	if (kms_init()) {
		printf("FAIL: KMS init (%s)\n", strerror(errno));
		return 1;
	}
	put("hash", "1");
	unlink(env("B6E2_GO", "/tmp/b6e2.go"));
	/*
	 * A later process in the same boot: the engine knows the panel (no forced INIT). The model takes that over;
	 * the first (full-screen) step's frames depend on an image this process never saw, so its FNV is not
	 * compared; after it, model and engine hold the same image again.
	 */
	if (getf(st, "known", 0) == 1) {
		M.known = 1;
		printf("engine already initialised: first step's FNV not compared\n");
	}
	pmic_check("before");
	for (int i = 0; i < n; i++) {
		const struct estep *s = estep_find(names[i]);
		struct drm_mode_rect clip = { s->x1, s->y1, s->x2, s->y2 };
		struct commit c = { .modeset = !i, .wf = s->wf, .b = &b8, .clip = i ? &clip : NULL };
		long long seq = cur_seq(), pst;
		struct expect x;
		int r, temp;

		if (i && wait_go())
			break;
		printf("step %d %s: expected on the panel: %s\n", i, s->name, s->expect);
		draw(&b8, s->x1, s->y1, s->x2, s->y2, s->kind);
		r = commit(&c);
		CHECK(!r, "%s: commit %d", s->name, r);
		if (r || wait_seq(seq + 1, 5000)) {
			CHECK(0, "%s: update did not finish", s->name);
			break;
		}
		slurp("last", rep, sizeof(rep));
		temp = (int)getf(rep, "temp", 0);
		x = estep_model(s, temp);
		skip_fnv = !i && M.known && strstr(st, "known 1");
		report_check(s->name, &x, temp);
		skip_fnv = 0;
		pst = -1;
		{
			const char *p = strstr(rep, " status 0x");

			if (p)
				pst = strtoll(p + 8, NULL, 16);
		}
		CHECK(pst >= 0 && !(pst & 3) && (pst >> 8) >= 1 && (pst >> 8) <= 100,
		      "%s: power status 0x%llx (bit 0 on, bit 1 tripped, PG polls from bit 8)", s->name, pst);
		printf("     power: %s", strstr(rep, "power window_ms") ? strstr(rep, "power window_ms") : "?\n");
		pmic_check(s->name);
		printf("step %d %s: %s\n", i, s->name, fails ? "FAIL so far" : "done");
		if (fails)
			break;			/* stop at the first failed check: no further rails-on step */
	}
	if (!fails)
		wait_go();
	slurp("state", st, sizeof(st));
	printf("state: %s", st);
	printf("%s: %d failed checks\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;		/* exit: frame buffer removed -> CRTC disabled -> engine powers off */
}

static int run_script(void)
{
	char st[256], rep[1200];
	struct stat sb;
	int first = 1;

	if (!stat("/dev/b6-epd-pmic", &sb)) {
		printf("refused: /dev/b6-epd-pmic exists (a power interface is built in)\n");
		return 2;
	}
	if (slurp("state", st, sizeof(st)) < 0 || !strstr(st, "power stub")) {
		printf("refused: b6eink/state missing or not a power-stub build: %s\n", st);
		return 2;
	}
	if (!strstr(st, "faults 1")) {
		printf("refused: fault injection not built in (b6eink/fault)\n");
		return 2;
	}
	if (kms_init()) {
		printf("FAIL: KMS init (%s)\n", strerror(errno));
		return 1;
	}
	put("hash", "1");
	for (size_t i = 0; i < sizeof(script) / sizeof(script[0]); i++) {
		const struct step *s = &script[i];
		struct buf *b = s->xrgb ? &b32 : &b8;
		struct drm_mode_rect clip = { s->x1, s->y1, s->x2, s->y2 };
		struct commit c = { .modeset = first, .wf = s->wf, .full = s->full, .b = b,
				    .clip = s->clip && !first ? &clip : NULL, .nonblock = s->disable_ms > 0 };
		long long seq = cur_seq(), t0;
		struct expect x;
		int r, temp;

		if (s->xrgb && i && !script[i - 1].xrgb)
			draw(b, 0, 0, SW, SH, 3);	/* whole XRGB buffer defined before its first use */
		draw(b, s->x1, s->y1, s->x2, s->y2, s->kind);
		if (s->fault && put("fault", s->fault)) {
			CHECK(0, "%s: fault \"%s\" not accepted", s->name, s->fault);
			continue;
		}
		t0 = now_us();
		r = commit(&c);
		CHECK(!r, "%s: commit %d", s->name, r);
		if (s->disable_ms > 0) {
			struct commit off = { .modeset = -1 };
			long long td;

			usleep(s->disable_ms * 1000);
			td = now_us();
			r = commit(&off);
			td = now_us() - td;
			CHECK(!r, "%s: disable commit %d", s->name, r);
			slurp("state", st, sizeof(st));
			CHECK(getf(st, "enabled", 0) == 0, "%s: engine still enabled after disable", s->name);
			printf("     disable commit took %lld ms (update ran %lld ms before)\n", td / 1000,
			       (td + now_us() - t0) / 1000 - td / 1000);
		}
		if (wait_seq(seq + 1, 3000)) {
			CHECK(0, "%s: update %lld did not finish", s->name, seq + 1);
			continue;
		}
		slurp("last", rep, sizeof(rep));
		temp = (int)getf(rep, "temp", 0);
		/* the model copies what the engine copied: the clip, or the whole plane */
		if (c.clip && !s->full)
			model_copy(screen, s->x1, s->y1, s->x2, s->y2);
		else
			model_copy(screen, 0, 0, SW, SH);
		x = model_update(c.clip && !s->full ? step_area(s) : (struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 },
				 s->wf, s->full, temp, s->fault != NULL);
		report_check(s->name, &x, temp);
		if (s->fault)
			usleep(200000);		/* an injected vblank stall (100 ms) must be over before the next step */
		if (s->disable_ms > 0) {
			/* re-enable: a modeset commit, no damage clips -> whole plane, auto */
			struct commit on = { .modeset = 1, .wf = WF_AUTO, .b = b };

			seq = cur_seq();
			r = commit(&on);
			CHECK(!r, "re-enable: commit %d", r);
			if (!wait_seq(seq + 1, 3000)) {
				slurp("last", rep, sizeof(rep));
				temp = (int)getf(rep, "temp", 0);
				model_copy(screen, 0, 0, SW, SH);
				x = model_update((struct eink_rect){ 0, 0, EINK_LW - 1, EINK_LH - 1 }, WF_AUTO, 0, temp, 0);
				report_check("re-enable: whole plane", &x, temp);
			} else {
				CHECK(0, "re-enable: no update");
			}
		}
		first = 0;
	}

	/* refused in atomic check (TEST_ONLY): scaled plane, invalid waveform value */
	{
		struct commit bad = { .wf = WF_GC16, .b = &b8, .test_only = 1, .crtc_w = SW - 8 };
		int r = commit(&bad);

		CHECK(r == -EINVAL, "TEST_ONLY scaled plane: %d, expected -EINVAL", r);
		bad.crtc_w = 0;
		bad.wf = 9;
		r = commit(&bad);
		CHECK(r == -EINVAL, "TEST_ONLY waveform 9: %d, expected -EINVAL", r);
		bad.wf = WF_GC16;
		r = commit(&bad);
		CHECK(r == 0, "TEST_ONLY valid commit: %d", r);
		if (fails == 0)
			printf("ok   atomic check refuses a scaled plane and waveform 9\n");
	}
	put("fault", "none");
	slurp("state", st, sizeof(st));
	printf("state: %s", st);
	printf("%s: %d failed checks\n", fails ? "FAIL" : "PASS", fails);
	return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	dbg = env("B6E2_DBG", "/sys/kernel/debug/b6eink");
	if (load())
		return 1;
	if (argc == 3 && !strcmp(argv[1], "model"))
		return model_only(atoi(argv[2]));
	if (argc >= 4 && !strcmp(argv[1], "stepmodel"))
		return stepmodel(atoi(argv[2]), argc - 3, argv + 3);
	if (argc >= 3 && !strcmp(argv[1], "steps"))
		return run_steps(argc - 2, argv + 2);
	if (argc == 1 || (argc == 2 && !strcmp(argv[1], "run")))
		return run_script();
	fprintf(stderr, "usage: b6e2 [run] | b6e2 model TEMP | b6e2 steps STEP... | b6e2 stepmodel TEMP STEP...\n");
	return 2;
}
