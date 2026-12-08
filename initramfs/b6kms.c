/*
 * b6kms: M4-1/M4-2 scanout test for the mainline display path (RDMA0 -> DSI0 -> ICN6211), rails off.
 *
 * Puts up ONE frame buffer for HOLD seconds, then disables the CRTC. Nothing else is ever scanned out.
 *   b6kms HOLD          all-zero frame (= the stock idle frame: no drive data, no control lines)
 *   b6kms HOLD FRAME    a raw 432*1089*3-byte frame file (`tools/eink_frames.py template`), accepted only with
 *                       NO drive data: byte 0 and byte 1 (source data) zero in every pixel, byte 2 only control
 *                       bits 0..5 (docs/eink-driver.md frame model). This tool can never send a drive frame.
 * Refuses unless the device has exactly one connected connector whose mode is 432 x 1089 (the e-ink timing).
 * The buffer is compared with the intended frame byte for byte right before the modeset and again before the
 * scanout is switched off; FNV-1a 64 of the frame is printed.
 *
 * HOLD 1..60 s. Exit: 0 ok, 1 I/O failure, 2 usage or refused, 3 buffer changed during scanout.
 * B6KMS_DEV overrides /dev/dri/card0 (self-test).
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
#include <unistd.h>

#define W 432
#define H 1089
#define FRAME_SIZE (W * H * 3)

static unsigned char frame[FRAME_SIZE];

/* 0 = frame has no drive data (bytes 0/1 zero, byte 2 control bits 0..5 only); else 1-based offending offset */
static long no_drive(const unsigned char *f)
{
	for (long i = 0; i < FRAME_SIZE; i += 3)
		if (f[i] || f[i + 1] || (f[i + 2] & 0xc0))
			return i + 1;
	return 0;
}

static unsigned long long fnv(const unsigned char *f, long n)
{
	unsigned long long h = 0xcbf29ce484222325ULL;

	for (long i = 0; i < n; i++)
		h = (h ^ f[i]) * 0x100000001b3ULL;
	return h;
}

/* buffer (pitch per line) equals frame? */
static int same(const unsigned char *p, uint32_t pitch)
{
	for (int y = 0; y < H; y++)
		if (memcmp(p + (size_t)y * pitch, frame + (size_t)y * W * 3, W * 3))
			return 0;
	return 1;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;
	do
		r = ioctl(fd, req, arg);
	while (r < 0 && (errno == EINTR || errno == EAGAIN));
	return r;
}

int main(int argc, char **argv)
{
	struct drm_mode_card_res res = { 0 };
	uint32_t crtcs[8], conns[8], encs[8];
	struct drm_mode_modeinfo modes[16], mode;
	struct drm_mode_get_connector c = { 0 };
	struct drm_mode_create_dumb cd = { 0 };
	struct drm_mode_map_dumb md = { 0 };
	struct drm_mode_fb_cmd2 fb = { 0 };
	struct drm_mode_crtc sc = { 0 };
	const char *dev = getenv("B6KMS_DEV") ? getenv("B6KMS_DEV") : "/dev/dri/card0";
	uint32_t conn_id = 0;
	unsigned char *p;
	char *end;
	long hold;
	int fd, found = 0;

	if (argc < 2 || argc > 3 || (hold = strtol(argv[1], &end, 10), *end) || hold < 1 || hold > 60) {
		fprintf(stderr, "usage: b6kms HOLD [FRAME] (HOLD 1..60 s)\n");
		return 2;
	}
	if (argc == 3) {
		FILE *f = fopen(argv[2], "rb");
		long bad;

		if (!f) {
			fprintf(stderr, "b6kms: %s: %s\n", argv[2], strerror(errno));
			return 1;
		}
		size_t n = fread(frame, 1, FRAME_SIZE, f);
		int extra = fgetc(f) != EOF;

		fclose(f);
		if (n != FRAME_SIZE || extra) {
			fprintf(stderr, "b6kms: refused: frame file must be exactly %d bytes\n", FRAME_SIZE);
			return 2;
		}
		bad = no_drive(frame);
		if (bad) {
			fprintf(stderr, "b6kms: refused: drive data or non-control bits at byte %ld\n", bad - 1);
			return 2;
		}
	}
	printf("frame %s fnv64 %016llx\n", argc == 3 ? argv[2] : "(zero)", fnv(frame, FRAME_SIZE));
	fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "b6kms: %s: %s\n", dev, strerror(errno));
		return 1;
	}
	res.crtc_id_ptr = (uintptr_t)crtcs;
	res.connector_id_ptr = (uintptr_t)conns;
	res.encoder_id_ptr = (uintptr_t)encs;
	res.count_crtcs = res.count_connectors = res.count_encoders = 8;
	if (xioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs < 1 || res.count_crtcs > 8 ||
	    res.count_connectors > 8) {
		fprintf(stderr, "b6kms: GETRESOURCES failed (%s)\n", strerror(errno));
		return 1;
	}
	printf("crtcs %u connectors %u\n", res.count_crtcs, res.count_connectors);
	for (uint32_t i = 0; i < res.count_connectors; i++) {
		/* first call with count_modes 0: only then does the kernel probe (detect + mode list) */
		memset(&c, 0, sizeof(c));
		c.connector_id = conns[i];
		if (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.count_modes > 16)
			continue;
		uint32_t n = c.count_modes;
		memset(&c, 0, sizeof(c));
		c.connector_id = conns[i];
		c.modes_ptr = (uintptr_t)modes;
		c.count_modes = n;
		if (n && (xioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) || c.count_modes > n))
			continue;
		printf("connector %u type %u status %u modes %u\n", c.connector_id, c.connector_type, c.connection,
		       c.count_modes);
		for (uint32_t m = 0; m < c.count_modes; m++)
			printf("  mode %ux%u@%u clock %u\n", modes[m].hdisplay, modes[m].vdisplay, modes[m].vrefresh,
			       modes[m].clock);
		if (c.connection == 1 && c.count_modes >= 1) {
			found++;
			conn_id = c.connector_id;
			mode = modes[0];
		}
	}
	if (found != 1 || mode.hdisplay != W || mode.vdisplay != H) {
		fprintf(stderr, "b6kms: refused: need exactly one connected %dx%d connector (found %d)\n", W, H, found);
		return 2;
	}
	cd.width = W;
	cd.height = H;
	cd.bpp = 24;
	if (xioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) {
		fprintf(stderr, "b6kms: CREATE_DUMB: %s\n", strerror(errno));
		return 1;
	}
	md.handle = cd.handle;
	if (xioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md)) {
		fprintf(stderr, "b6kms: MAP_DUMB: %s\n", strerror(errno));
		return 1;
	}
	p = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, md.offset);
	if (p == MAP_FAILED) {
		fprintf(stderr, "b6kms: mmap: %s\n", strerror(errno));
		return 1;
	}
	if (cd.pitch < W * 3 || (uint64_t)cd.pitch * H > cd.size) {
		fprintf(stderr, "b6kms: refused: pitch %u size %llu\n", cd.pitch, (unsigned long long)cd.size);
		return 2;
	}
	memset(p, 0, cd.size);
	for (int y = 0; y < H; y++)
		memcpy(p + (size_t)y * cd.pitch, frame + (size_t)y * W * 3, W * 3);
	if (!same(p, cd.pitch) || no_drive(frame)) {
		fprintf(stderr, "b6kms: refused: buffer differs from the frame\n");
		return 2;
	}
	printf("buffer %ux%u pitch %u size %llu: equals frame\n", W, H, cd.pitch, (unsigned long long)cd.size);
	fb.width = W;
	fb.height = H;
	/*
	 * BGR888: mtk RDMA RGB888 | MEM_MODE_INPUT_SWAP (MEM_CON 0x110), the stock driver's setting, so memory
	 * bytes reach DSI in the stock order (docs/m4-display-safety.md, byte order).
	 */
	fb.pixel_format = DRM_FORMAT_BGR888;
	fb.handles[0] = cd.handle;
	fb.pitches[0] = cd.pitch;
	if (xioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb)) {
		fprintf(stderr, "b6kms: ADDFB2: %s\n", strerror(errno));
		return 1;
	}
	sc.crtc_id = crtcs[0];
	sc.fb_id = fb.fb_id;
	sc.set_connectors_ptr = (uintptr_t)&conn_id;
	sc.count_connectors = 1;
	sc.mode = mode;
	sc.mode_valid = 1;
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6kms: SETCRTC: %s\n", strerror(errno));
		return 1;
	}
	printf("scanout on: %s frame, %ld s\n", argc == 3 ? "template" : "zero", hold);
	fflush(stdout);
	sleep((unsigned int)hold);
	int changed = !same(p, cd.pitch);
	memset(&sc, 0, sizeof(sc));
	sc.crtc_id = crtcs[0];
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6kms: disable: %s\n", strerror(errno));
		return 1;
	}
	printf("scanout off; buffer %s during scanout\n", changed ? "CHANGED" : "unchanged");
	return changed ? 3 : 0;
}
