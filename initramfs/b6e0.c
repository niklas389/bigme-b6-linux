/*
 * b6e0: E0 test driver for the in-kernel e-ink engine spike (mainline/drivers/mtk_eink.c; docs/m4-display-safety.md
 * "E0 review and plan"). Rails off by construction: refuses to run if a panel power interface exists.
 *
 *   b6e0 MODE NAME...     MODE rt | verify; NAME = entries of the M4-5 manifest (init_r13, gc16_up_r9, ...)
 *
 * 1. Refused unless /dev/b6-epd-pmic is absent (E0 image: CONFIG_B6_EPD_PMIC_POWER=n) and every NAME is in the
 *    manifest (/run/b6frames/play/manifest.txt: "NAME KIND RANGE FRAMES FNV64", made by eink_frames.py raw).
 * 2. EPD pin levels printed (pinctrl debugfs, GPIO19 PWRUP / 43 VCOM_CTRL / 45 WAKEUP).
 * 3. Modeset with the control-line template (no drive data) on the one 432 x 1089 connector; 1 s settle.
 * 4. Per NAME: write "MODE NAME" to b6eink/run (the kernel generates the frames and streams them through the
 *    scanout hook), read b6eink/result. Pass = kernel status ok, frames and FNV equal to the manifest, rt: every
 *    latch interval 10..14 ms, verify: every frame read back equal.
 * 5. Restore check: one page flip to the template must complete (the hook gave layer 0 back).
 * 6. Pins and the absence of the power interface again.
 *
 * Exit: 0 pass, 1 I/O failure, 2 usage or refused, 3 a run failed.
 * B6E0_DEV, B6E0_PMIC, B6E0_DEBUGFS, B6E0_MANIFEST, B6E0_TEMPLATE, B6E0_PINS override the paths; B6E0_NOKMS=1 skips
 * the modeset and the restore flip (host self-test of the checks, tools/tests/test_mtk_eink.py).
 */
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define W 432
#define H 1089
#define FRAME_SIZE (W * H * 3)
#define MAX_NAMES 16
#define IV_MIN_US 10000
#define IV_MAX_US 14000
#define FLIP_TIMEOUT_MS 100

static unsigned char frame[FRAME_SIZE];
static int drm = -1;
static uint32_t crtc;

static const char *env(const char *k, const char *d)
{
	const char *v = getenv(k);

	return v && *v ? v : d;
}

static long no_drive(const unsigned char *f)
{
	for (long i = 0; i < FRAME_SIZE; i += 3)
		if (f[i] || f[i + 1] || (f[i + 2] & 0xc0))
			return i + 1;
	return 0;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r < 0 && (errno == EINTR || errno == EAGAIN));
	return r;
}

static long long now_us(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000LL + t.tv_nsec / 1000;
}

/* manifest entry for name: frames and FNV; 0 found */
static int manifest(const char *path, const char *name, int *frames, unsigned long long *fnv)
{
	FILE *f = fopen(path, "r");
	char line[256], n[64], kind[16];
	int range, fr, first = 1;
	unsigned long long h;

	if (!f)
		return -1;
	while (fgets(line, sizeof(line), f)) {
		if (first) {		/* first line: temperature breakpoints */
			first = 0;
			continue;
		}
		if (sscanf(line, "%63s %15s %d %d %llx", n, kind, &range, &fr, &h) == 5 && !strcmp(n, name)) {
			fclose(f);
			*frames = fr;
			*fnv = h;
			return 0;
		}
	}
	fclose(f);
	return -1;
}

static void pins(const char *path, const char *when)
{
	FILE *f = fopen(path, "r");
	char line[256];
	int pin;

	if (!f) {
		printf("pins %s: (pinctrl debugfs missing)\n", when);
		return;
	}
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "pin %d ", &pin) == 1 && (pin == 19 || pin == 43 || pin == 45)) {
			line[strcspn(line, "\n")] = 0;
			printf("pins %s: %s\n", when, line);
		}
	fclose(f);
}

/* idx-th decimal number after the word "key" (at a line start or after a space) in the result text; 0 found */
static int field(const char *res, const char *key, int idx, long long *v)
{
	char k[40];
	const char *p;

	snprintf(k, sizeof(k), "\n%s ", key);
	p = strstr(res, k);
	if (!p) {
		snprintf(k, sizeof(k), " %s ", key);
		p = strstr(res, k);
	}
	if (!p)
		return -1;
	p += strlen(k);
	for (int i = 0; i <= idx; i++) {
		char *e;

		*v = strtoll(p, &e, 10);
		if (e == p)
			return -1;
		p = e;
	}
	return 0;
}

static int run(const char *dir, const char *mode, const char *name, int mframes, unsigned long long mfnv)
{
	char path[256], cmd[64], res[1024], st[16] = "";
	long long frames, imin, imax, mism, rb;
	unsigned long long fnv = 0;
	const char *p;
	int fd, ok = 1;
	ssize_t n;
	long long t0 = now_us();

	snprintf(path, sizeof(path), "%s/run", dir);
	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "b6e0: %s: %s\n", path, strerror(errno));
		return 1;
	}
	snprintf(cmd, sizeof(cmd), "%s %s", mode, name);
	if (write(fd, cmd, strlen(cmd)) < 0)
		printf("%s: run returned %s\n", name, strerror(errno));
	close(fd);
	snprintf(path, sizeof(path), "%s/result", dir);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || (n = read(fd, res, sizeof(res) - 1)) < 0) {
		fprintf(stderr, "b6e0: %s: %s\n", path, strerror(errno));
		return 1;
	}
	close(fd);
	res[n] = 0;
	printf("---- %s %s (%lld ms)\n%s", mode, name, (now_us() - t0) / 1000, res);
	if ((p = strstr(res, "fnv ")))
		fnv = strtoull(p + 4, NULL, 16);
	if ((p = strstr(res, "\nstatus ")))
		sscanf(p + 8, "%15s", st);
	if (strcmp(st, "ok")) {
		printf("%s: kernel status %s\n", name, st);
		ok = 0;
	}
	if (field(res, "frames", 0, &frames) || frames != mframes || fnv != mfnv) {
		printf("%s: frames/fnv differ from the manifest (%d %016llx)\n", name, mframes, mfnv);
		ok = 0;
	}
	if (!strcmp(mode, "rt")) {
		if (field(res, "interval_us", 0, &imin) || field(res, "interval_us", 1, &imax) ||
		    imin < IV_MIN_US || imax > IV_MAX_US) {
			printf("%s: latch interval out of %d..%d us\n", name, IV_MIN_US, IV_MAX_US);
			ok = 0;
		}
	} else if (field(res, "readback", 0, &rb) || field(res, "mismatch", 0, &mism) || rb != mframes || mism) {
		printf("%s: read-back incomplete or mismatched\n", name);
		ok = 0;
	}
	printf("%s %s: %s\n", mode, name, ok ? "PASS" : "FAIL");
	return ok ? 0 : 3;
}

struct buf {
	uint32_t handle, pitch, fb;
	uint64_t size;
	unsigned char *p;
};

static int make_buf(struct buf *b, const unsigned char *src)
{
	struct drm_mode_create_dumb cd = { .width = W, .height = H, .bpp = 24 };
	struct drm_mode_map_dumb md = { 0 };
	struct drm_mode_fb_cmd2 fb = { .width = W, .height = H, .pixel_format = DRM_FORMAT_BGR888 };

	if (xioctl(drm, DRM_IOCTL_MODE_CREATE_DUMB, &cd))
		return -1;
	md.handle = cd.handle;
	if (xioctl(drm, DRM_IOCTL_MODE_MAP_DUMB, &md))
		return -1;
	if (cd.pitch < W * 3 || (uint64_t)cd.pitch * H > cd.size)
		return -1;
	b->p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, drm, md.offset);
	if (b->p == MAP_FAILED)
		return -1;
	b->handle = cd.handle;
	b->pitch = cd.pitch;
	b->size = cd.size;
	memset(b->p, 0, cd.size);
	for (int y = 0; y < H; y++)
		memcpy(b->p + (size_t)y * cd.pitch, src + (size_t)y * W * 3, W * 3);
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(drm, DRM_IOCTL_MODE_ADDFB2, &fb))
		return -1;
	b->fb = fb.fb_id;
	return 0;
}

static long long flip(uint32_t fb)
{
	struct drm_mode_crtc_page_flip pf = { .crtc_id = crtc, .fb_id = fb, .flags = DRM_MODE_PAGE_FLIP_EVENT };
	struct pollfd pfd = { .fd = drm, .events = POLLIN };
	char ev[256];
	long long t0 = now_us();

	if (xioctl(drm, DRM_IOCTL_MODE_PAGE_FLIP, &pf))
		return -1;
	for (;;) {
		long long left = FLIP_TIMEOUT_MS * 1000LL - (now_us() - t0);

		if (left <= 0 || poll(&pfd, 1, (int)(left / 1000) + 1) <= 0)
			return -1;
		ssize_t n = read(drm, ev, sizeof(ev));

		for (ssize_t o = 0; n > 0 && o + (ssize_t)sizeof(struct drm_event) <= n;) {
			struct drm_event *e = (struct drm_event *)(ev + o);

			if (e->type == DRM_EVENT_FLIP_COMPLETE)
				return now_us() - t0;
			if (e->length < sizeof(*e))
				break;
			o += e->length;
		}
	}
}

static int modeset(const char *dev, struct buf *tmpl)
{
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8], encs[8], conn_id = 0;
	struct drm_mode_modeinfo modes[16], mode;
	struct drm_mode_get_connector c;
	struct drm_mode_crtc sc = { 0 };
	int found = 0;

	drm = open(dev, O_RDWR | O_CLOEXEC);
	if (drm < 0) {
		fprintf(stderr, "b6e0: %s: %s\n", dev, strerror(errno));
		return 1;
	}
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.encoder_id_ptr = (uintptr_t)encs;
	res.count_crtcs = res.count_connectors = res.count_encoders = 8;
	if (xioctl(drm, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors > 8) {
		fprintf(stderr, "b6e0: GETRESOURCES failed (%s)\n", strerror(errno));
		return 1;
	}
	for (uint32_t i = 0; i < res.count_connectors; i++) {
		memset(&c, 0, sizeof(c));
		c.connector_id = conns[i];
		if (xioctl(drm, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.count_modes > 16)
			continue;
		uint32_t m = c.count_modes;

		memset(&c, 0, sizeof(c));
		c.connector_id = conns[i];
		c.modes_ptr = (uintptr_t)modes;
		c.count_modes = m;
		if (m && (xioctl(drm, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.count_modes > m))
			continue;
		if (c.connection == 1 && c.count_modes >= 1) {
			found++;
			conn_id = c.connector_id;
			mode = modes[0];
		}
	}
	if (found != 1 || mode.hdisplay != W || mode.vdisplay != H) {
		fprintf(stderr, "b6e0: refused: need exactly one connected %dx%d connector (found %d)\n", W, H, found);
		return 2;
	}
	crtc = crtcs[0];
	if (make_buf(tmpl, frame)) {
		fprintf(stderr, "b6e0: buffer setup: %s\n", strerror(errno));
		return 1;
	}
	sc.crtc_id = crtc;
	sc.fb_id = tmpl->fb;
	sc.set_connectors_ptr = (uintptr_t)&conn_id;
	sc.count_connectors = 1;
	sc.mode = mode;
	sc.mode_valid = 1;
	if (xioctl(drm, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6e0: SETCRTC: %s\n", strerror(errno));
		return 1;
	}
	printf("template scanout on (%ux%u@%u)\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);
	fflush(stdout);
	return 0;
}

int main(int argc, char **argv)
{
	const char *pmic = env("B6E0_PMIC", "/dev/b6-epd-pmic");
	const char *dbg = env("B6E0_DEBUGFS", "/sys/kernel/debug/b6eink");
	const char *man = env("B6E0_MANIFEST", "/run/b6frames/play/manifest.txt");
	const char *tpath = env("B6E0_TEMPLATE", "/run/b6frames/template.raw");
	const char *pinf = env("B6E0_PINS", "/sys/kernel/debug/pinctrl/10005000.pinctrl-pinctrl_paris/pins");
	int mframes[MAX_NAMES], ret = 0, r;
	unsigned long long mfnv[MAX_NAMES];
	struct buf tmpl = { 0 };
	long long w;

	if (argc < 3 || argc - 2 > MAX_NAMES || (strcmp(argv[1], "rt") && strcmp(argv[1], "verify"))) {
		fprintf(stderr, "usage: b6e0 rt|verify NAME... (at most %d)\n", MAX_NAMES);
		return 2;
	}
	for (int i = 2; i < argc; i++)
		if (manifest(man, argv[i], &mframes[i - 2], &mfnv[i - 2])) {
			fprintf(stderr, "b6e0: refused: %s not in %s\n", argv[i], man);
			return 2;
		}
	if (access(pmic, F_OK) == 0 || errno != ENOENT) {
		fprintf(stderr, "b6e0: refused: %s exists (E0 needs an image without the power interface)\n", pmic);
		return 2;
	}
	FILE *f = fopen(tpath, "rb");

	if (!f) {
		fprintf(stderr, "b6e0: %s: %s\n", tpath, strerror(errno));
		return 1;
	}
	size_t got = fread(frame, 1, FRAME_SIZE, f);
	int extra = fgetc(f) != EOF;

	fclose(f);
	if (got != FRAME_SIZE || extra || no_drive(frame)) {
		fprintf(stderr, "b6e0: refused: template must be %d bytes without drive data\n", FRAME_SIZE);
		return 2;
	}
	int nokms = getenv("B6E0_NOKMS") != NULL;

	pins(pinf, "before");
	if (!nokms) {
		r = modeset(env("B6E0_DEV", "/dev/dri/card0"), &tmpl);
		if (r)
			return r;
		sleep(1);
	}
	for (int i = 2; i < argc; i++) {
		r = run(dbg, argv[1], argv[i], mframes[i - 2], mfnv[i - 2]);
		if (r == 1)
			return 1;
		if (r)
			ret = 3;
		fflush(stdout);
	}
	if (!nokms) {
		w = flip(tmpl.fb);
		printf("restore flip: %s (%lld us)\n", w < 0 ? "FAILED" : "ok", w);
		if (w < 0)
			ret = 3;
	}
	pins(pinf, "after");
	if (access(pmic, F_OK) == 0) {
		printf("power interface appeared: %s\n", pmic);
		ret = 3;
	}
	printf("b6e0 %s: %s\n", argv[1], ret ? "FAIL" : "PASS");
	return ret;
}
