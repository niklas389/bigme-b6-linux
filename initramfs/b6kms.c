/*
 * b6kms: M4-1 scanout test for the mainline display path (RDMA0 -> DSI0 -> ICN6211), rails off.
 *
 * Puts up ONE all-zero frame buffer (= the stock idle frame: no drive data and no control lines,
 * docs/eink-driver.md) for HOLD seconds, then disables the CRTC. Nothing else is ever scanned out.
 * Refuses unless the device has exactly one connected connector whose mode is 432 x 1089 (the e-ink timing).
 * The buffer is checked to be all zero right before the modeset.
 *
 * Usage: b6kms HOLD       HOLD 1..60 s. Exit: 0 ok, 1 I/O failure, 2 usage or refused.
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

	if (argc != 2 || (hold = strtol(argv[1], &end, 10), *end) || hold < 1 || hold > 60) {
		fprintf(stderr, "usage: b6kms HOLD (1..60 s)\n");
		return 2;
	}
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
	memset(p, 0, cd.size);
	for (uint64_t i = 0; i < cd.size; i++)
		if (p[i]) {
			fprintf(stderr, "b6kms: refused: buffer not zero at %llu\n", (unsigned long long)i);
			return 2;
		}
	printf("buffer %ux%u pitch %u size %llu: all zero\n", W, H, cd.pitch, (unsigned long long)cd.size);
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
	printf("scanout on: zero frame, %ld s\n", hold);
	fflush(stdout);
	sleep((unsigned int)hold);
	memset(&sc, 0, sizeof(sc));
	sc.crtc_id = crtcs[0];
	if (xioctl(fd, DRM_IOCTL_MODE_SETCRTC, &sc)) {
		fprintf(stderr, "b6kms: disable: %s\n", strerror(errno));
		return 1;
	}
	printf("scanout off\n");
	return 0;
}
