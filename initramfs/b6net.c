/*
 * b6net: IP tunnel to the host over a USB serial port (second ACM function, ttyGS1).
 *
 * The kernel's RNDIS gadget drops every host packet (docs/first-boot.md) and has no ECM/NCM or
 * PPP_ASYNC, but it has TUN. b6net moves IP packets between a TUN interface and the serial port,
 * framed with SLIP (RFC 1055). The host side is tools/b6net.py (same framing).
 *
 * Usage: b6net [-s /dev/ttyGS1] [-i usbnet0] [-f FD]
 *   -s  serial port (default /dev/ttyGS1); reopened after errors (host unplugged)
 *   -i  TUN interface name (default usbnet0); configured by the OpenRC service
 *   -f  use the inherited packet socket FD instead of a TUN device (self-test)
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <linux/if.h>
#include <linux/if_tun.h>

#define SLIP_END 0xC0
#define SLIP_ESC 0xDB
#define SLIP_ESC_END 0xDC
#define SLIP_ESC_ESC 0xDD
#define MTU 1500
#define MAXPKT 2048

/* Encode one packet: END, escaped data, END. out must hold 2 * n + 2 bytes. */
static size_t slip_encode(const uint8_t *in, size_t n, uint8_t *out)
{
	size_t o = 0;
	out[o++] = SLIP_END;
	for (size_t i = 0; i < n; i++) {
		if (in[i] == SLIP_END) { out[o++] = SLIP_ESC; out[o++] = SLIP_ESC_END; }
		else if (in[i] == SLIP_ESC) { out[o++] = SLIP_ESC; out[o++] = SLIP_ESC_ESC; }
		else out[o++] = in[i];
	}
	out[o++] = SLIP_END;
	return o;
}

struct slip_dec { uint8_t buf[MAXPKT]; size_t len; int esc, overflow; };

/* Feed one byte; returns 1 when a non-empty, complete packet is in d->buf / d->len. */
static int slip_feed(struct slip_dec *d, uint8_t c)
{
	if (c == SLIP_END) {
		int done = d->len > 0 && !d->overflow;
		if (!done) d->len = 0;
		d->esc = d->overflow = 0;
		return done;
	}
	if (d->esc) {
		d->esc = 0;
		c = c == SLIP_ESC_END ? SLIP_END : c == SLIP_ESC_ESC ? SLIP_ESC : c;
	} else if (c == SLIP_ESC) {
		d->esc = 1;
		return 0;
	}
	if (d->len < sizeof d->buf) d->buf[d->len++] = c;
	else d->overflow = 1;
	return 0;
}

#ifndef B6NET_SELFTEST
static int open_tun(const char *name)
{
	int fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
	if (fd < 0 && errno == ENOENT) {             /* no node from mdev: misc 10:200 */
		mkdir("/dev/net", 0755);
		if (mknod("/dev/net/tun", S_IFCHR | 0600, makedev(10, 200)) == 0)
			fd = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
	}
	if (fd < 0) { perror("b6net: /dev/net/tun"); return -1; }
	struct ifreq ifr;
	memset(&ifr, 0, sizeof ifr);
	ifr.ifr_flags = IFF_TUN | IFF_NO_PI;
	snprintf(ifr.ifr_name, IFNAMSIZ, "%s", name);
	if (ioctl(fd, TUNSETIFF, &ifr) < 0) { perror("b6net: TUNSETIFF"); close(fd); return -1; }
	return fd;
}

static int open_serial(const char *path)
{
	int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return -1;
	struct termios t;
	if (tcgetattr(fd, &t) == 0) {
		cfmakeraw(&t);
		tcsetattr(fd, TCSANOW, &t);
	}
	return fd;
}

/*
 * The interface has a carrier only while the host's side (tools/b6net.py) is heard: it sends an empty frame every
 * 5 s. Without one, systemd-resolved would ask the host's DNS forwarder that is not there, again and again.
 */
#define HOST_GONE_MS 15000
static int carrier = -1;
static long long heard;

static long long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void set_carrier(int tun, int on)
{
	if (on == carrier) return;
	carrier = on;
	ioctl(tun, TUNSETCARRIER, &on);              /* fails on the test's socket: only the interface has one */
	fprintf(stderr, "b6net: host %s\n", on ? "connected" : "not there");
}

/* Write a whole frame; give up after 1 s without progress (host not reading): the next frame
 * starts with END, so the receiver resynchronises. */
static int write_frame(int fd, const uint8_t *p, size_t n)
{
	while (n) {
		ssize_t w = write(fd, p, n);
		if (w > 0) { p += w; n -= (size_t)w; continue; }
		if (w < 0 && errno != EAGAIN && errno != EINTR) return -1;
		struct pollfd q = { fd, POLLOUT, 0 };
		if (poll(&q, 1, 1000) == 0) return 0;
	}
	return 0;
}

int main(int argc, char **argv)
{
	const char *ser_path = "/dev/ttyGS1", *ifname = "usbnet0";
	int c, tun = -1;
	while ((c = getopt(argc, argv, "s:i:f:")) != -1) {
		switch (c) {
		case 's': ser_path = optarg; break;
		case 'i': ifname = optarg; break;
		case 'f': tun = atoi(optarg); ifname = "fd"; break;
		default:
			fprintf(stderr, "usage: b6net [-s serial] [-i ifname] [-f fd]\n");
			return 2;
		}
	}
	if (tun < 0 && (tun = open_tun(ifname)) < 0) return 1;
	fprintf(stderr, "b6net: %s <-> %s (SLIP)\n", ifname, ser_path);
	static struct slip_dec dec;
	static uint8_t pkt[MAXPKT], frame[2 * MAXPKT + 2], rbuf[4096];
	int ser = -1;
	set_carrier(tun, 0);
	for (;;) {
		if (ser < 0) {
			set_carrier(tun, 0);
			ser = open_serial(ser_path);
			if (ser < 0) { sleep(1); continue; }
			dec.len = 0; dec.esc = dec.overflow = 0;
		}
		struct pollfd p[2] = { { tun, POLLIN, 0 }, { ser, POLLIN, 0 } };
		int wait = carrier ? (int)(heard + HOST_GONE_MS - now_ms()) : -1;
		if (carrier && wait <= 0) { set_carrier(tun, 0); wait = -1; }
		if (poll(p, 2, wait) < 0) { if (errno == EINTR) continue; break; }
		if (p[0].revents & (POLLHUP | POLLERR)) break;            /* test socket closed */
		if (p[0].revents & POLLIN) {
			ssize_t n = read(tun, pkt, sizeof pkt);
			if (n == 0) break;
			if (n > 0 && write_frame(ser, frame, slip_encode(pkt, (size_t)n, frame)) < 0) {
				close(ser);
				ser = -1;
				continue;
			}
		}
		if (p[1].revents & (POLLIN | POLLHUP | POLLERR)) {
			ssize_t n = read(ser, rbuf, sizeof rbuf);
			if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
			if (n <= 0) { close(ser); ser = -1; sleep(1); continue; }
			heard = now_ms();
			set_carrier(tun, 1);
			for (ssize_t i = 0; i < n; i++)
				if (slip_feed(&dec, rbuf[i])) {
					if (write(tun, dec.buf, dec.len) < 0 && errno != EINVAL && errno != EIO)
						perror("b6net: write to tun");
					dec.len = 0;
				}
		}
	}
	return 0;
}

#else
#include <assert.h>

int main(void)
{
	uint8_t in[] = { 0x45, SLIP_END, 0x01, SLIP_ESC, SLIP_ESC_END, 0x00 }, out[2 * sizeof in + 2];
	size_t n = slip_encode(in, sizeof in, out);
	const uint8_t want[] = { SLIP_END, 0x45, SLIP_ESC, SLIP_ESC_END, 0x01, SLIP_ESC, SLIP_ESC_ESC,
				 SLIP_ESC_END, 0x00, SLIP_END };
	assert(n == sizeof want && !memcmp(out, want, n));
	static struct slip_dec d;
	int got = 0;
	for (size_t i = 0; i < n; i++) got += slip_feed(&d, out[i]);
	assert(got == 1 && d.len == sizeof in && !memcmp(d.buf, in, sizeof in));
	d.len = 0;
	assert(!slip_feed(&d, SLIP_END) && !slip_feed(&d, SLIP_END));   /* empty frames ignored */
	for (int i = 0; i < MAXPKT + 10; i++) slip_feed(&d, 0x11);      /* oversize: dropped */
	assert(!slip_feed(&d, SLIP_END) && d.len == 0);
	assert(!slip_feed(&d, 0x22) && slip_feed(&d, SLIP_END) && d.len == 1 && d.buf[0] == 0x22);
	printf("b6net self-test OK\n");
	return 0;
}
#endif
