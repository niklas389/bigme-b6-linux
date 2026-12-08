/*
 * b6play: M4-5, full-screen updates on the mainline display path (docs/m4-display-safety.md): plays one
 * precomputed update (INIT or GC16) from the frames built into the image by mainline/build.sh with the verified
 * generator (`tools/eink_frames.py raw`, byte-exact against the stock captures).
 *
 *   b6play NAME          NAME from the manifest ([a-z0-9_], e.g. init_r13, gc16_up_r9)
 *
 * Files: B6PLAY_DIR (default /run/b6frames/play)/manifest.txt: first line "temps T0 .. T15" (waveform temperature
 * breakpoints), then "NAME KIND RANGE FRAMES FNV64" per update; NAME.raw.gz = FRAMES raw frames (gzip, read
 * through `gunzip -c`). Template: B6PLAY_TEMPLATE (default /run/b6frames/template.raw).
 * Refused unless: the data is exactly FRAMES frames with the manifest's FNV-1a 64; FRAMES 1..60; every frame has
 * byte 0 = 0, byte 2 = the template's control byte and no drive value 3 (stock never sends 3); the template has no
 * drive; temperature (B6PLAY_TEMP, default the TPS65185 sysfs file) 0..50 C; KIND temp: the stock range for the
 * measured temperature (breakpoint i < t <= i+1, clamp 1..48) equals RANGE (build has files for several ranges);
 * KIND fixed: the range is part of the update (INIT at range 13 = what LK runs on every boot, "temp=48").
 *
 * Frames stream through a ring of 3 dumb buffers (CMA is 32 MiB; stock uses a ring of 10): after the flip to
 * frame i completes, frame i+1 is copied into the buffer that held frame i-2 (write only, see load_buf), then
 * flipped. Every
 * frame interval (vblank timestamps of the flip events) must be 10..14 ms: a missed vblank (= a repeated frame)
 * aborts the update. Sequence: idle modeset, 1 s; dry run with the rails off (template frames through the same
 * ring path and gates); PMIC STATUS off; ON with window = 40 + (FRAMES + 2) * 14 + 100 ms (<= 2000); frames,
 * 2 idle frames; OFF directly after (also on abort); STATUS off, not tripped; idle 1 s; CRTC off.
 *
 * Exit: 0 ok, 1 I/O failure (rails never on), 2 usage or refused, 4 rails-on phase failed or aborted (rails
 * off), 5 dry run out of range (rails never on).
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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define W 432
#define H 1089
#define FRAME_SIZE (W * H * 3)
#define MAX_FRAMES 60
#define RING 3
#define FLIP_TIMEOUT_MS 25
#define IV_MIN_US 10000		/* frame interval gate (85 Hz = 11.8 ms; a repeated frame = ~23.5 ms) */
#define IV_MAX_US 14000
#define WINDOW_MAX_MS 2000

#define B6EPD_IOC_ON		_IOW('E', 1, __u32)
#define B6EPD_IOC_OFF		_IO('E', 2)
#define B6EPD_IOC_STATUS	_IOR('E', 3, __u32)

static unsigned char tmpl[FRAME_SIZE];
static unsigned char *data;
static int drm = -1;
static uint32_t crtc;

struct buf {
	uint32_t pitch, fb;
	unsigned char *p;
};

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

static unsigned long long fnv(const unsigned char *p, size_t n)
{
	unsigned long long h = 0xcbf29ce484222325ULL;

	for (size_t i = 0; i < n; i++)
		h = (h ^ p[i]) * 0x100000001b3ULL;
	return h;
}

/* NULL = frame acceptable (drive allowed when drive_ok), else the reason */
static const char *check(const unsigned char *f, int drive_ok)
{
	for (long i = 0; i < FRAME_SIZE; i += 3) {
		unsigned char d = f[i + 1];

		if (f[i])
			return "byte 0 not zero";
		if (f[i + 2] != tmpl[i + 2] || (f[i + 2] & 0xc0))
			return "control byte differs from the template";
		if (d && !drive_ok)
			return "drive data in the template";
		if ((d & 0xc0) == 0xc0 || (d & 0x30) == 0x30 || (d & 0x0c) == 0x0c || (d & 0x03) == 0x03)
			return "drive value 3";
	}
	return NULL;
}

static int make_buf(struct buf *b)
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
	memset(b->p, 0, cd.size);
	/* BGR888 = RDMA RGB888 + input swap, the stock byte order (as b6kms) */
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(drm, DRM_IOCTL_MODE_ADDFB2, &fb))
		return -1;
	b->fb = fb.fb_id;
	return 0;
}

/*
 * Copy frame src into b. Write only: the dumb buffers are mapped write-combined, reading 1.4 MB back costs more
 * than a frame period (M4-5 first trial: 24.3 ms interval in the dry run). The source frames are verified in
 * full before the rails go on. *maxcopy = longest copy (us).
 */
static long long maxcopy;

static int load_buf(struct buf *b, const unsigned char *src)
{
	long long t0 = now_us(), t;

	for (int y = 0; y < H; y++)
		memcpy(b->p + (size_t)y * b->pitch, src + (size_t)y * W * 3, W * 3);
	t = now_us() - t0;
	if (t > maxcopy)
		maxcopy = t;
	return 0;
}

/* page flip to fb, wait for its event; *ts = vblank timestamp (us); 0 ok */
static int flip(uint32_t fb, long long *ts)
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

			if (e->type == DRM_EVENT_FLIP_COMPLETE && e->length >= sizeof(struct drm_event_vblank)) {
				struct drm_event_vblank *v = (struct drm_event_vblank *)e;

				*ts = v->tv_sec * 1000000LL + v->tv_usec;
				return 0;
			}
			if (e->length < sizeof(*e))
				break;
			o += e->length;
		}
	}
}

/*
 * Play n frames (frames == NULL: the template n times) through the ring, then 2 idle frames.
 * Returns the number of completed flips; stops at the first failed flip, copy or interval gate (*why).
 */
static int play(struct buf *ring, uint32_t idle, const unsigned char *frames, int n, long long *ivmin,
		long long *ivmax, const char **why)
{
	long long ts, last = 0;
	int done = 0;

	*ivmin = 1LL << 40;
	*ivmax = 0;
	maxcopy = 0;
	*why = NULL;
	if (load_buf(&ring[0], frames ? frames : tmpl)) {
		*why = "copy";
		return 0;
	}
	for (int i = 0; i < n + 2; i++) {
		if (flip(i < n ? ring[i % RING].fb : idle, &ts)) {
			*why = "flip timeout";
			break;
		}
		done++;
		if (i) {
			long long iv = ts - last;

			if (iv < *ivmin)
				*ivmin = iv;
			if (iv > *ivmax)
				*ivmax = iv;
			if (iv < IV_MIN_US || iv > IV_MAX_US) {
				*why = "frame interval out of range";
				break;
			}
		}
		last = ts;
		if (i + 1 < n && load_buf(&ring[(i + 1) % RING],
					  frames ? frames + (size_t)(i + 1) * FRAME_SIZE : tmpl)) {
			*why = "copy";
			break;
		}
	}
	return done;
}

static int range_of(const int *temps, int nt, int temp)
{
	int t = temp < 1 ? 1 : temp > 48 ? 48 : temp, i = 0;

	while (i + 1 < nt && temps[i + 1] < t)
		i++;
	return i > 13 ? 13 : i;
}

int main(int argc, char **argv)
{
	const char *dir = getenv("B6PLAY_DIR") ? getenv("B6PLAY_DIR") : "/run/b6frames/play";
	const char *tpl = getenv("B6PLAY_TEMPLATE") ? getenv("B6PLAY_TEMPLATE") : "/run/b6frames/template.raw";
	const char *tpath = getenv("B6PLAY_TEMP") ? getenv("B6PLAY_TEMP") : "/sys/bus/i2c/devices/1-0068/temperature";
	const char *dev = getenv("B6PLAY_DEV") ? getenv("B6PLAY_DEV") : "/dev/dri/card0";
	const char *pdev = getenv("B6PLAY_PMIC") ? getenv("B6PLAY_PMIC") : "/dev/b6-epd-pmic";
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8], encs[8];
	struct drm_mode_modeinfo modes[16], mode;
	struct drm_mode_get_connector c;
	struct drm_mode_crtc sc = { 0 };
	struct buf idle, ring[RING];
	char path[600], line[256], kind[16] = "";
	int temps[16], nt = 0, rng = -1, frames = 0, temp, found = 0, pm, done, ret = 0;
	unsigned long long want = 0;
	uint32_t conn_id = 0, st = 0, win;
	long long ivmin, ivmax, t_req, t_on, t_off;
	const char *why;
	FILE *f;

	if (argc != 2 || !argv[1][0] || strlen(argv[1]) > 32 ||
	    strspn(argv[1], "abcdefghijklmnopqrstuvwxyz0123456789_") != strlen(argv[1])) {
		fprintf(stderr, "usage: b6play NAME ([a-z0-9_], from manifest.txt)\n");
		return 2;
	}
	f = fopen(tpl, "rb");
	if (!f || fread(tmpl, 1, FRAME_SIZE, f) != FRAME_SIZE || fgetc(f) != EOF) {
		fprintf(stderr, "b6play: %s unreadable or not %d bytes\n", tpl, FRAME_SIZE);
		return f ? 2 : 1;
	}
	fclose(f);
	if ((why = check(tmpl, 0))) {
		fprintf(stderr, "b6play: refused: template: %s\n", why);
		return 2;
	}

	/* manifest */
	snprintf(path, sizeof(path), "%s/manifest.txt", dir);
	f = fopen(path, "r");
	if (!f || !fgets(line, sizeof(line), f) || strncmp(line, "temps ", 6)) {
		fprintf(stderr, "b6play: %s unreadable\n", path);
		return 1;
	}
	for (char *p = line + 6, *e; nt < 16; p = e) {
		long v = strtol(p, &e, 10);

		if (e == p)
			break;
		temps[nt++] = (int)v;
	}
	while (fgets(line, sizeof(line), f)) {
		char nm[64], kd[16];
		int r, n;
		unsigned long long h;

		if (sscanf(line, "%63s %15s %d %d %llx", nm, kd, &r, &n, &h) == 5 && !strcmp(nm, argv[1])) {
			strcpy(kind, kd);
			rng = r;
			frames = n;
			want = h;
			found++;
		}
	}
	fclose(f);
	if (nt != 16 || found != 1 || (strcmp(kind, "temp") && strcmp(kind, "fixed")) || rng < 0 || rng > 13 ||
	    frames < 1 || frames > MAX_FRAMES) {
		fprintf(stderr, "b6play: refused: '%s' not (exactly once) in the manifest or entry out of range\n",
			argv[1]);
		return 2;
	}

	/* temperature */
	f = fopen(tpath, "r");
	if (!f || fscanf(f, "%d", &temp) != 1) {
		fprintf(stderr, "b6play: temperature %s unreadable\n", tpath);
		return 1;
	}
	fclose(f);
	if (temp < 0 || temp > 50) {
		fprintf(stderr, "b6play: refused: temperature %d C outside 0..50\n", temp);
		return 2;
	}
	int have = range_of(temps, nt, temp);

	if (!strcmp(kind, "temp") && have != rng) {
		fprintf(stderr, "b6play: refused: %s is for range %d, %d C is range %d\n", argv[1], rng, temp, have);
		return 2;
	}

	/* data */
	size_t size = (size_t)frames * FRAME_SIZE, got = 0;

	data = malloc(size + 1);
	snprintf(path, sizeof(path), "gunzip -c '%s/%s.raw.gz'", dir, argv[1]);
	f = data ? popen(path, "r") : NULL;
	if (!f) {
		fprintf(stderr, "b6play: cannot read %s.raw.gz\n", argv[1]);
		return 1;
	}
	for (size_t n; (n = fread(data + got, 1, size + 1 - got, f)) > 0 && got <= size;)
		got += n;
	int pst = pclose(f);

	if (got != size || pst == -1 || !WIFEXITED(pst) || WEXITSTATUS(pst)) {
		fprintf(stderr, "b6play: refused: %s.raw.gz gives %zu bytes, need %zu (gunzip status %d)\n", argv[1],
			got, size, pst);
		return got ? 2 : 1;
	}
	if (fnv(data, size) != want) {
		fprintf(stderr, "b6play: refused: fnv64 %016llx, manifest %016llx\n", fnv(data, size), want);
		return 2;
	}
	for (int i = 0; i < frames; i++)
		if ((why = check(data + (size_t)i * FRAME_SIZE, 1))) {
			fprintf(stderr, "b6play: refused: frame %d: %s\n", i, why);
			return 2;
		}
	win = 40 + (frames + 2) * 14 + 100;
	if (win > WINDOW_MAX_MS) {
		fprintf(stderr, "b6play: refused: window %u ms\n", win);
		return 2;
	}
	printf("%s: %s range %d (%d C -> range %d), %d frames, fnv64 %016llx ok, window %u ms\n", argv[1], kind, rng,
	       temp, have, frames, want, win);

	/* display */
	drm = open(dev, O_RDWR | O_CLOEXEC);
	if (drm < 0) {
		fprintf(stderr, "b6play: %s: %s\n", dev, strerror(errno));
		return 1;
	}
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.encoder_id_ptr = (uintptr_t)encs;
	res.count_crtcs = res.count_connectors = res.count_encoders = 8;
	if (xioctl(drm, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors > 8) {
		fprintf(stderr, "b6play: GETRESOURCES failed (%s)\n", strerror(errno));
		return 1;
	}
	found = 0;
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
		fprintf(stderr, "b6play: refused: need exactly one connected %dx%d connector (found %d)\n", W, H,
			found);
		return 2;
	}
	crtc = crtcs[0];
	if (make_buf(&idle) || make_buf(&ring[0]) || make_buf(&ring[1]) || make_buf(&ring[2])) {
		fprintf(stderr, "b6play: buffer setup: %s\n", strerror(errno));
		return 1;
	}
	sc.crtc_id = crtc;
	sc.fb_id = idle.fb;
	sc.set_connectors_ptr = (uintptr_t)&conn_id;
	sc.count_connectors = 1;
	sc.mode = mode;
	sc.mode_valid = 1;
	if (xioctl(drm, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6play: SETCRTC: %s\n", strerror(errno));
		return 1;
	}
	printf("idle scanout on (%ux%u@%u)\n", mode.hdisplay, mode.vdisplay, mode.vrefresh);
	fflush(stdout);
	sleep(1);

	/* dry run, rails off: template through the same ring path and gates */
	done = play(ring, idle.fb, NULL, frames, &ivmin, &ivmax, &why);
	printf("dry run (rails off, template): %d/%d flips, interval %lld..%lld us, copy max %lld us%s%s\n", done,
	       frames + 2, ivmin, ivmax, maxcopy, why ? ", stopped: " : "", why ? why : "");
	if (done != frames + 2 || why) {
		fprintf(stderr, "b6play: stop: dry run failed, rails stay off\n");
		ret = 5;
		goto out;
	}

	pm = open(pdev, O_RDWR | O_CLOEXEC);
	if (pm < 0) {
		fprintf(stderr, "b6play: %s: %s (rails stay off)\n", pdev, strerror(errno));
		ret = 1;
		goto out;
	}
	if (xioctl(pm, B6EPD_IOC_STATUS, &st) || (st & 3)) {
		fprintf(stderr, "b6play: refused: PMIC status 0x%x (%s)\n", st, strerror(errno));
		ret = 2;
		goto out;
	}
	t_req = now_us();
	if (xioctl(pm, B6EPD_IOC_ON, &win)) {
		fprintf(stderr, "b6play: ON failed: %s (driver switched the rails off)\n", strerror(errno));
		ret = 4;
		goto out;
	}
	t_on = now_us();
	done = play(ring, idle.fb, data, frames, &ivmin, &ivmax, &why);
	xioctl(pm, B6EPD_IOC_OFF, NULL);
	t_off = now_us();
	if (xioctl(pm, B6EPD_IOC_STATUS, &st))
		st = 0xffffffff;
	printf("rails on: ON took %lld us (PG polls %u), %d/%d flips, interval %lld..%lld us, copy max %lld us, "
	       "on for %lld us%s%s\n", t_on - t_req, (st >> 8) & 0xff, done, frames + 2, ivmin, ivmax, maxcopy,
	       t_off - t_req,
	       why ? ", ABORTED: " : "", why ? why : "");
	printf("status after OFF 0x%x (%s)\n", st, st == 0xffffffff ? "unreadable" : (st & 1) ? "ON" :
	       (st & 2) ? "window tripped" : "off");
	if (done != frames + 2 || why || (st & 3))
		ret = 4;
	close(pm);

out:
	flip(idle.fb, &t_off);
	sleep(1);
	memset(&sc, 0, sizeof(sc));
	sc.crtc_id = crtc;
	xioctl(drm, DRM_IOCTL_MODE_SETCRTC, &sc);
	printf("scanout off; exit %d\n", ret);
	return ret;
}
