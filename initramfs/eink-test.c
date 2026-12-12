/*
 * eink-test: draw a test pattern on the B6 panel through the stock e-ink driver.
 *
 * Path (docs/eink-driver.md): legacy ION buffer (8-bit gray, Y8) -> dma-buf fd ->
 * ioctl(/dev/mtk_disp_mgr, 0x40444fe4, eink_update_config). The kernel loads the
 * waveform, sets VCOM and drives the panel itself; this program never touches the
 * PMIC or panel timing.
 *
 * Usage: eink-test [-m mode] [-p white|black|gray|halves|bars|rbars|frame|file:PATH] [-a x0,y0,x1,y1]
 *                  [-s WxH] [-b 1|3] [-f format] [-d dither] [-c] [-n]
 *   -m  waveform mode (default 0x04, GC16 by analogy with Allwinner)
 *   -p  file:PATH = raw Y8 layer image, w*h bytes (known images for b6trace captures; -b 1 only)
 *   -a  update area, inclusive (default: whole layer)
 *   -s  layer size (default 1448x1072)
 *   -b  bytes per pixel: 1 = Y8 (default; what the driver reads for format 1), 3 = RGB888
 *   -f  format field (default 1)
 *   -d  dither field (default 0; Bigme uses 3 for Fast/Extreme, 4 for HD)
 *   -c  write "1" to eink_debug/clean_a2 first, as libminiui does
 *   -n  dry run: allocate and fill, but do not send the update
 * Build: aarch64-linux-gnu-gcc -static -Os -o eink-test eink-test.c
 */
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct ion_allocation_data {      /* legacy ION, 4.19 MTK */
	uint64_t len;
	uint64_t align;
	uint32_t heap_id_mask;
	uint32_t flags;
	int32_t handle;
	uint32_t pad;
};
struct ion_fd_data { int32_t handle; int32_t fd; };
struct ion_handle_data { int32_t handle; };

#define ION_IOC_ALLOC 0xc0204900u
#define ION_IOC_FREE  0xc0044901u
#define ION_IOC_SHARE 0xc0084904u

struct eink_update_config {
	uint32_t mode;
	uint32_t x0, y0, x1, y1;       /* inclusive */
	uint32_t dither;
	uint32_t zero24;
	uint32_t saturation, contrast, brightness;   /* overwritten by the kernel */
	int32_t fd;                    /* dma-buf */
	uint32_t format;
	uint32_t layer_x, layer_y;
	uint32_t layer_w, layer_h;
	uint32_t one;
};
_Static_assert(sizeof(struct ion_allocation_data) == 32, "ion_allocation_data");
_Static_assert(sizeof(struct eink_update_config) == 68, "eink_update_config");
_Static_assert(offsetof(struct eink_update_config, fd) == 40, "fd offset");
_Static_assert(offsetof(struct eink_update_config, layer_w) == 56, "layer_w offset");

#define DISP_IOCTL_EINK_UPDATE   0x40444fe4u  /* _IOW('O', 0xe4, 68) */
#define DISP_IOCTL_GET_PANEL     0x40044fe9u  /* _IOW('O', 0xe9, 4), read by libminiui */
#define ION_HEAP_MASK            0x400u       /* as libminiui */
#define ION_FLAGS                3u

static void fill(uint8_t *p, unsigned w, unsigned h, unsigned bpp, const char *pat)
{
	for (unsigned y = 0; y < h; y++)
		for (unsigned x = 0; x < w; x++) {
			uint8_t v;
			if (!strcmp(pat, "black")) v = 0;
			else if (!strcmp(pat, "gray")) v = 0x80;
			else if (!strcmp(pat, "halves")) v = x < w / 2 ? 0 : 0xff;       /* left black */
			else if (!strcmp(pat, "bars")) v = (uint8_t)((x * 16 / w) * 17);  /* 16 gray steps */
			else if (!strcmp(pat, "rbars")) v = (uint8_t)(255 - (x * 16 / w) * 17); /* reversed */
			else if (!strcmp(pat, "frame"))                                   /* border + top-left mark */
				v = (x < 20 || y < 20 || x >= w - 20 || y >= h - 20 ||
				     (x < 200 && y < 100)) ? 0 : 0xff;
			else v = 0xff;
			uint8_t *px = p + ((size_t)y * w + x) * bpp;
			for (unsigned i = 0; i < bpp; i++)
				px[i] = v;
		}
}

int main(int argc, char **argv)
{
	unsigned mode = 0x04, w = 1448, h = 1072, bpp = 1, format = 1, dither = 0, a[4] = {0, 0, 0, 0};
	int have_area = 0, clean_a2 = 0, dry = 0, c;
	const char *pat = "white";

	while ((c = getopt(argc, argv, "m:p:a:s:b:f:d:cn")) != -1) {
		switch (c) {
		case 'm': mode = strtoul(optarg, NULL, 0); break;
		case 'p': pat = optarg; break;
		case 'a': have_area = sscanf(optarg, "%u,%u,%u,%u", &a[0], &a[1], &a[2], &a[3]) == 4; break;
		case 's': if (sscanf(optarg, "%ux%u", &w, &h) != 2) return 2; break;
		case 'b': bpp = strtoul(optarg, NULL, 0); if (bpp != 1 && bpp != 3) return 2; break;
		case 'f': format = strtoul(optarg, NULL, 0); break;
		case 'd': dither = strtoul(optarg, NULL, 0); break;
		case 'c': clean_a2 = 1; break;
		case 'n': dry = 1; break;
		default: fprintf(stderr, "see source header for usage\n"); return 2;
		}
	}
	if (!have_area) { a[0] = 0; a[1] = 0; a[2] = w - 1; a[3] = h - 1; }
	size_t len = ((size_t)w * h * bpp + 4095) & ~(size_t)4095;

	int ion = open("/dev/ion", O_RDWR | O_CLOEXEC);
	if (ion < 0) { perror("open /dev/ion"); return 1; }
	struct ion_allocation_data al = { .len = len, .align = 4096,
		.heap_id_mask = ION_HEAP_MASK, .flags = ION_FLAGS };
	if (ioctl(ion, ION_IOC_ALLOC, &al) < 0) { perror("ION_IOC_ALLOC"); return 1; }
	struct ion_fd_data sh = { .handle = al.handle };
	if (ioctl(ion, ION_IOC_SHARE, &sh) < 0) { perror("ION_IOC_SHARE"); return 1; }
	uint8_t *buf = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, sh.fd, 0);
	if (buf == MAP_FAILED) { perror("mmap"); return 1; }
	if (!strncmp(pat, "file:", 5)) {
		FILE *f = fopen(pat + 5, "rb");
		if (bpp != 1 || !f || fread(buf, 1, (size_t)w * h, f) != (size_t)w * h) { fprintf(stderr, "%s: need %u bytes\n", pat + 5, w * h); return 2; }
		fclose(f);
	} else {
		fill(buf, w, h, bpp, pat);
	}
	printf("ion: handle=%d fd=%d len=%zu, pattern %s %ux%u, %u byte/px\n", al.handle, sh.fd, len, pat, w, h, bpp);

	int disp = open("/dev/mtk_disp_mgr", O_RDWR | O_CLOEXEC);
	if (disp < 0) { perror("open /dev/mtk_disp_mgr"); return 1; }
	int panel = 0;
	int r = ioctl(disp, DISP_IOCTL_GET_PANEL, &panel);
	printf("panel type ioctl: ret=%d type=%d\n", r, panel);

	if (clean_a2) {
		int f = open("/sys/kernel/debug/eink_debug/clean_a2", O_RDWR | O_CLOEXEC);
		if (f < 0 || write(f, "1", 1) != 1) perror("clean_a2");
		if (f >= 0) close(f);
	}

	struct eink_update_config cfg = {
		.mode = mode & ~0x400u, .x0 = a[0], .y0 = a[1], .x1 = a[2], .y1 = a[3], .dither = dither,
		.fd = sh.fd, .format = format, .layer_w = w, .layer_h = h, .one = 1,
	};
	printf("update: mode=0x%x dither=%u area=(%u,%u)~(%u,%u)%s\n", cfg.mode, dither, a[0], a[1], a[2], a[3],
	       dry ? " [dry run]" : "");
	if (!dry) {
		r = ioctl(disp, DISP_IOCTL_EINK_UPDATE, &cfg);
		printf("EINK_UPDATE ret=%d errno=%d (the kernel returns 0 even on failure; check dmesg)\n",
		       r, r < 0 ? errno : 0);
		usleep(1500 * 1000);   /* keep the buffer alive while the driver processes it */
	}

	munmap(buf, len);
	close(sh.fd);
	struct ion_handle_data fr = { .handle = al.handle };
	ioctl(ion, ION_IOC_FREE, &fr);
	close(ion);
	close(disp);
	return 0;
}
