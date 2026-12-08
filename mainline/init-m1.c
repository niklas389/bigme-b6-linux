/*
 * init for mainline milestone M1 (docs/mainline.md): no console, no storage. Mounts the pseudo file systems,
 * writes what the kernel found (CPUs, memory, LK's command line and reserved memory, devices, watchdog) to the
 * kernel log, which goes to ramoops (pstore console), waits so that late drivers probe, then reboots. The next
 * boot (slot B, after the trial boot of slot A is used up) shows the log in /sys/fs/pstore/console-ramoops-0.
 * Static, libc only.
 */
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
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
	if (kmsg >= 0)
		write(kmsg, b, n);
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

static void report(const char *when)
{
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
}

int main(void)
{
	mkdir("/dev", 0755);
	mkdir("/proc", 0755);
	mkdir("/sys", 0755);
	mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
	mount("proc", "/proc", "proc", 0, NULL);
	mount("sysfs", "/sys", "sysfs", 0, NULL);
	mkdir("/sys/fs/pstore", 0755);
	mount("pstore", "/sys/fs/pstore", "pstore", 0, NULL);
	kmsg = open("/dev/kmsg", O_WRONLY);
	say("init started (mainline M1)\n");
	report("at init");
	sleep(20);
	report("after 20 s");
	say("rebooting\n");
	sync();
	reboot(RB_AUTOBOOT);
	for (;;)
		pause();
}
