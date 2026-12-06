/*
 * b6prop: Android property shim for MediaTek daemons in the /opt/android chroot (no Android init,
 * no property service). Replaces libcutils' property_get / property_set with a text file of
 * "key=value" lines, /data/vendor/b6prop (inside the chroot). Loaded with
 *   LD_PRELOAD=/system/lib64/libb6prop.so (64-bit daemons: wmt_loader, wmt_launcher, wlan_assistant)
 * Freestanding: raw aarch64 syscalls only, no libc, so it does not depend on bionic's ABI.
 * Concurrent property_set calls are serialised with an flock on the file.
 *
 * Build: rootfs/android-chroot.sh (aarch64-linux-gnu-gcc -shared -nostdlib -ffreestanding).
 * Host self-test: tools/tests/test_b6prop.py builds it natively (-DB6PROP_HOSTTEST, libc syscalls).
 */
#ifndef B6PROP_PATH
#define B6PROP_PATH "/data/vendor/b6prop"
#endif
#define VALUE_MAX 92               /* PROPERTY_VALUE_MAX */
#define FILE_MAX 16384

typedef unsigned long size_t;
typedef long ssize_t;

#ifdef B6PROP_HOSTTEST
#include <fcntl.h>
#include <stdio.h>
#include <sys/file.h>
#include <unistd.h>
static long sys_open(const char *p, int fl, int mode) { return open(p, fl, mode); }
static long sys_read(int fd, void *b, size_t n) { return read(fd, b, n); }
static long sys_write(int fd, const void *b, size_t n) { return write(fd, b, n); }
static long sys_close(int fd) { return close(fd); }
static long sys_flock(int fd, int op) { return flock(fd, op); }
static long sys_ftruncate(int fd, long len) { return ftruncate(fd, len); }
static long sys_lseek(int fd, long off, int wh) { return lseek(fd, off, wh); }
#define O_FLAGS_RW (O_RDWR | O_CREAT)
#define O_FLAGS_RD O_RDONLY
#define LOCK_EXCL LOCK_EX
#define LOCK_SHARED LOCK_SH
#else
/* aarch64 Linux syscall numbers and flags */
#define SYS_openat 56
#define SYS_close 57
#define SYS_lseek 62
#define SYS_read 63
#define SYS_write 64
#define SYS_flock 32
#define SYS_ftruncate 46
#define AT_FDCWD (-100)
#define O_FLAGS_RW (02 | 0100 | 02000000)      /* O_RDWR | O_CREAT | O_CLOEXEC */
#define O_FLAGS_RD (0 | 02000000)
#define LOCK_SHARED 1
#define LOCK_EXCL 2

static long sc(long n, long a, long b, long c, long d)
{
	register long x8 __asm__("x8") = n;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	__asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3) : "memory", "cc");
	return x0;
}
static long sys_open(const char *p, int fl, int mode) { return sc(SYS_openat, AT_FDCWD, (long)p, fl, mode); }
static long sys_read(int fd, void *b, size_t n) { return sc(SYS_read, fd, (long)b, (long)n, 0); }
static long sys_write(int fd, const void *b, size_t n) { return sc(SYS_write, fd, (long)b, (long)n, 0); }
static long sys_close(int fd) { return sc(SYS_close, fd, 0, 0, 0); }
static long sys_flock(int fd, int op) { return sc(SYS_flock, fd, op, 0, 0); }
static long sys_ftruncate(int fd, long len) { return sc(SYS_ftruncate, fd, len, 0, 0); }
static long sys_lseek(int fd, long off, int wh) { return sc(SYS_lseek, fd, off, wh, 0); }
#endif

static size_t slen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, const char *s, size_t n) { size_t i = 0; for (; i + 1 < n && s[i]; i++) d[i] = s[i]; d[i] = 0; }

/* Read the whole file into buf (NUL-terminated); returns its length, 0 if missing. */
static long load(int fd, char *buf)
{
	long n = 0, r;
	while (n < FILE_MAX - 1 && (r = sys_read(fd, buf + n, (size_t)(FILE_MAX - 1 - n))) > 0) n += r;
	buf[n] = 0;
	return n;
}

/* Find "key=" at a line start; returns the value start and its length via *len, or 0. */
static const char *lookup(const char *buf, const char *key, size_t *len)
{
	size_t k = slen(key);
	for (const char *l = buf; *l;) {
		size_t i = 0;
		while (i < k && l[i] == key[i]) i++;
		if (i == k && l[i] == '=') {
			const char *v = l + k + 1, *e = v;
			while (*e && *e != '\n') e++;
			*len = (size_t)(e - v);
			return v;
		}
		while (*l && *l != '\n') l++;
		if (*l) l++;
	}
	return 0;
}

__attribute__((visibility("default"))) int property_get(const char *key, char *value, const char *def)
{
	static char buf[FILE_MAX];          /* daemons are single-threaded around properties; see flock */
	size_t len = 0;
	const char *v = 0;
	long fd = sys_open(B6PROP_PATH, O_FLAGS_RD, 0);
	if (fd >= 0) {
		sys_flock((int)fd, LOCK_SHARED);
		load((int)fd, buf);
		sys_close((int)fd);
		v = lookup(buf, key, &len);
	}
	if (!v) {
		if (!def) { value[0] = 0; return 0; }
		scpy(value, def, VALUE_MAX);
		return (int)slen(value);
	}
	if (len > VALUE_MAX - 1) len = VALUE_MAX - 1;
	for (size_t i = 0; i < len; i++) value[i] = v[i];
	value[len] = 0;
	return (int)len;
}

__attribute__((visibility("default"))) int property_set(const char *key, const char *value)
{
	static char buf[FILE_MAX], out[FILE_MAX];
	size_t k = slen(key), vl = value ? slen(value) : 0;
	if (!k || vl >= VALUE_MAX) return -1;
	for (size_t i = 0; i < k; i++) if (key[i] == '=' || key[i] == '\n') return -1;
	for (size_t i = 0; i < vl; i++) if (value[i] == '\n') return -1;
	long fd = sys_open(B6PROP_PATH, O_FLAGS_RW, 0644);
	if (fd < 0) return -1;
	sys_flock((int)fd, LOCK_EXCL);
	load((int)fd, buf);
	/* copy every other line, then append key=value */
	size_t o = 0;
	for (const char *l = buf; *l;) {
		const char *e = l;
		while (*e && *e != '\n') e++;
		size_t n = (size_t)(e - l);
		int same = n > k && l[k] == '=';
		for (size_t i = 0; same && i < k; i++) same = l[i] == key[i];
		if (!same && n && o + n + 1 < FILE_MAX) {
			for (size_t i = 0; i < n; i++) out[o++] = l[i];
			out[o++] = '\n';
		}
		l = *e ? e + 1 : e;
	}
	int ret = -1;
	if (o + k + vl + 2 < FILE_MAX) {
		for (size_t i = 0; i < k; i++) out[o++] = key[i];
		out[o++] = '=';
		for (size_t i = 0; i < vl; i++) out[o++] = value[i];
		out[o++] = '\n';
		sys_lseek((int)fd, 0, 0);
		sys_ftruncate((int)fd, 0);
		ret = sys_write((int)fd, out, o) == (long)o ? 0 : -1;
	}
	sys_close((int)fd);             /* releases the lock */
	return ret;
}

#ifdef B6PROP_HOSTTEST
#include <string.h>
#include <assert.h>
int main(void)
{
	char v[VALUE_MAX];
	unlink(B6PROP_PATH);
	assert(property_get("a.b", v, "def") == 3 && !strcmp(v, "def"));
	assert(property_get("a.b", v, NULL) == 0 && v[0] == 0);
	assert(property_set("vendor.connsys.driver.ready", "yes") == 0);
	assert(property_set("persist.vendor.connsys.chipid", "0x6765") == 0);
	assert(property_set("vendor.connsys.driver.ready", "no") == 0);       /* replaced, not appended */
	assert(property_get("vendor.connsys.driver.ready", v, "") == 2 && !strcmp(v, "no"));
	assert(property_get("persist.vendor.connsys.chipid", v, "") == 6 && !strcmp(v, "0x6765"));
	assert(property_get("vendor.connsys", v, "x") == 1 && !strcmp(v, "x"));   /* prefix is no match */
	assert(property_set("bad=key", "1") == -1 && property_set("k", "a\nb") == -1);
	char big[200];
	memset(big, 'x', sizeof big - 1);
	big[sizeof big - 1] = 0;
	assert(property_set("k", big) == -1);
	assert(property_set("empty", "") == 0 && property_get("empty", v, "d") == 0 && v[0] == 0);
	FILE *f = fopen(B6PROP_PATH, "r");
	char all[256];
	size_t n = fread(all, 1, sizeof all - 1, f);
	all[n] = 0;
	fclose(f);
	assert(!strcmp(all, "persist.vendor.connsys.chipid=0x6765\nvendor.connsys.driver.ready=no\nempty=\n"));
	printf("b6prop self-test OK\n");
	return 0;
}
#endif
