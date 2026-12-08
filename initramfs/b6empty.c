/*
 * b6empty: M4-3c "empty update" on the mainline display path, the first step with the EPD rails on
 * (docs/m4-display-safety.md). Stock-equivalent (F20): every stock update scans out frames with the control-line
 * template and drive 0 for unchanged pixels and ends with one all-zero idle frame while the rails are on.
 *
 *   b6empty FRAME [N]    FRAME = template file (`tools/eink_frames.py template`), N = template frames (1..30,
 *                        default 10)
 *
 * 1. FRAME is refused unless it has no drive data (byte 0/1 zero, byte 2 control bits 0..5 only), as in b6kms.
 * 2. Modeset with the idle frame (all zero) on the one connected 432 x 1089 connector; 1 s settle.
 * 3. Dry run, rails off: page flips idle -> N x template -> 2 x idle, one per vblank; every flip must complete
 *    within 25 ms and the mean frame time must be 10..14 ms (85 Hz = 11.8 ms). Otherwise stop: rails never on.
 * 4. /dev/b6-epd-pmic: STATUS must be off and not tripped. ON with a WINDOW_MS kernel window (the driver drops the
 *    rails on its own when it expires) = stock sequence, PG, VCOM_CTRL high.
 * 5. The same flips as the dry run; on any error OFF at once. After the second idle flip (idle frame scanned out
 *    once completely): OFF (VCOM_CTRL low, STANDBY). STATUS must then be off and not tripped.
 * 6. Buffers compared with the intended frames; idle scanout 1 s, CRTC off. Timings printed.
 *
 * Exit: 0 ok, 1 I/O failure (rails never on), 2 usage or refused, 3 buffer changed, 4 rails-on phase failed
 * (rails off by OFF or the kernel window), 5 dry-run timing out of range (rails never on).
 * B6EMPTY_DEV / B6EMPTY_PMIC override /dev/dri/card0 and /dev/b6-epd-pmic (self-test).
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
#define MAX_FRAMES 30
#define WINDOW_MS 500		/* kernel cap; expected on-time ~0.2 s (PG ~26 ms + 13 frames) */
#define FLIP_TIMEOUT_MS 25
#define MEAN_MIN_US 10000
#define MEAN_MAX_US 14000

#define B6EPD_IOC_ON		_IOW('E', 1, __u32)
#define B6EPD_IOC_OFF		_IO('E', 2)
#define B6EPD_IOC_STATUS	_IOR('E', 3, __u32)

static unsigned char frame[FRAME_SIZE];
static int drm = -1;
static uint32_t crtc;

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

/* buffer equals src (NULL = all zero)? */
static int same(const struct buf *b, const unsigned char *src)
{
	static const unsigned char zero[W * 3];

	for (int y = 0; y < H; y++)
		if (memcmp(b->p + (size_t)y * b->pitch, src ? src + (size_t)y * W * 3 : zero, W * 3))
			return 0;
	return 1;
}

/* page flip to fb, wait for its completion event; returns the wait in us or -1 */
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

/* idle -> n x template -> 2 x idle; returns the number of completed flips, *mean = mean flip time (us) */
static int sequence(const struct buf *idle, const struct buf *tmpl, int n, long long *mean, long long *maxw)
{
	long long sum = 0, w;
	int done = 0;

	*maxw = 0;
	for (int i = 0; i < n + 2; i++) {
		w = flip(i < n ? tmpl->fb : idle->fb);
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

int main(int argc, char **argv)
{
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8], encs[8];
	struct drm_mode_modeinfo modes[16], mode;
	struct drm_mode_get_connector c;
	struct drm_mode_crtc sc = { 0 };
	const char *dev = getenv("B6EMPTY_DEV") ? getenv("B6EMPTY_DEV") : "/dev/dri/card0";
	const char *pdev = getenv("B6EMPTY_PMIC") ? getenv("B6EMPTY_PMIC") : "/dev/b6-epd-pmic";
	struct buf idle, tmpl;
	uint32_t conn_id = 0, st = 0, win = WINDOW_MS;
	long long mean, maxw, t_on, t_req, t_off;
	long n = 10, bad;
	char *end;
	int found = 0, pm, done, ret = 0;

	if (argc < 2 || argc > 3 || (argc == 3 && ((n = strtol(argv[2], &end, 10)), *end || n < 1 || n > MAX_FRAMES))) {
		fprintf(stderr, "usage: b6empty FRAME [N] (N 1..%d template frames)\n", MAX_FRAMES);
		return 2;
	}
	FILE *f = fopen(argv[1], "rb");

	if (!f) {
		fprintf(stderr, "b6empty: %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	size_t got = fread(frame, 1, FRAME_SIZE, f);
	int extra = fgetc(f) != EOF;

	fclose(f);
	if (got != FRAME_SIZE || extra) {
		fprintf(stderr, "b6empty: refused: frame file must be exactly %d bytes\n", FRAME_SIZE);
		return 2;
	}
	bad = no_drive(frame);
	if (bad) {
		fprintf(stderr, "b6empty: refused: drive data or non-control bits at byte %ld\n", bad - 1);
		return 2;
	}
	drm = open(dev, O_RDWR | O_CLOEXEC);
	if (drm < 0) {
		fprintf(stderr, "b6empty: %s: %s\n", dev, strerror(errno));
		return 1;
	}
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.encoder_id_ptr = (uintptr_t)encs;
	res.count_crtcs = res.count_connectors = res.count_encoders = 8;
	if (xioctl(drm, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors > 8) {
		fprintf(stderr, "b6empty: GETRESOURCES failed (%s)\n", strerror(errno));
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
		fprintf(stderr, "b6empty: refused: need exactly one connected %dx%d connector (found %d)\n", W, H, found);
		return 2;
	}
	crtc = crtcs[0];
	if (make_buf(&idle, NULL) || make_buf(&tmpl, frame)) {
		fprintf(stderr, "b6empty: buffer setup: %s\n", strerror(errno));
		return 1;
	}
	if (!same(&idle, NULL) || !same(&tmpl, frame) || no_drive(frame)) {
		fprintf(stderr, "b6empty: refused: buffer differs from the frame\n");
		return 2;
	}
	sc.crtc_id = crtc;
	sc.fb_id = idle.fb;
	sc.set_connectors_ptr = (uintptr_t)&conn_id;
	sc.count_connectors = 1;
	sc.mode = mode;
	sc.mode_valid = 1;
	if (xioctl(drm, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6empty: SETCRTC: %s\n", strerror(errno));
		return 1;
	}
	printf("idle scanout on (%ux%u@%u)\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);
	fflush(stdout);
	sleep(1);

	/* 3. dry run, rails off */
	done = sequence(&idle, &tmpl, (int)n, &mean, &maxw);
	printf("dry run (rails off): %d/%ld flips, mean %lld us, max %lld us\n", done, n + 2, mean, maxw);
	if (done != n + 2 || mean < MEAN_MIN_US || mean > MEAN_MAX_US) {
		fprintf(stderr, "b6empty: stop: dry-run timing out of range, rails stay off\n");
		ret = 5;
		goto out;
	}

	/* 4. rails on */
	pm = open(pdev, O_RDWR | O_CLOEXEC);
	if (pm < 0) {
		fprintf(stderr, "b6empty: %s: %s (rails stay off)\n", pdev, strerror(errno));
		ret = 1;
		goto out;
	}
	if (xioctl(pm, B6EPD_IOC_STATUS, &st) || (st & 3)) {
		fprintf(stderr, "b6empty: refused: PMIC status 0x%x (%s)\n", st, strerror(errno));
		ret = 2;
		goto out;
	}
	t_req = now_us();
	if (xioctl(pm, B6EPD_IOC_ON, &win)) {
		fprintf(stderr, "b6empty: ON failed: %s (driver switched the rails off)\n", strerror(errno));
		xioctl(pm, B6EPD_IOC_STATUS, &st);
		printf("status 0x%x\n", st);
		ret = 4;
		goto out;
	}
	t_on = now_us();

	/* 5. the same flips with the rails on, then OFF */
	done = sequence(&idle, &tmpl, (int)n, &mean, &maxw);
	xioctl(pm, B6EPD_IOC_OFF, NULL);
	t_off = now_us();
	if (xioctl(pm, B6EPD_IOC_STATUS, &st))
		st = 0xffffffff;
	printf("rails on: ON took %lld us (PG polls %u), %d/%ld flips, mean %lld us, max %lld us, on for %lld us\n",
	       t_on - t_req, (st >> 8) & 0xff, done, n + 2, mean, maxw, t_off - t_req);
	printf("status after OFF 0x%x (%s)\n", st, st == 0xffffffff ? "unreadable" : (st & 1) ? "ON" :
	       (st & 2) ? "window tripped" : "off");
	if (done != n + 2 || (st & 3))
		ret = 4;
	close(pm);

out:
	/* 6. idle scanout, buffers checked, CRTC off */
	flip(idle.fb);
	if (!same(&idle, NULL) || !same(&tmpl, frame)) {
		fprintf(stderr, "b6empty: buffer CHANGED during scanout\n");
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
