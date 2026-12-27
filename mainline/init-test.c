/*
 * Test init for the mainline milestones (docs/mainline.md). M1: mounts the pseudo file systems,
 * writes what the kernel found (CPUs, memory, LK's command line and reserved memory, devices, watchdog) to the
 * kernel log, which goes to ramoops (pstore console), waits so that late drivers probe, then reboots. The next
 * boot (slot B, after the trial boot of slot A is used up) shows the log in /sys/fs/pstore/console-ramoops-0.
 * M2a: also reports the eMMC (partitions) and mounts the Linux partition (PARTNAME=linux) read-only with
 * "noload" (no journal replay: nothing is written) to list its root. No identifiers (CID, serial) are logged.
 * M2b: then sets up a configfs USB gadget (CDC ACM) and runs a busybox shell on /dev/ttyGS0, respawned when
 * it exits. If no USB host configures the gadget within 120 s, it reboots as in M1 (back to slot B).
 * The shell runs chrooted in the Alpine partition, mounted read-only with "noload" at /alpine (/dev, /proc, /sys
 * bound in, tmpfs on /tmp and /run): Alpine tools without touching the V1 system. Falls back to busybox.
 * M4-3 (R10): the kernel starts the watchdog at probe (patch 0014) and feeds it until a child of init named
 * "b6wdping" opens /dev/watchdog and takes over (ping every 10 s, timeout 31 s, nowayout). If the pinger stops,
 * exits or is killed (close without effect: nowayout), or the kernel hangs, the pretimeout IRQ at ~16 s panics
 * (panic notifiers drop the EPD rails) and the hardware resets at ~32 s at the latest. Test: `kill -STOP`.
 * E3b: the gadget has a second ACM port (ttyGS1: b6net, IP over USB). If partition "super" (p42) holds an ext4
 * root marked as the mainline root (/etc/b6-mainline and /sbin/init present), init moves /dev, /proc and /sys
 * into it and switches to its /sbin/init (Alpine, OpenRC; its own shell on ttyGS0). The watchdog pinger keeps
 * running across the switch. Without that root, or on any failure, the test shell above as before.
 * D1 (docs/debian.md): p42 may hold a second root in /debian (Debian, systemd). /b6root.once on p42 ("debian")
 * selects it for one boot (renamed to /b6root.used before the switch: the next boot is Alpine again);
 * otherwise /b6root ("debian") selects it for every boot. The chosen root needs /etc/b6-mainline and /sbin/init
 * too, else Alpine. Debian's root is /debian bound over /newroot (p42 itself stays mounted underneath).
 2026-12-13 (one root): the main root is partition "linux" (p50, grown over userdata); the init counts its boots
 * in /b6boot.count there (Debian's b6-boot-ok removes it) and uses the rescue root on "super" (p42) after
 * BOOT_TRIES unsuccessful boots, with /b6root.once = "rescue" on the main root, or when the main root is missing.
 * Static, libc only.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <linux/watchdog.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

static int kmsg = -1;

static void say(const char *fmt, ...)
{
	char b[1024];
	va_list ap;
	int n = snprintf(b, sizeof b, "<5>b6-m1: ");
	va_start(ap, fmt);
	n += vsnprintf(b + n, sizeof b - n, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof b - 1)
		n = sizeof b - 1;
	if (kmsg >= 0 && write(kmsg, b, n) < 0)
		return;		/* nowhere left to report to */
}

/* each line of a text file, prefixed with tag */
static void file(const char *tag, const char *path, int max_lines)
{
	FILE *f = fopen(path, "r");
	char line[900];
	int n = 0;
	if (!f) {
		say("%s: (%s missing)\n", tag, path);
		return;
	}
	while (n < max_lines && fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		say("%s: %s\n", tag, line);
		n++;
	}
	fclose(f);
}

/* binary DT property as hex words */
static void prop(const char *tag, const char *path)
{
	unsigned char b[64];
	char out[200] = "";
	int fd = open(path, O_RDONLY), n, o = 0;
	if (fd < 0) {
		say("%s: (missing)\n", tag);
		return;
	}
	n = read(fd, b, sizeof b);
	close(fd);
	for (int i = 0; i + 3 < n && o < (int)sizeof out - 10; i += 4)
		o += snprintf(out + o, sizeof out - o, "%02x%02x%02x%02x ", b[i], b[i + 1], b[i + 2], b[i + 3]);
	say("%s: %s\n", tag, out);
}

static void dir(const char *tag, const char *path, int show_driver)
{
	DIR *d = opendir(path);
	struct dirent *e;
	char line[900] = "";
	int o = 0, n = 0;
	if (!d) {
		say("%s: (%s missing)\n", tag, path);
		return;
	}
	while ((e = readdir(d))) {
		char p[512], drv[256] = "";
		if (e->d_name[0] == '.')
			continue;
		if (show_driver) {
			snprintf(p, sizeof p, "%s/%s/driver", path, e->d_name);
			ssize_t l = readlink(p, drv, sizeof drv - 1);
			drv[l > 0 ? l : 0] = 0;
		}
		char *dn = strrchr(drv, '/');
		o += snprintf(line + o, sizeof line - o, "%s%s%s ", e->d_name, dn ? "=" : "", dn ? dn + 1 : "");
		n++;
		if (o > 700) {
			say("%s: %s\n", tag, line);
			o = 0;
			line[0] = 0;
		}
	}
	closedir(d);
	if (o)
		say("%s: %s\n", tag, line);
	say("%s: %d entries\n", tag, n);
}

/* /dev name of the eMMC partition with PARTNAME=name, from /sys/class/block/<dev>/uevent (never one of an SD
 * card, mmcblk1, whatever its partitions are called) */
static int find_part(const char *name, char *out, size_t len)
{
	DIR *d = opendir("/sys/class/block");
	struct dirent *e;
	char path[300], line[128], want[80];
	int found = 0;
	if (!d)
		return 0;
	snprintf(want, sizeof(want), "PARTNAME=%s", name);
	while (!found && (e = readdir(d))) {
		FILE *f;
		if (strncmp(e->d_name, "mmcblk0p", 8))
			continue;
		snprintf(path, sizeof(path), "/sys/class/block/%s/uevent", e->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		while (fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\n")] = 0;
			if (!strcmp(line, want)) {
				snprintf(out, len, "/dev/%.48s", e->d_name);
				found = 1;
				break;
			}
		}
		fclose(f);
	}
	closedir(d);
	return found;
}

static void storage(void)
{
	char dev[64];
	file("partitions", "/proc/partitions", 70);
	file("mmc name", "/sys/class/mmc_host/mmc0/mmc0:0001/name", 1);
	file("mmc type", "/sys/class/mmc_host/mmc0/mmc0:0001/type", 1);
	file("mmc ios", "/sys/kernel/debug/mmc0/ios", 12);
	if (!find_part("linux", dev, sizeof(dev))) {
		say("linux partition: not found\n");
		return;
	}
	mkdir("/mnt", 0755);
	if (mount(dev, "/mnt", "ext4", MS_RDONLY, "noload")) {
		say("linux partition %s: mount failed (%m)\n", dev);
		return;
	}
	say("linux partition %s: mounted read-only\n", dev);
	dir("linux root", "/mnt", 0);
	file("alpine-release", "/mnt/etc/alpine-release", 1);
	umount("/mnt");
}

static int wr(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY), ok;
	if (fd < 0) {
		say("gadget: open %s failed (%m)\n", path);
		return -1;
	}
	ok = write(fd, val, strlen(val)) == (ssize_t)strlen(val);
	if (!ok)
		say("gadget: write %s failed (%m)\n", path);
	close(fd);
	return ok ? 0 : -1;
}

#define G "/sys/kernel/config/usb_gadget/b6"

/* CDC ACM gadget on the first UDC; returns 0 when bound */
static int gadget(char *udc, size_t len)
{
	DIR *d;
	struct dirent *e;
	udc[0] = 0;
	mkdir("/sys/kernel/config", 0755);
	mount("configfs", "/sys/kernel/config", "configfs", 0, NULL);
	if ((d = opendir("/sys/class/udc"))) {
		while ((e = readdir(d)))
			if (e->d_name[0] != '.')
				snprintf(udc, len, "%.60s", e->d_name);
		closedir(d);
	}
	if (!udc[0]) {
		say("gadget: no UDC\n");
		return -1;
	}
	mkdir(G, 0755);
	mkdir(G "/strings/0x409", 0755);
	mkdir(G "/configs/c.1", 0755);
	mkdir(G "/configs/c.1/strings/0x409", 0755);
	if ((mkdir(G "/functions/acm.GS0", 0755) && errno != EEXIST) ||
	    (mkdir(G "/functions/acm.GS1", 0755) && errno != EEXIST)) {
		say("gadget: acm function failed (%m)\n");
		return -1;
	}
	wr(G "/idVendor", "0x1d6b");		/* Linux Foundation, multifunction composite gadget (test id) */
	wr(G "/idProduct", "0x0104");
	wr(G "/bcdUSB", "0x0200");
	wr(G "/strings/0x409/manufacturer", "Bigme");
	wr(G "/strings/0x409/product", "B6");
	wr(G "/strings/0x409/serialnumber", "b6-mainline");
	wr(G "/configs/c.1/strings/0x409/configuration", "acm");
	if (symlink(G "/functions/acm.GS0", G "/configs/c.1/acm.GS0") && errno != EEXIST)
		say("gadget: acm.GS0: %s\n", strerror(errno));
	if (symlink(G "/functions/acm.GS1", G "/configs/c.1/acm.GS1") && errno != EEXIST)	/* E3b: b6net */
		say("gadget: acm.GS1: %s\n", strerror(errno));
	if (wr(G "/UDC", udc))
		return -1;
	say("gadget: CDC ACM bound to %s\n", udc);
	return 0;
}

/*
 * This reader's VCOM (panel voltage, different for every panel): the text in its own partition `vcom` (0x200-byte
 * MediaTek header, then e.g. "-1234\n") to the PMIC driver, which compares it with the boot loader's value. Done here
 * and not by a root file system, so that every root (main, rescue, any package version) fits the kernel. The value
 * is not logged. Returns the length of the text in out, 0 = not a valid partition.
 */
static int vcom_text(const unsigned char *b, size_t n, char *out, size_t len)
{
	static const unsigned char magic[4] = { 0x88, 0x16, 0x88, 0x58 };
	unsigned size, i, k = 0;

	if (n < 0x210 || memcmp(b, magic, 4))
		return 0;
	size = b[4] | b[5] << 8 | b[6] << 16 | (unsigned)b[7] << 24;
	if (size < 4 || size > 8)
		return 0;
	b += 0x200;
	for (i = 0; i < size && b[i] && b[i] != '\n' && b[i] != '\r'; i++) {
		if (i ? b[i] < '0' || b[i] > '9' : b[i] != '-')
			return 0;
		if (k + 1 >= len)
			return 0;
		out[k++] = b[i];
	}
	out[k] = 0;
	return k >= 4 ? (int)k : 0;
}

#define EPD_DRV "/sys/bus/i2c/drivers/b6-epd-pmic"

static void panel_vcom(void)
{
	unsigned char b[0x400];
	char dev[64], txt[16], path[320] = "";
	struct dirent *e;
	ssize_t n = -1;
	DIR *d;
	int fd, i, ok;

	for (i = 0; i < 50 && !find_part("vcom", dev, sizeof(dev)); i++)	/* partitions appear one by one */
		usleep(20000);
	if (i == 50) {
		say("vcom: no partition: no display\n");
		return;
	}
	if ((fd = open(dev, O_RDONLY | O_CLOEXEC)) >= 0) {
		n = read(fd, b, sizeof(b));
		close(fd);
	}
	if (n != (ssize_t)sizeof(b) || !vcom_text(b, n, txt, sizeof(txt))) {
		say("vcom: partition %s not valid: no display\n", dev);
		return;
	}
	if ((d = opendir(EPD_DRV))) {
		while ((e = readdir(d)))
			if (strstr(e->d_name, "-0068"))
				snprintf(path, sizeof(path), EPD_DRV "/%s/vcom", e->d_name);
		closedir(d);
	}
	if (!path[0] || (fd = open(path, O_WRONLY | O_CLOEXEC)) < 0) {
		say("vcom: no panel supply driver: no display\n");
		return;
	}
	ok = write(fd, txt, strlen(txt)) == (ssize_t)strlen(txt);
	say(ok ? "vcom: accepted\n" : "vcom: refused (%m): no display\n");
	close(fd);
}

/* Alpine root for the shell: read-only, nothing written; 0 when usable */
static int alpine(void)
{
	char dev[64];
	static const char *const bind[] = { "dev", "proc", "sys" };
	unsigned i;
	if (!find_part("linux", dev, sizeof(dev)))
		return -1;
	mkdir("/alpine", 0755);
	if (mount(dev, "/alpine", "ext4", MS_RDONLY, "noload")) {
		say("alpine: mount %s failed (%m)\n", dev);
		return -1;
	}
	for (i = 0; i < sizeof(bind) / sizeof(bind[0]); i++) {
		char src[16], dst[32];
		snprintf(src, sizeof(src), "/%s", bind[i]);
		snprintf(dst, sizeof(dst), "/alpine/%s", bind[i]);
		if (mount(src, dst, NULL, MS_BIND | MS_REC, NULL))
			say("alpine: bind %s failed (%m)\n", dst);
	}
	mount("tmpfs", "/alpine/tmp", "tmpfs", 0, "mode=1777");
	mount("tmpfs", "/alpine/run", "tmpfs", 0, "mode=755");
	/* our tools (initramfs /bin: busybox, b6i2cget) at /run/b6bin inside the chroot */
	mkdir("/alpine/run/b6bin", 0755);
	if (mount("/bin", "/alpine/run/b6bin", NULL, MS_BIND, NULL))
		say("alpine: bind /run/b6bin failed (%m)\n");
	/* M4-2 frame files (initramfs /frames) at /run/b6frames */
	mkdir("/alpine/run/b6frames", 0755);
	if (mount("/frames", "/alpine/run/b6frames", NULL, MS_BIND, NULL))
		say("alpine: bind /run/b6frames failed (%m)\n");
	say("alpine: %s read-only at /alpine, shell chrooted\n", dev);
	return 0;
}

static int have_alpine;

/* first word of a small file ("debian") into out; 0 if absent or empty */
static int read_word(const char *path, char *out, size_t n)
{
	int fd = open(path, O_RDONLY);
	ssize_t r;

	out[0] = 0;
	if (fd < 0)
		return 0;
	r = read(fd, out, n - 1);
	close(fd);
	if (r <= 0)
		return 0;
	out[r] = 0;
	out[strcspn(out, " \t\r\n")] = 0;
	return out[0] != 0;
}

/* D1 (legacy p42 layout): 1 = Debian in /newroot/debian selected by /b6root[.once] */
static int pick_debian(void)
{
	char sel[16];
	int once = read_word("/newroot/b6root.once", sel, sizeof(sel));

	if (once) {
		if (rename("/newroot/b6root.once", "/newroot/b6root.used")) {
			say("mainroot: cannot consume b6root.once (%m)\n");
			return 0;
		}
		sync();
	} else if (!read_word("/newroot/b6root", sel, sizeof(sel))) {
		return 0;
	}
	if (strcmp(sel, "debian") || access("/newroot/debian/etc/b6-mainline", F_OK) ||
	    access("/newroot/debian/sbin/init", X_OK))
		return 0;
	say("mainroot: Debian in /debian (%s)\n", once ? "once" : "b6root");
	return 1;
}

static int is_root(const char *dir)
{
	char p[64];

	snprintf(p, sizeof(p), "%s/etc/b6-mainline", dir);
	if (access(p, F_OK))
		return 0;
	snprintf(p, sizeof(p), "%s/sbin/init", dir);
	return !access(p, X_OK);
}

/*
 * Main root (partition "linux") with a boot counter: /b6boot.count on it counts boots that did not reach the
 * good state (Debian's b6-boot-ok removes it). At BOOT_TRIES started boots without success, or with
 * /b6root.once = "rescue" (consumed), the rescue root on "super" (p42) is used instead. Returns 1 with the main
 * root mounted at /newroot.
 */
#define BOOT_TRIES 2
static int main_root(void)
{
	char dev[64], sel[16], cnt[16];
	int n = 0, fd;

	if (!find_part("linux", dev, sizeof(dev)))
		return 0;
	mkdir("/newroot", 0755);
	if (mount(dev, "/newroot", "ext4", MS_NOATIME, NULL)) {
		say("mainroot: mount %s failed (%m): rescue\n", dev);
		return 0;
	}
	if (!is_root("/newroot")) {
		say("mainroot: %s is not a mainline root: rescue\n", dev);
		goto out;
	}
	if (read_word("/newroot/b6root.once", sel, sizeof(sel)) && !strcmp(sel, "rescue")) {
		unlink("/newroot/b6root.once");
		sync();
		say("mainroot: rescue requested (b6root.once)\n");
		goto out;
	}
	if (read_word("/newroot/b6boot.count", cnt, sizeof(cnt)))
		n = atoi(cnt);
	if (n >= BOOT_TRIES) {
		say("mainroot: %d boots of %s without success: rescue\n", n, dev);
		goto out;
	}
	fd = open("/newroot/b6boot.count", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		dprintf(fd, "%d\n", n + 1);
		fsync(fd);
		close(fd);
	}
	say("mainroot: main root %s (boot %d of %d)\n", dev, n + 1, BOOT_TRIES);
	return 1;
out:
	umount("/newroot");
	return 0;
}

/* rescue root on "super" (p42); the legacy layout (Alpine with Debian in /debian) still works there */
static int rescue_root(void)
{
	char dev[64];

	if (!find_part("super", dev, sizeof(dev)))
		return 0;
	mkdir("/newroot", 0755);
	if (mount(dev, "/newroot", "ext4", MS_NOATIME, NULL)) {
		say("mainroot: mount %s failed (%m): test shell\n", dev);
		return 0;
	}
	if (!is_root("/newroot")) {
		say("mainroot: %s is not a mainline root: test shell\n", dev);
		umount("/newroot");
		return 0;
	}
	if (pick_debian() && mount("/newroot/debian", "/newroot", NULL, MS_BIND, NULL))
		say("mainroot: bind /debian failed (%m)\n");
	say("mainroot: rescue root %s\n", dev);
	return 1;
}

/* switch to the main root (else the rescue root); returns only on failure (nothing changed then) */
static void mainroot(void)
{
	static const char *const mv[] = { "/dev", "/proc", "/sys" };
	unsigned i;

	if (!main_root() && !rescue_root())
		return;
	for (i = 0; i < sizeof(mv) / sizeof(mv[0]); i++) {
		char dst[32];

		snprintf(dst, sizeof(dst), "/newroot%s", mv[i]);
		mkdir(dst, 0755);
		if (mount(mv[i], dst, NULL, MS_MOVE, NULL)) {
			say("mainroot: move %s failed (%m): test shell\n", mv[i]);
			while (i-- > 0) {		/* back as it was */
				snprintf(dst, sizeof(dst), "/newroot%s", mv[i]);
				mount(dst, mv[i], NULL, MS_MOVE, NULL);
			}
			umount("/newroot");
			umount("/newroot");		/* a bind over p42 */
			return;
		}
	}
	say("mainroot: switching\n");
	if (kmsg >= 0)
		close(kmsg);
	if (chdir("/newroot") || mount(".", "/", NULL, MS_MOVE, NULL) || chroot(".") || chdir("/"))
		_exit(1);			/* half switched: no way back; panic -> reset */
	execl("/sbin/init", "init", (char *)NULL);
	_exit(1);
}

static pid_t shell(void)
{
	pid_t pid = fork();
	if (pid == 0) {
		int fd;
		setsid();
		fd = open("/dev/ttyGS0", O_RDWR);
		if (fd < 0)
			_exit(1);
		ioctl(fd, TIOCSCTTY, 0);
		dup2(fd, 0);
		dup2(fd, 1);
		dup2(fd, 2);
		if (fd > 2)
			close(fd);
		setenv("PATH", "/bin:/sbin:/usr/bin:/usr/sbin:/run/b6bin", 1);
		setenv("HOME", "/", 1);
		setenv("TERM", "vt100", 1);
		setenv("PS1", "b6-mainline# ", 1);
		if (have_alpine && !chroot("/alpine") && !chdir("/"))
			execl("/bin/sh", "sh", (char *)NULL);
		execl("/bin/busybox", "sh", (char *)NULL);
		_exit(127);
	}
	return pid;
}

static void udc_state(const char *udc, char *out, size_t len)
{
	char path[128];
	FILE *f;
	snprintf(path, sizeof(path), "/sys/class/udc/%s/state", udc);
	out[0] = 0;
	if ((f = fopen(path, "r"))) {
		if (fgets(out, len, f))
			out[strcspn(out, "\n")] = 0;
		fclose(f);
	}
}

/* EPD PMIC control pins and frontlight enable, read-only (docs/m4-display-safety.md, M4-0) */
static void epd_pins(void)
{
	FILE *f = fopen("/sys/kernel/debug/pinctrl/10005000.pinctrl-pinctrl_paris/pins", "r");
	char line[256];
	if (!f) {
		say("epd pins: (pinctrl debugfs missing)\n");
		return;
	}
	while (fgets(line, sizeof line, f)) {
		int pin;
		if (sscanf(line, "pin %d ", &pin) == 1 &&
		    (pin == 19 || pin == 20 || pin == 25 || pin == 26 || pin == 43 || pin == 45 || pin == 72)) {
			line[strcspn(line, "\n")] = 0;
			say("epd pins: %s\n", line);
		}
	}
	fclose(f);
}

static void report(const char *when)
{
	epd_pins();
	struct utsname u;
	say("---- %s ----\n", when);
	if (!uname(&u))
		say("uname: %s %s %s\n", u.sysname, u.release, u.machine);
	file("cmdline", "/proc/cmdline", 4);
	file("cpus", "/sys/devices/system/cpu/online", 1);
	file("meminfo", "/proc/meminfo", 3);
	file("iomem", "/proc/iomem", 40);
	prop("dt memory", "/proc/device-tree/memory@40000000/reg");
	dir("dt reserved", "/proc/device-tree/reserved-memory", 0);
	dir("dt chosen", "/proc/device-tree/chosen", 0);
	dir("platform", "/sys/bus/platform/devices", 1);
	dir("pstore", "/sys/fs/pstore", 0);
	file("wdt state", "/sys/class/watchdog/watchdog0/state", 1);
	file("wdt timeout", "/sys/class/watchdog/watchdog0/timeout", 1);
	file("interrupts", "/proc/interrupts", 30);
	storage();
}

static void wdt_pinger(void)
{
	pid_t pid = fork();
	int fd, t = 0;

	if (pid) {
		if (pid < 0)
			say("watchdog: fork failed (%m)\n");
		return;
	}
	prctl(PR_SET_NAME, "b6wdping", 0, 0, 0);
	fd = open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		say("watchdog: open /dev/watchdog failed (%m): not running\n");
		_exit(1);
	}
	ioctl(fd, WDIOC_GETTIMEOUT, &t);
	say("watchdog: started by pid %d, timeout %d s, ping every 10 s\n", (int)getpid(), t);
	for (;;) {
		ioctl(fd, WDIOC_KEEPALIVE, 0);
		sleep(10);
	}
}

/*
 * Until 2026-12-13 a fixed sleep(10) here (M1: late drivers). Every driver has probed by ~0.8 s and the init starts
 * at ~2.5 s: wait only until the USB controller and a root partition exist (100 ms polls, at most 10 s as before).
 */
static void wait_ready(void)
{
	char dev[64];
	int i;

	for (i = 0; i < 100; i++) {
		DIR *d = opendir("/sys/class/udc");
		struct dirent *e;
		int udc = 0;

		while (d && (e = readdir(d)))
			if (e->d_name[0] != '.')
				udc = 1;
		if (d)
			closedir(d);
		if (udc && (find_part("linux", dev, sizeof(dev)) || find_part("super", dev, sizeof(dev))))
			break;
		usleep(100000);
	}
	say("ready after %d ms\n", i * 100);
}

int main(void)
{
	mkdir("/dev", 0755);
	mkdir("/proc", 0755);
	mkdir("/sys", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	/* E3a: ptys for einkterm, shared memory for einkd's client surfaces (before the chroot binds /dev) */
	mkdir("/dev/pts", 0755);
	mount("devpts", "/dev/pts", "devpts", 0, "ptmxmode=0666,mode=620");
	mkdir("/dev/shm", 01777);
	mount("tmpfs", "/dev/shm", "tmpfs", 0, "mode=1777");
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mkdir("/sys/fs/pstore", 0755);
	mount("pstore", "/sys/fs/pstore", "pstore", 0, NULL);
	mount("debugfs", "/sys/kernel/debug", "debugfs", 0, NULL);
	kmsg = open("/dev/kmsg", O_WRONLY);
	say("init started (mainline M1/M2)\n");
	{
		pid_t pid = fork();
		if (pid == 0) {
			execl("/bin/busybox", "busybox", "--install", "-s", (char *)NULL);
			_exit(127);
		}
		if (pid > 0)
			waitpid(pid, NULL, 0);
	}
	wdt_pinger();
	report("at init");
	wait_ready();
	panel_vcom();			/* before any root starts einkd */
	{
		char udc[64], st[64] = "";
		int i, up = 0;
		if (!gadget(udc, sizeof(udc))) {
			mainroot();		/* E3b: gadget bound; returns only without a usable mainline root */
			for (i = 0; i < 120 && !up; i++) {
				udc_state(udc, st, sizeof(st));
				up = !strcmp(st, "configured");
				if (!up)
					sleep(1);
			}
			say("gadget: state after %d s: %s\n", i, st);
		}
		report("before shell/reboot");
		if (up) {
			have_alpine = !alpine();
			say("serial shell on ttyGS0; leave with 'reboot -f'\n");
			for (;;) {
				pid_t pid = shell();
				while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR)
					;
				sleep(1);
			}
		}
	}
	say("rebooting\n");
	sync();
	reboot(RB_AUTOBOOT);
	for (;;)
		pause();
}
