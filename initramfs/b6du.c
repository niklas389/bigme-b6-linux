/*
 * b6du: M4-4, the first update with drive data on the mainline display path (docs/m4-display-safety.md).
 * One DU update of a fixed 128 x 128 px square (layer x 200..327, rows 848..975 = portrait screen x 96..223,
 * y 200..327): `b6du black` (white -> black), then `b6du white` (black -> white, restores the area and balances
 * the DC of the first update: same number of frames, opposite drive).
 *
 * Inputs, all built into the image by mainline/build.sh from the verified generator (tools/eink_frames.py,
 * byte-exact against the stock captures) and the stock waveform:
 *   B6DU_FRAMES (default /run/b6frames)/template.raw   drive 0 (as b6kms / b6empty)
 *                                         du_black.raw   drive 1 in the square, 0 elsewhere
 *                                         du_white.raw   drive 2 in the square, 0 elsewhere
 *                                         du_seq.txt     DU drive sequences per temperature range
 * Refused unless: every frame has byte 0 = 0 and byte 2 = the template's control byte in every pixel; the template
 * has no drive; du_black / du_white have drive exactly 1 / 2 in exactly the square's 128 x 128 pixels and 0
 * everywhere else; the sequence row for the measured temperature has 1..20 frames, only 0 and 1 (black) or 0 and 2
 * (white), and its black and white rows drive the same number of frames (DC pair).
 * Temperature: TPS65185 NTC (B6DU_TEMP, default the driver's sysfs file), 0..50 C, clamped to 1..48 for the range
 * as stock (stock also takes the battery temperature; not available on mainline yet).
 * DC pairing (after M4-4, where 28 -> 27 C between the two updates gave 13 black but 15 white frames): once the
 * rails are on, `black` stores its temperature range in B6DU_STATE (default /run/b6du.pair); the next `white`
 * uses that range instead of the measured one and removes the file once its rails are on, so the pair drives
 * the same number of frames.
 *
 * Sequence (as b6empty, M4-3c): idle modeset, 1 s; dry run with the rails off using the template in place of the
 * square frames (flip timing gate: each <= 25 ms, mean 10..14 ms); PMIC STATUS off; ON (kernel window 500 ms);
 * N frames of the sequence (one page flip per frame, drive frames as the sequence says), 2 idle frames; OFF
 * directly after; STATUS off and not tripped; buffers compared; idle 1 s; CRTC off.
 *
 * Exit: 0 ok, 1 I/O failure (rails never on), 2 usage or refused, 3 buffer changed, 4 rails-on phase failed
 * (rails off by OFF or the kernel window), 5 dry-run timing out of range (rails never on).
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
/* the square in DSI coordinates: drive window origin (30, 5) + layer px 200..327 / 4 px per clock, rows 848..975 */
#define SQ_X0 (30 + 200 / 4)
#define SQ_X1 (30 + 327 / 4)
#define SQ_Y0 (5 + 848)
#define SQ_Y1 (5 + 975)
#define SQ_PIXELS (128 * 128)
#define MAX_FRAMES 20
#define WINDOW_MS 500		/* kernel cap; expected on-time ~0.22 s at 28 C (PG ~35 ms + 14 + 2 frames) */
#define FLIP_TIMEOUT_MS 25
#define MEAN_MIN_US 10000
#define MEAN_MAX_US 14000

#define B6EPD_IOC_ON		_IOW('E', 1, __u32)
#define B6EPD_IOC_OFF		_IO('E', 2)
#define B6EPD_IOC_STATUS	_IOR('E', 3, __u32)

static unsigned char ftmpl[FRAME_SIZE], fblack[FRAME_SIZE], fwhite[FRAME_SIZE];
static int drm = -1;
static uint32_t crtc;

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

static int load(const char *dir, const char *name, unsigned char *buf)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "b6du: %s: %s\n", path, strerror(errno));
		return 1;
	}
	size_t n = fread(buf, 1, FRAME_SIZE, f);
	int extra = fgetc(f) != EOF;

	fclose(f);
	if (n != FRAME_SIZE || extra) {
		fprintf(stderr, "b6du: refused: %s must be exactly %d bytes\n", name, FRAME_SIZE);
		return 2;
	}
	return 0;
}

/*
 * 0 = frame f is acceptable with drive value d (0 = template: no drive at all): byte 0 zero, byte 2 equal to the
 * template's, every 2-bit drive field 0 outside the square and d inside, so exactly SQ_PIXELS pixels driven.
 * Else a message.
 */
static const char *check(const unsigned char *f, int d)
{
	long driven = 0;

	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			long i = ((long)y * W + x) * 3;
			int in = d && y >= SQ_Y0 && y <= SQ_Y1 && x >= SQ_X0 && x <= SQ_X1;

			if (f[i])
				return "byte 0 not zero";
			if (f[i + 2] != ftmpl[i + 2] || (f[i + 2] & 0xc0))
				return "control byte differs from the template";
			for (int s = 0; s < 8; s += 2) {
				int v = (f[i + 1] >> s) & 3;

				if (v != (in ? d : 0))
					return in ? "square pixel without the expected drive" : "drive outside the square";
				driven += v != 0;
			}
		}
	return driven == (d ? SQ_PIXELS : 0) ? NULL : "wrong number of driven pixels";
}

struct buf {
	uint32_t pitch, fb;
	unsigned char *p;
	const unsigned char *src;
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
	b->pitch = cd.pitch;
	b->src = src;
	memset(b->p, 0, cd.size);
	if (src)
		for (int y = 0; y < H; y++)
			memcpy(b->p + (size_t)y * cd.pitch, src + (size_t)y * W * 3, W * 3);
	/* BGR888 = RDMA RGB888 + input swap, the stock byte order (as b6kms) */
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(drm, DRM_IOCTL_MODE_ADDFB2, &fb))
		return -1;
	b->fb = fb.fb_id;
	return 0;
}

static int same(const struct buf *b)
{
	static const unsigned char zero[W * 3];

	for (int y = 0; y < H; y++)
		if (memcmp(b->p + (size_t)y * b->pitch, b->src ? b->src + (size_t)y * W * 3 : zero, W * 3))
			return 0;
	return 1;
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

/* fbs[0..n-1] then 2 x idle, one flip each; returns completed flips */
static int sequence(const uint32_t *fbs, int n, uint32_t idle, long long *mean, long long *maxw)
{
	long long sum = 0, w;
	int done = 0;

	*maxw = 0;
	for (int i = 0; i < n + 2; i++) {
		w = flip(i < n ? fbs[i] : idle);
		if (w < 0)
			break;
		sum += w;
		done++;
		if (w > *maxw)
			*maxw = w;
	}
	*mean = done ? sum / done : 0;
	return done;
}

/* digits only from "0" and c, length 1..MAX_FRAMES; returns the number of c */
static int seq_ok(const char *s, char c)
{
	int n = (int)strlen(s), k = 0;

	if (n < 1 || n > MAX_FRAMES)
		return -1;
	for (int i = 0; i < n; i++) {
		if (s[i] != '0' && s[i] != c)
			return -1;
		k += s[i] == c;
	}
	return k;
}

int main(int argc, char **argv)
{
	const char *dir = getenv("B6DU_FRAMES") ? getenv("B6DU_FRAMES") : "/run/b6frames";
	const char *tpath = getenv("B6DU_TEMP") ? getenv("B6DU_TEMP") : "/sys/bus/i2c/devices/1-0068/temperature";
	const char *dev = getenv("B6DU_DEV") ? getenv("B6DU_DEV") : "/dev/dri/card0";
	const char *pdev = getenv("B6DU_PMIC") ? getenv("B6DU_PMIC") : "/dev/b6-epd-pmic";
	const char *spath = getenv("B6DU_STATE") ? getenv("B6DU_STATE") : "/run/b6du.pair";
	int paired = 0;
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8], encs[8], fbs[MAX_FRAMES], dry[MAX_FRAMES];
	struct drm_mode_modeinfo modes[16], mode;
	struct drm_mode_get_connector c;
	struct drm_mode_crtc sc = { 0 };
	struct buf idle, tmpl, sq;
	uint32_t conn_id = 0, st = 0, win = WINDOW_MS;
	long long mean, maxw, t_on, t_req, t_off;
	int temps[16], nt = 0, temp, ti, found = 0, pm, done, ret = 0, black, r;
	char line[256], w2b[64] = "", b2w[64] = "", path[512];
	const char *msg, *seq;
	FILE *f;

	if (argc != 2 || (strcmp(argv[1], "black") && strcmp(argv[1], "white"))) {
		fprintf(stderr, "usage: b6du black|white\n");
		return 2;
	}
	black = !strcmp(argv[1], "black");
	if ((r = load(dir, "template.raw", ftmpl)) || (r = load(dir, "du_black.raw", fblack)) ||
	    (r = load(dir, "du_white.raw", fwhite)))
		return r;
	if ((msg = check(ftmpl, 0)) || (msg = check(fblack, 1)) || (msg = check(fwhite, 2))) {
		fprintf(stderr, "b6du: refused: frame check: %s\n", msg);
		return 2;
	}

	/* temperature and sequence */
	f = fopen(tpath, "r");
	if (!f || fscanf(f, "%d", &temp) != 1) {
		fprintf(stderr, "b6du: temperature %s unreadable\n", tpath);
		return 1;
	}
	fclose(f);
	if (temp < 0 || temp > 50) {
		fprintf(stderr, "b6du: refused: temperature %d C outside 0..50\n", temp);
		return 2;
	}
	snprintf(path, sizeof(path), "%s/du_seq.txt", dir);
	f = fopen(path, "r");
	if (!f || !fgets(line, sizeof(line), f) || strncmp(line, "temps ", 6)) {
		fprintf(stderr, "b6du: %s unreadable\n", path);
		return 1;
	}
	for (char *p = line + 6, *e; nt < 16; p = e) {
		long v = strtol(p, &e, 10);

		if (e == p)
			break;
		temps[nt++] = (int)v;
	}
	int t = temp < 1 ? 1 : temp > 48 ? 48 : temp;	/* stock clamp */

	for (ti = 0; ti + 1 < nt && temps[ti + 1] < t;)
		ti++;
	if (ti > 13)
		ti = 13;
	fclose(f);
	if (!black && (f = fopen(spath, "r"))) {
		int v;

		if (fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 13) {
			ti = v;
			paired = 1;
		}
		fclose(f);
	}
	if (!(f = fopen(path, "r")) || !fgets(line, sizeof(line), f)) {
		fprintf(stderr, "b6du: %s unreadable\n", path);
		return 1;
	}
	while (fgets(line, sizeof(line), f)) {
		int i;
		char a[64], b[64];

		if (sscanf(line, "%d %63s %63s", &i, a, b) == 3 && i == ti) {
			strcpy(w2b, a);
			strcpy(b2w, b);
		}
	}
	fclose(f);
	int k1 = seq_ok(w2b, '1'), k2 = seq_ok(b2w, '2');

	if (nt != 16 || k1 < 1 || k1 != k2 || strlen(w2b) != strlen(b2w)) {
		fprintf(stderr, "b6du: refused: sequence for range %d (%d C): '%s' / '%s'\n", ti, temp, w2b, b2w);
		return 2;
	}
	seq = black ? w2b : b2w;
	int n = (int)strlen(seq);

	printf("%s: %d C -> range %d%s, DU %s (%d frames, %d driven)\n", argv[1], temp, ti,
	       paired ? " (paired with the last black update)" : "", seq, n, k1);

	drm = open(dev, O_RDWR | O_CLOEXEC);
	if (drm < 0) {
		fprintf(stderr, "b6du: %s: %s\n", dev, strerror(errno));
		return 1;
	}
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.encoder_id_ptr = (uintptr_t)encs;
	res.count_crtcs = res.count_connectors = res.count_encoders = 8;
	if (xioctl(drm, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors > 8) {
		fprintf(stderr, "b6du: GETRESOURCES failed (%s)\n", strerror(errno));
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
		fprintf(stderr, "b6du: refused: need exactly one connected %dx%d connector (found %d)\n", W, H, found);
		return 2;
	}
	crtc = crtcs[0];
	if (make_buf(&idle, NULL) || make_buf(&tmpl, ftmpl) || make_buf(&sq, black ? fblack : fwhite)) {
		fprintf(stderr, "b6du: buffer setup: %s\n", strerror(errno));
		return 1;
	}
	if (!same(&idle) || !same(&tmpl) || !same(&sq)) {
		fprintf(stderr, "b6du: refused: buffer differs from the frame\n");
		return 2;
	}
	for (int i = 0; i < n; i++) {
		fbs[i] = seq[i] == '0' ? tmpl.fb : sq.fb;
		dry[i] = tmpl.fb;
	}
	sc.crtc_id = crtc;
	sc.fb_id = idle.fb;
	sc.set_connectors_ptr = (uintptr_t)&conn_id;
	sc.count_connectors = 1;
	sc.mode = mode;
	sc.mode_valid = 1;
	if (xioctl(drm, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6du: SETCRTC: %s\n", strerror(errno));
		return 1;
	}
	printf("idle scanout on (%ux%u@%u)\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);
	fflush(stdout);
	sleep(1);

	/* dry run, rails off: template only (no drive data without rails) */
	done = sequence(dry, n, idle.fb, &mean, &maxw);
	printf("dry run (rails off, template): %d/%d flips, mean %lld us, max %lld us\n", done, n + 2, mean, maxw);
	if (done != n + 2 || mean < MEAN_MIN_US || mean > MEAN_MAX_US) {
		fprintf(stderr, "b6du: stop: dry-run timing out of range, rails stay off\n");
		ret = 5;
		goto out;
	}

	pm = open(pdev, O_RDWR | O_CLOEXEC);
	if (pm < 0) {
		fprintf(stderr, "b6du: %s: %s (rails stay off)\n", pdev, strerror(errno));
		ret = 1;
		goto out;
	}
	if (xioctl(pm, B6EPD_IOC_STATUS, &st) || (st & 3)) {
		fprintf(stderr, "b6du: refused: PMIC status 0x%x (%s)\n", st, strerror(errno));
		ret = 2;
		goto out;
	}
	t_req = now_us();
	if (xioctl(pm, B6EPD_IOC_ON, &win)) {
		fprintf(stderr, "b6du: ON failed: %s (driver switched the rails off)\n", strerror(errno));
		xioctl(pm, B6EPD_IOC_STATUS, &st);
		printf("status 0x%x\n", st);
		ret = 4;
		goto out;
	}
	t_on = now_us();
	done = sequence(fbs, n, idle.fb, &mean, &maxw);
	xioctl(pm, B6EPD_IOC_OFF, NULL);
	if (black) {
		f = fopen(spath, "w");
		if (!f || fprintf(f, "%d\n", ti) < 0 || fclose(f))
			fprintf(stderr, "b6du: warning: range not stored in %s (white will measure)\n", spath);
	} else if (paired) {
		unlink(spath);
	}
	t_off = now_us();
	if (xioctl(pm, B6EPD_IOC_STATUS, &st))
		st = 0xffffffff;
	printf("rails on: ON took %lld us (PG polls %u), %d/%d flips, mean %lld us, max %lld us, on for %lld us\n",
	       t_on - t_req, (st >> 8) & 0xff, done, n + 2, mean, maxw, t_off - t_req);
	printf("status after OFF 0x%x (%s)\n", st, st == 0xffffffff ? "unreadable" : (st & 1) ? "ON" :
	       (st & 2) ? "window tripped" : "off");
	if (done != n + 2 || (st & 3))
		ret = 4;
	close(pm);

out:
	flip(idle.fb);
	if (!same(&idle) || !same(&tmpl) || !same(&sq)) {
		fprintf(stderr, "b6du: buffer CHANGED during scanout\n");
		if (!ret)
			ret = 3;
	}
	sleep(1);
	memset(&sc, 0, sizeof(sc));
	sc.crtc_id = crtc;
	xioctl(drm, DRM_IOCTL_MODE_SETCRTC, &sc);
	printf("scanout off; exit %d\n", ret);
	return ret;
}
