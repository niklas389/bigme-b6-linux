/*
 * einkd client helpers (header-only). Protocol: einkd_proto.h.
 *
 *   struct einkd_conn c;
 *   if (einkd_connect(&c, EINKD_ROLE_APP, 0, "myapp") < 0) ...   // HELLO + CONFIGURE, surface mapped
 *   c.mem[y * c.stride + x] = 0;                                  // draw (Y8)
 *   einkd_damage(&c, x, y, w, h, EINKD_RF_AUTO);
 *   poll(c.fd) -> einkd_recv(&c, &msg): INPUT, VISIBLE, HIDDEN, PREPARE_SLEEP, RESUMED, CONFIGURE
 *
 * Control clients: einkd_connect(&c, EINKD_ROLE_CONTROL, 0, "einkctl"), then einkd_ctl().
 */
#ifndef EINKD_CLIENT_H
#define EINKD_CLIENT_H
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "einkd_proto.h"

struct einkd_conn {
	int fd;
	uint32_t surface;
	int x, y, w, h, stride;        /* screen position and size of the surface */
	uint8_t *mem;                  /* stride * h bytes, Y8 */
	size_t len;
};

static inline const char *einkd_sock_path(void)
{
	const char *p = getenv("EINKD_SOCK");
	return p && *p ? p : EINKD_SOCK_PATH;
}

static inline void einkd_hdr_init(struct einkd_hdr *h, int type, size_t len)
{
	h->magic = EINKD_MAGIC2;
	h->type = (uint16_t)type;
	h->len = (uint16_t)len;
}

/* Receive one message (blocking unless the socket is non-blocking). Returns its type, 0 on EOF,
 * -1 on error. */
static inline int einkd_recv(struct einkd_conn *c, union einkd_msg *m)
{
	ssize_t n = recv(c->fd, m, sizeof *m, 0);
	if (n == 0) return 0;
	if (n < (ssize_t)sizeof m->h || m->h.magic != EINKD_MAGIC2) {
		if (n >= 0) errno = EPROTO;
		return -1;
	}
	return m->h.type;
}

static inline int einkd_map(struct einkd_conn *c, const struct einkd_configure *cf)
{
	if (c->mem) munmap(c->mem, c->len);
	c->mem = NULL;
	c->surface = cf->surface;
	c->x = cf->x; c->y = cf->y; c->w = cf->w; c->h = cf->h_; c->stride = cf->stride;
	c->len = (size_t)c->stride * (size_t)c->h;
	char path[sizeof cf->shm + 1];
	memcpy(path, cf->shm, sizeof cf->shm);
	path[sizeof cf->shm] = 0;
	int fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) return -1;
	void *p = mmap(NULL, c->len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (p == MAP_FAILED) return -1;
	c->mem = (uint8_t *)p;
	return 0;
}

static inline int einkd_connect(struct einkd_conn *c, int role, uint32_t flags, const char *name)
{
	memset(c, 0, sizeof *c);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strncpy(a.sun_path, einkd_sock_path(), sizeof a.sun_path - 1);
	c->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (c->fd < 0) return -1;
	if (connect(c->fd, (struct sockaddr *)&a, sizeof a) < 0) goto fail;
	struct einkd_hello h;
	memset(&h, 0, sizeof h);
	einkd_hdr_init(&h.h, EINKD_HELLO, sizeof h);
	h.version = EINKD_PROTO_VERSION;
	h.role = (uint16_t)role;
	h.flags = flags;
	strncpy(h.name, name ? name : "", sizeof h.name - 1);
	if (send(c->fd, &h, sizeof h, 0) != (ssize_t)sizeof h) goto fail;
	if (role == EINKD_ROLE_CONTROL) return 0;
	union einkd_msg m;
	int t = einkd_recv(c, &m);
	if (t != EINKD_CONFIGURE) { if (t >= 0) errno = EPROTO; goto fail; }
	if (einkd_map(c, &m.configure) < 0) goto fail;
	return 0;
fail:
	{ int e = errno; close(c->fd); c->fd = -1; errno = e; }
	return -1;
}

/* w = h = 0: whole surface */
static inline int einkd_damage(struct einkd_conn *c, int x, int y, int w, int h, int refresh)
{
	struct einkd_damage d;
	memset(&d, 0, sizeof d);
	einkd_hdr_init(&d.h, EINKD_DAMAGE, sizeof d);
	d.x = (uint16_t)x; d.y = (uint16_t)y; d.w = (uint16_t)w; d.h_ = (uint16_t)h;
	d.refresh = (uint16_t)refresh;
	return send(c->fd, &d, sizeof d, 0) == (ssize_t)sizeof d ? 0 : -1;
}

static inline int einkd_sleep_ready(struct einkd_conn *c, uint32_t serial)
{
	struct einkd_sleep s;
	memset(&s, 0, sizeof s);
	einkd_hdr_init(&s.h, EINKD_SLEEP_READY, sizeof s);
	s.serial = serial;
	return send(c->fd, &s, sizeof s, 0) == (ssize_t)sizeof s ? 0 : -1;
}

/* Control request; waits for the reply (up to timeout_ms). Returns the reply status (0 = ok),
 * -1 on transport error. */
/* CTL with optional text (NULL = none); waits for CTL_REPLY. Returns its status or -1. */
static inline int einkd_ctl_text(struct einkd_conn *c, int op, int arg, const char *text,
				 struct einkd_ctl_reply *reply, int timeout_ms)
{
	struct einkd_ctl_text q;
	memset(&q, 0, sizeof q);
	size_t len = sizeof(struct einkd_ctl);
	if (text) {
		size_t n = strlen(text);
		if (n >= sizeof q.text) { errno = E2BIG; return -1; }
		memcpy(q.text, text, n);
		len += n + 1;
	}
	einkd_hdr_init(&q.h, EINKD_CTL, len);
	q.op = (uint16_t)op;
	q.arg = (uint16_t)arg;
	if (send(c->fd, &q, len, 0) != (ssize_t)len) return -1;
	for (;;) {
		struct pollfd p = { c->fd, POLLIN, 0 };
		int r = poll(&p, 1, timeout_ms);
		if (r == 0) { errno = ETIMEDOUT; return -1; }
		if (r < 0) { if (errno == EINTR) continue; return -1; }
		union einkd_msg m;
		int t = einkd_recv(c, &m);
		if (t <= 0) { if (t == 0) errno = ECONNRESET; return -1; }
		if (t == EINKD_CTL_REPLY) {
			if (reply) *reply = m.reply;
			return m.reply.status;
		}
	}
}

static inline int einkd_ctl(struct einkd_conn *c, int op, int arg, struct einkd_ctl_reply *reply,
			    int timeout_ms)
{
	return einkd_ctl_text(c, op, arg, NULL, reply, timeout_ms);
}

static inline void einkd_close(struct einkd_conn *c)
{
	if (c->mem) munmap(c->mem, c->len);
	if (c->fd >= 0) close(c->fd);
	c->mem = NULL;
	c->fd = -1;
}

#endif
