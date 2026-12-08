/*
 * b6slot: A/B slot metadata (AOSP struct bootloader_control, "BCAB") in the misc partition, which is
 * `para` on the B6, at offset 0x800 (docs/bootloader.md).
 *
 * LK decrements tries_remaining of the booted slot on every boot that is not marked successful and
 * falls back to the other slot at 0 (seen 2026-12-06). Android marks its slot successful through the
 * boot-control HAL; `b6slot mark` does the same for our Linux: successful_boot = 1,
 * tries_remaining = 1 (as AOSP libboot_control), CRC32 updated. Nothing else is touched; nothing is
 * written if the slot is already marked.
 * `b6slot set-active _a|_b` does what LK's `fastboot set_active` did (compared 2026-12-07, docs/bootloader.md):
 * active suffix field = the slot, its priority 15 and tries 7, its successful bit unchanged; the other
 * slot's priority lowered to 14 if it was 15. Used by the power menu's "Slot A" (_a).
 * `b6slot set-active -t N _a` = trial boot: tries N (1..7) and successful 0, so LK counts the boots down and
 * falls back to the other slot when they are used up (mainline test kernels, docs/mainline.md).
 *
 * Usage: b6slot [-d device] [-s _a|_b] status|mark
 *        b6slot [-d device] set-active [-t N] _a|_b
 *   -d  block device or file holding misc (default: partition named "para", found via sysfs)
 *   -s  slot suffix (default: androidboot.slot_suffix from /proc/cmdline)
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define OFF 0x800
#define MAGIC 0x42414342u          /* "BCAB" */

static uint32_t crc32(const uint8_t *p, size_t n)
{
	uint32_t c = 0xffffffffu;
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & -(c & 1));
	}
	return ~c;
}

static int find_para(char *out, size_t n)
{
	glob_t g;
	int found = -1;
	if (glob("/sys/class/block/*/uevent", 0, NULL, &g) != 0) return -1;
	for (size_t i = 0; i < g.gl_pathc && found < 0; i++) {
		FILE *f = fopen(g.gl_pathv[i], "r");
		char line[128], dev[128] = "";
		int match = 0;
		if (!f) continue;
		while (fgets(line, sizeof line, f)) {
			line[strcspn(line, "\n")] = 0;
			if (!strcmp(line, "PARTNAME=para")) match = 1;
			if (!strncmp(line, "DEVNAME=", 8)) snprintf(dev, sizeof dev, "%s", line + 8);
		}
		fclose(f);
		if (match && dev[0] && (size_t)snprintf(out, n, "/dev/%.100s", dev) < n) found = 0;
	}
	globfree(&g);
	return found;
}

static int cmdline_suffix(char *out)
{
	char buf[4096];
	FILE *f = fopen("/proc/cmdline", "r");
	if (!f) return -1;
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	buf[n] = 0;
	const char *p = strstr(buf, "androidboot.slot_suffix=");
	if (!p) return -1;
	p += strlen("androidboot.slot_suffix=");
	if (p[0] != '_' || (p[1] != 'a' && p[1] != 'b')) return -1;
	out[0] = p[0]; out[1] = p[1]; out[2] = 0;
	return 0;
}

static void show(const uint8_t *b)
{
	printf("active suffix %.2s, crc ok\n", (const char *)b);
	for (int s = 0; s < 2; s++) {
		uint8_t m = b[12 + 2 * s];
		printf("slot %c: priority %d, tries %d, successful %d, verity_corrupted %d\n", 'a' + s,
		       m & 15, (m >> 4) & 7, m >> 7, b[13 + 2 * s] & 1);
	}
}

int main(int argc, char **argv)
{
	char dev[128] = "", suffix[3] = "";
	int c, trial = 0;
	while ((c = getopt(argc, argv, "+d:s:")) != -1) {
		if (c == 'd') snprintf(dev, sizeof dev, "%s", optarg);
		else if (c == 's' && (!strcmp(optarg, "_a") || !strcmp(optarg, "_b"))) strcpy(suffix, optarg);
		else goto usage;
	}
	if (optind >= argc) goto usage;
	const char *cmd = argv[optind];
	int mark = !strcmp(cmd, "mark"), activate = !strcmp(cmd, "set-active");
	if (activate) {
		int i = optind + 1;
		if (i + 1 < argc && !strcmp(argv[i], "-t")) {
			char *e;
			long t = strtol(argv[i + 1], &e, 10);
			if (*e || t < 1 || t > 7) goto usage;
			trial = (int)t;
			i += 2;
		}
		if (i != argc - 1 || (strcmp(argv[i], "_a") && strcmp(argv[i], "_b"))) goto usage;
		strcpy(suffix, argv[i]);
	} else if (optind != argc - 1 || (!mark && strcmp(cmd, "status"))) {
		goto usage;
	}
	if (!dev[0] && find_para(dev, sizeof dev) < 0) { fprintf(stderr, "b6slot: no partition named para\n"); return 1; }
	int fd = open(dev, mark || activate ? O_RDWR | O_SYNC : O_RDONLY);
	if (fd < 0) { fprintf(stderr, "b6slot: %s: %s\n", dev, strerror(errno)); return 1; }
	uint8_t b[32];
	if (pread(fd, b, sizeof b, OFF) != (ssize_t)sizeof b) { fprintf(stderr, "b6slot: read failed\n"); return 1; }
	uint32_t magic = (uint32_t)b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
	uint32_t crc = (uint32_t)b[28] | b[29] << 8 | b[30] << 16 | (uint32_t)b[31] << 24;
	if (magic != MAGIC || b[8] != 1 || crc != crc32(b, 28)) {
		fprintf(stderr, "b6slot: no valid bootloader_control at %s+0x%x, not touching it\n", dev, OFF);
		return 1;
	}
	if (!mark && !activate) { show(b); return 0; }
	if (!suffix[0] && cmdline_suffix(suffix) < 0) { fprintf(stderr, "b6slot: slot unknown (no -s, no cmdline)\n"); return 1; }
	int s = suffix[1] - 'a';
	uint8_t m = b[12 + 2 * s];
	if (activate) {
		uint8_t o = b[12 + 2 * (1 - s)];
		if ((o & 15) >= 15) b[12 + 2 * (1 - s)] = (uint8_t)((o & ~15) | 14);
		b[12 + 2 * s] = trial ? (uint8_t)(trial << 4 | 15) : (uint8_t)((m & 0x80) | 7 << 4 | 15);
		b[0] = '_';
		b[1] = (uint8_t)suffix[1];
	} else if ((m >> 7) == 1 && ((m >> 4) & 7) > 0) {
		printf("b6slot: slot %c already marked successful\n", 'a' + s);
		return 0;
	} else {
		b[12 + 2 * s] = (uint8_t)((m & 15) | 1 << 4 | 1 << 7);
	}
	crc = crc32(b, 28);
	for (int i = 0; i < 4; i++) b[28 + i] = (uint8_t)(crc >> (8 * i));
	uint8_t check[32];
	if (pwrite(fd, b, sizeof b, OFF) != (ssize_t)sizeof b || fsync(fd) != 0 ||
	    pread(fd, check, sizeof check, OFF) != (ssize_t)sizeof check || memcmp(b, check, sizeof b)) {
		fprintf(stderr, "b6slot: write failed\n");
		return 1;
	}
	if (activate) printf("b6slot: slot %c active%s (0x%02x -> 0x%02x)\n", 'a' + s, trial ? ", trial boot" : "", m,
			     b[12 + 2 * s]);
	else printf("b6slot: slot %c marked successful (0x%02x -> 0x%02x)\n", 'a' + s, m, b[12 + 2 * s]);
	return 0;
usage:
	fprintf(stderr, "usage: b6slot [-d device] [-s _a|_b] status|mark\n"
			"       b6slot [-d device] set-active [-t TRIES] _a|_b\n");
	return 2;
}
