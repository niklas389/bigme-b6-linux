/*
 * einkd KMS backend: the mainline e-ink driver (mainline/drivers/mtk_eink.c, docs/eink-engine.md "E3 plan").
 *
 * One R8 dumb buffer in screen coordinates (portrait 1072 x 1448: the driver rotates). An update is one
 * blocking atomic commit with FB_DAMAGE_CLIPS = the rect and the plane property "eink waveform"; the driver
 * copies the damage during the commit, so the buffer may be written again as soon as the ioctl returns.
 * The CRTC is enabled with the first update after start or resume: that commit is a modeset, which damages
 * the whole plane (drm_atomic_helper_check_plane_damage), so it is always sent as a full GC16. After a sleep that
 * lost the update's own mode, dither and area (every wake drew a plain full GC16): on kernels with "eink stock"
 * bit 22 (KMS_STOCK_KEEP, 2026-12-21) the output is enabled by a commit that shows nothing (kms_enable: the panel
 * kept its image and the driver knows it), and the update follows as an ordinary commit. The first commit after
 * einkd's start stays the full GC16: einkd does not know what the panel shows then. Sleep switches
 * the CRTC off; the driver first runs the running and the pending update (drain), then the rails go off.
 * Stock modes: when the plane has "eink stock" (kernels from 2026-12-13), an update with a stock value (Bigme
 * code | dither << 8 | auto clean << 16 | anti-flicker << 17) runs the stock pipeline in the driver (dither, clean
 * passes); 0 = the "eink waveform" path. Every commit sets it, as the property keeps its value.
 * No PMIC or panel timing access: everything goes through the driver.
 */
#ifndef EINKD_KMS_H
#define EINKD_KMS_H
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct kms {
	int fd, active;
	uint32_t crtc, conn, plane, mode_blob, fb, pitch;
	uint8_t *map;
	uint64_t wf[5];                /* enum values of "eink waveform": KWF_GC16, KWF_DU, KWF_GLR16, KWF_GL16, KWF_A2 */
	struct { uint32_t active, mode_id, crtc_id, fb, pcrtc, sx, sy, sw, sh, cx, cy, cw, ch, damage, wf, stock; } P;
	struct drm_mode_modeinfo mode;
	int commits;
	uint64_t stock_max;            /* upper end of "eink stock": tells which request flags the kernel has */
};
#define KMS_STOCK_KEEP (1ull << 22)    /* "eink stock", alone: this commit shows nothing (the enabling commit) */
#define KMS_STOCK_CHANGED (1ull << 23) /* alone, with waveform gc16 or du: only pixels whose value changed are driven */

static int kms_ioctl(struct kms *k, unsigned long req, void *arg)
{
	int r;
	do r = ioctl(k->fd, req, arg);
	while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r;
}

/* property id by name; with enum_names: also the enum values (want[i] = value of enum_names[i]) */
static uint32_t kms_prop(struct kms *k, uint32_t obj, uint32_t type, const char *name,
			 const char *const *enum_names, uint64_t *want, int nwant)
{
	struct drm_mode_obj_get_properties op = { .obj_id = obj, .obj_type = type };
	uint32_t ids[64];
	uint64_t vals[64];
	if (kms_ioctl(k, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op) || op.count_props > 64) return 0;
	op.props_ptr = (uintptr_t)ids;
	op.prop_values_ptr = (uintptr_t)vals;
	if (kms_ioctl(k, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &op)) return 0;
	for (uint32_t i = 0; i < op.count_props; i++) {
		struct drm_mode_get_property gp = { .prop_id = ids[i] };
		if (kms_ioctl(k, DRM_IOCTL_MODE_GETPROPERTY, &gp) || strcmp(gp.name, name)) continue;
		if (!enum_names) return ids[i];
		struct drm_mode_property_enum en[16];
		if (gp.count_enum_blobs > 16) return 0;
		gp.enum_blob_ptr = (uintptr_t)en;
		gp.count_values = 0;
		if (kms_ioctl(k, DRM_IOCTL_MODE_GETPROPERTY, &gp)) return 0;
		for (int w = 0; w < nwant; w++) {
			uint32_t e = 0;
			while (e < gp.count_enum_blobs && strcmp(en[e].name, enum_names[w])) e++;
			if (e == gp.count_enum_blobs) return 0;
			want[w] = en[e].value;
		}
		return ids[i];
	}
	return 0;
}

/* Upper end of a range property (0: no property, not a range). */
static uint64_t kms_prop_max(struct kms *k, uint32_t id)
{
	uint64_t v[2] = { 0, 0 };
	struct drm_mode_get_property gp = { .prop_id = id };
	if (!id || kms_ioctl(k, DRM_IOCTL_MODE_GETPROPERTY, &gp) || gp.count_values != 2) return 0;
	gp.values_ptr = (uintptr_t)v;
	gp.count_enum_blobs = 0;
	if (kms_ioctl(k, DRM_IOCTL_MODE_GETPROPERTY, &gp)) return 0;
	return v[1];
}

/* 0: ready; 1: no e-ink KMS device here (use the stock backend); -1: error (message printed) */
static int kms_open(struct kms *k, const char *path, int w, int h)
{
	memset(k, 0, sizeof *k);
	if ((k->fd = open(path, O_RDWR | O_CLOEXEC)) < 0) return 1;
	struct drm_set_client_cap cap = { DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1 };
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8], planes[16];
	struct drm_mode_get_plane_res pr = { 0 };
	if (kms_ioctl(k, DRM_IOCTL_SET_CLIENT_CAP, &cap)) goto no;
	cap.capability = DRM_CLIENT_CAP_ATOMIC;
	if (kms_ioctl(k, DRM_IOCTL_SET_CLIENT_CAP, &cap)) goto no;
	if (kms_ioctl(k, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors < 1 || res.count_connectors > 8) goto no;
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.count_fbs = res.count_encoders = 0;
	if (kms_ioctl(k, DRM_IOCTL_MODE_GETRESOURCES, &res)) goto no;
	k->crtc = crtcs[0];            /* the e-ink CRTC is CRTC 0 */
	if (kms_ioctl(k, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) || !pr.count_planes || pr.count_planes > 16) goto no;
	pr.plane_id_ptr = (uintptr_t)planes;
	if (kms_ioctl(k, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) goto no;
	static const char *const wf_names[4] = { "gc16", "du", "glr16", "gl16" };
	for (uint32_t i = 0; i < pr.count_planes && !k->plane; i++) {
		struct drm_mode_get_plane gp = { .plane_id = planes[i] };
		if (!kms_ioctl(k, DRM_IOCTL_MODE_GETPLANE, &gp) && (gp.possible_crtcs & 1) &&
		    (k->P.wf = kms_prop(k, planes[i], DRM_MODE_OBJECT_PLANE, "eink waveform", wf_names, k->wf, 4)))
			k->plane = planes[i];
	}
	if (!k->plane) goto no;        /* a DRM device without the e-ink plane */
	static const char *const a2_name[1] = { "a2" };   /* kernels before 2026-12-13 have no a2: DU instead */
	if (!kms_prop(k, k->plane, DRM_MODE_OBJECT_PLANE, "eink waveform", a2_name, &k->wf[4], 1)) k->wf[4] = k->wf[1];
	k->P.stock = kms_prop(k, k->plane, DRM_MODE_OBJECT_PLANE, "eink stock", NULL, NULL, 0);   /* 0: older kernel */
	k->stock_max = kms_prop_max(k, k->P.stock);
	for (uint32_t i = 0; i < res.count_connectors && !k->conn; i++) {
		struct drm_mode_get_connector c = { .connector_id = conns[i] };
		struct drm_mode_modeinfo modes[8];
		if (kms_ioctl(k, DRM_IOCTL_MODE_GETCONNECTOR, &c) || !c.count_modes || c.count_modes > 8) continue;
		c.modes_ptr = (uintptr_t)modes;
		c.count_props = c.count_encoders = 0;
		if (kms_ioctl(k, DRM_IOCTL_MODE_GETCONNECTOR, &c)) continue;
		for (uint32_t m = 0; m < c.count_modes; m++)
			if (modes[m].hdisplay == w && modes[m].vdisplay == h) { k->mode = modes[m]; k->conn = conns[i]; }
	}
	if (!k->conn) { fprintf(stderr, "einkd: KMS: no connector with the mode %dx%d\n", w, h); return -1; }
	k->P.active = kms_prop(k, k->crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE", NULL, NULL, 0);
	k->P.mode_id = kms_prop(k, k->crtc, DRM_MODE_OBJECT_CRTC, "MODE_ID", NULL, NULL, 0);
	k->P.crtc_id = kms_prop(k, k->conn, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", NULL, NULL, 0);
	static const char *const pn[] = { "FB_ID", "CRTC_ID", "SRC_X", "SRC_Y", "SRC_W", "SRC_H", "CRTC_X", "CRTC_Y",
					  "CRTC_W", "CRTC_H", "FB_DAMAGE_CLIPS" };
	uint32_t *pp[] = { &k->P.fb, &k->P.pcrtc, &k->P.sx, &k->P.sy, &k->P.sw, &k->P.sh, &k->P.cx, &k->P.cy,
			   &k->P.cw, &k->P.ch, &k->P.damage };
	int bad = !k->P.active || !k->P.mode_id || !k->P.crtc_id;
	for (unsigned i = 0; i < sizeof pn / sizeof pn[0]; i++)
		if (!(*pp[i] = kms_prop(k, k->plane, DRM_MODE_OBJECT_PLANE, pn[i], NULL, NULL, 0))) bad = 1;
	if (bad) { fprintf(stderr, "einkd: KMS: properties missing\n"); return -1; }
	struct drm_mode_create_blob blob = { .data = (uintptr_t)&k->mode, .length = sizeof k->mode };
	if (kms_ioctl(k, DRM_IOCTL_MODE_CREATEPROPBLOB, &blob)) { perror("einkd: KMS: mode blob"); return -1; }
	k->mode_blob = blob.blob_id;
	struct drm_mode_create_dumb cd = { .width = (uint32_t)w, .height = (uint32_t)h, .bpp = 8 };
	struct drm_mode_map_dumb md = { 0 };
	struct drm_mode_fb_cmd2 fb = { .width = (uint32_t)w, .height = (uint32_t)h, .pixel_format = DRM_FORMAT_R8 };
	if (kms_ioctl(k, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) { perror("einkd: KMS: dumb buffer"); return -1; }
	md.handle = cd.handle;
	if (kms_ioctl(k, DRM_IOCTL_MODE_MAP_DUMB, &md)) { perror("einkd: KMS: map"); return -1; }
	k->map = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, (off_t)md.offset);
	if (k->map == MAP_FAILED) { perror("einkd: KMS: mmap"); return -1; }
	k->pitch = cd.pitch;
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (kms_ioctl(k, DRM_IOCTL_MODE_ADDFB2, &fb)) { perror("einkd: KMS: framebuffer"); return -1; }
	k->fb = fb.fb_id;
	return 0;
no:
	close(k->fd);
	k->fd = -1;
	return 1;
}

/*
 * One blocking commit. on: 1 = enabled with the plane (modeset if the CRTC is off: full plane damage), 0 =
 * CRTC off (returns once the driver has drained and powered off). Rect in screen coordinates, inclusive.
 * stock: "eink stock" value (0 = waveform wf; ignored without the property; the enabling commit is GC16, or
 * shows nothing with KMS_STOCK_KEEP).
 */
static int kms_commit(struct kms *k, int on, int wf, uint64_t stock, int x0, int y0, int x1, int y1)
{
	uint32_t objs[3], cnt[3], props[24], no = 0, np = 0, dblob = 0;
	uint64_t vals[24];
	int modeset = on != k->active;
#define KADD(p, v) do { props[np] = (p); vals[np] = (v); np++; cnt[no - 1]++; } while (0)
#define KOBJ(o) do { objs[no] = (o); cnt[no] = 0; no++; } while (0)
	if (on && !modeset) {
		struct drm_mode_rect clip = { x0, y0, x1 + 1, y1 + 1 };
		struct drm_mode_create_blob blob = { .data = (uintptr_t)&clip, .length = sizeof clip };
		if (kms_ioctl(k, DRM_IOCTL_MODE_CREATEPROPBLOB, &blob)) return -1;
		dblob = blob.blob_id;
	}
	if (modeset) {
		KOBJ(k->crtc);
		KADD(k->P.active, on);
		KADD(k->P.mode_id, on ? k->mode_blob : 0);
		KOBJ(k->conn);
		KADD(k->P.crtc_id, on ? k->crtc : 0);
	}
	KOBJ(k->plane);
	KADD(k->P.fb, on ? k->fb : 0);
	KADD(k->P.pcrtc, on ? k->crtc : 0);
	if (on) {
		KADD(k->P.sx, 0);
		KADD(k->P.sy, 0);
		KADD(k->P.sw, (uint64_t)k->mode.hdisplay << 16);
		KADD(k->P.sh, (uint64_t)k->mode.vdisplay << 16);
		KADD(k->P.cx, 0);
		KADD(k->P.cy, 0);
		KADD(k->P.cw, k->mode.hdisplay);
		KADD(k->P.ch, k->mode.vdisplay);
		KADD(k->P.damage, dblob);
		KADD(k->P.wf, k->wf[modeset ? 0 : wf]);   /* the enabling commit: full GC16 (whole plane) */
		if (k->P.stock) KADD(k->P.stock, modeset ? stock & KMS_STOCK_KEEP : stock);
	}
	struct drm_mode_atomic a = {
		.flags = modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0, .count_objs = no,
		.objs_ptr = (uintptr_t)objs, .count_props_ptr = (uintptr_t)cnt, .props_ptr = (uintptr_t)props,
		.prop_values_ptr = (uintptr_t)vals,
	};
	int r = kms_ioctl(k, DRM_IOCTL_MODE_ATOMIC, &a), err = errno;
	if (dblob) {
		struct drm_mode_destroy_blob d = { dblob };
		kms_ioctl(k, DRM_IOCTL_MODE_DESTROYPROPBLOB, &d);
	}
	if (!r) { k->active = on; k->commits++; }
	errno = err;
	return r;
#undef KADD
#undef KOBJ
}

/*
 * Output on again after a sleep, nothing shown (the buffer must hold the whole screen: a driver that does not
 * know the panel content everywhere ignores the flag and draws the plane as a full GC16). Returns 1 = the output
 * is on and the caller's update goes out as an ordinary commit, 0 = not possible here (first commit after start,
 * older kernel: the caller's update is the enabling commit), -1 = error.
 */
static int kms_enable(struct kms *k)
{
	if (k->active) return 1;
	if (!k->commits || !(k->stock_max & KMS_STOCK_KEEP)) return 0;
	return kms_commit(k, 1, 0, KMS_STOCK_KEEP, 0, 0, k->mode.hdisplay - 1, k->mode.vdisplay - 1) < 0 ? -1 : 1;
}
#endif
