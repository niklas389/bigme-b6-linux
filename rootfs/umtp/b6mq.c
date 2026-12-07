/*
 * b6mq: POSIX message queues for umtprd on a kernel without CONFIG_POSIX_MQUEUE (the B6's stock
 * 4.19; mq_open fails with ENOSYS and umtprd exits). Loaded with LD_PRELOAD by the b6-usb service.
 *
 * A queue "/name" becomes the FIFO /run/b6mq.name, opened O_RDWR (never blocks, never sees EOF).
 * umtprd uses its queue as a single-instance lock (flock on the descriptor: works on a FIFO) and
 * for "umtprd -cmd:..." (one message per write; messages are short NUL-terminated strings, below
 * PIPE_BUF, so each write is atomic). Message boundaries are not kept if several are queued.
 * Freestanding (raw aarch64 syscalls, no libc), like rootfs/android/b6prop.c: built with the glibc
 * cross compiler, loaded into musl programs. errno is not set on failure.
 *
 * Build: rootfs/build.sh (-shared -nostdlib -ffreestanding). Host self-test: tools/tests/test_b6mq.py
 * (-DB6MQ_HOSTTEST: libc syscalls).
 */
typedef unsigned long size_t;
typedef long ssize_t;
typedef int mqd_t;

#ifndef B6MQ_DIR
#define B6MQ_DIR "/run/b6mq."
#endif

#ifdef B6MQ_HOSTTEST
#define _GNU_SOURCE
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
static long sys_mkfifo(const char *p) { return mknod(p, S_IFIFO | 0600, 0) == 0 ? 0 : -17; }
static long sys_open(const char *p) { return open(p, O_RDWR | O_CLOEXEC); }
static long sys_read(int fd, void *b, size_t n) { return read(fd, b, n); }
static long sys_write(int fd, const void *b, size_t n) { return write(fd, b, n); }
static long sys_close(int fd) { return close(fd); }
static long sys_unlink(const char *p) { return unlink(p); }
#define API static
#else
#define SYS_unlinkat 35
#define SYS_mknodat 33
#define SYS_openat 56
#define SYS_close 57
#define SYS_read 63
#define SYS_write 64
#define AT_FDCWD (-100)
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
static long sys_mkfifo(const char *p) { return sc(SYS_mknodat, AT_FDCWD, (long)p, 0010000 | 0600, 0); }
static long sys_open(const char *p) { return sc(SYS_openat, AT_FDCWD, (long)p, 02 | 02000000, 0); }
static long sys_read(int fd, void *b, size_t n) { return sc(SYS_read, fd, (long)b, (long)n, 0); }
static long sys_write(int fd, const void *b, size_t n) { return sc(SYS_write, fd, (long)b, (long)n, 0); }
static long sys_close(int fd) { return sc(SYS_close, fd, 0, 0, 0); }
static long sys_unlink(const char *p) { return sc(SYS_unlinkat, AT_FDCWD, (long)p, 0, 0); }
#define API __attribute__((visibility("default")))
#endif

/* "/name" -> B6MQ_DIR "name"; 0 if the name is invalid or too long */
static int path(char *out, size_t n, const char *name)
{
	const char *d = B6MQ_DIR;
	size_t o = 0;
	if (!name || name[0] != '/' || !name[1]) return 0;
	for (; *d && o + 1 < n; d++) out[o++] = *d;
	for (name++; *name; name++) {
		if (*name == '/' || o + 1 >= n) return 0;
		out[o++] = *name;
	}
	out[o] = 0;
	return 1;
}

API mqd_t mq_open(const char *name, int oflag, ...)
{
	char p[128];
	(void)oflag;
	if (!path(p, sizeof p, name)) return -1;
	long r = sys_mkfifo(p);
	if (r < 0 && r != -17) return -1;      /* -EEXIST is fine */
	long fd = sys_open(p);
	return fd < 0 ? -1 : (mqd_t)fd;
}

API int mq_send(mqd_t q, const char *msg, size_t len, unsigned prio)
{
	(void)prio;
	return sys_write(q, msg, len) == (long)len ? 0 : -1;
}

API ssize_t mq_receive(mqd_t q, char *msg, size_t len, unsigned *prio)
{
	if (prio) *prio = 0;
	long r = sys_read(q, msg, len);
	return r < 0 ? -1 : r;
}

API int mq_close(mqd_t q) { return sys_close(q) < 0 ? -1 : 0; }

API int mq_unlink(const char *name)
{
	char p[128];
	if (!path(p, sizeof p, name)) return -1;
	return sys_unlink(p) < 0 ? -1 : 0;
}

#ifdef B6MQ_HOSTTEST
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
int main(void)
{
	char buf[64];
	mq_unlink("/b6mqtest");
	mqd_t a = mq_open("/b6mqtest", O_RDWR | O_CREAT, 0600, 0);
	assert(a >= 0);
	assert(flock(a, LOCK_EX | LOCK_NB) == 0);
	mqd_t b = mq_open("/b6mqtest", O_RDWR | O_CREAT, 0600, 0);     /* second instance */
	assert(b >= 0 && flock(b, LOCK_EX | LOCK_NB) != 0);             /* lock held by a */
	assert(mq_send(b, "addstorage:x", 13, 0) == 0);
	unsigned prio = 7;
	assert(mq_receive(a, buf, sizeof buf, &prio) == 13 && prio == 0 && !strcmp(buf, "addstorage:x"));
	assert(mq_open("noslash", 0) == -1 && mq_open("/a/b", 0) == -1 && mq_open("/", 0) == -1);
	assert(mq_close(b) == 0 && mq_close(a) == 0 && mq_unlink("/b6mqtest") == 0);
	printf("b6mq self-test OK\n");
	return 0;
}
#endif
