/*
 * wpa_supplicant control interface for the Settings app (header-only; docs/settings-app.md step 4).
 * The same protocol as wpa_cli: a unix datagram socket, one request per datagram, the reply text back.
 * Talking to the socket directly (not running wpa_cli) keeps a passphrase out of process arguments
 * and logs; it goes only to wpa_supplicant, which stores it in its 0600 config (save_config).
 * Env: B6_WPA_CTRL (control socket, default /run/wpa_supplicant/wlan0).
 */
#ifndef B6_WPA_H
#define B6_WPA_H
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static inline const char *wpa_path(void)
{
	const char *p = getenv("B6_WPA_CTRL");
	return p && *p ? p : "/run/wpa_supplicant/wlan0";
}

static inline int wpa_available(void) { return access(wpa_path(), F_OK) == 0; }

/* Send cmd, reply (NUL-terminated) into out. Returns the reply length, -1 on error or timeout. */
static inline int wpa_request(const char *cmd, char *out, size_t n)
{
	static int seq;
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_un me = { .sun_family = AF_UNIX }, to = { .sun_family = AF_UNIX };
	snprintf(me.sun_path, sizeof me.sun_path, "/tmp/b6-settings-wpa-%d-%d", (int)getpid(), seq++);
	snprintf(to.sun_path, sizeof to.sun_path, "%s", wpa_path());
	unlink(me.sun_path);
	int r = -1;
	if (bind(fd, (struct sockaddr *)&me, sizeof me) == 0) {
		if (connect(fd, (struct sockaddr *)&to, sizeof to) == 0 && send(fd, cmd, strlen(cmd), 0) >= 0) {
			struct pollfd p = { .fd = fd, .events = POLLIN };
			while (poll(&p, 1, 3000) > 0) {
				ssize_t k = recv(fd, out, n - 1, 0);
				if (k < 0) break;
				out[k] = 0;
				if (out[0] == '<') continue;          /* an unsolicited event: not ours */
				r = (int)k;
				break;
			}
		}
		unlink(me.sun_path);
	}
	close(fd);
	if (r < 0 && n) out[0] = 0;
	return r;
}

/* Request that answers "OK"; 0 if it did. */
static inline int wpa_ok(const char *cmd)
{
	char r[64];
	return wpa_request(cmd, r, sizeof r) >= 2 && !strncmp(r, "OK", 2) ? 0 : -1;
}

/* Value of "key=" in a STATUS reply into out ("" if absent). */
static inline void wpa_field(const char *reply, const char *key, char *out, size_t n)
{
	size_t kl = strlen(key);
	out[0] = 0;
	for (const char *l = reply; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		if (!strncmp(l, key, kl) && l[kl] == '=') {
			const char *v = l + kl + 1, *e = strchr(v, '\n');
			size_t m = e ? (size_t)(e - v) : strlen(v);
			if (m >= n) m = n - 1;
			memcpy(out, v, m);
			out[m] = 0;
			return;
		}
	}
}

/* SSID as SCAN_RESULTS prints it (wpa_supplicant printf_encode: \\ \" \e \n \r \t \xNN) -> bytes.
 * Returns the length, -1 if invalid or longer than 32. */
static inline int wpa_ssid_decode(const char *s, unsigned char *out)
{
	int n = 0;
	while (*s) {
		int c = (unsigned char)*s++;
		if (c == '\\') {
			switch (*s) {
			case '\\': c = '\\'; s++; break;
			case '"': c = '"'; s++; break;
			case 'e': c = 27; s++; break;
			case 'n': c = '\n'; s++; break;
			case 'r': c = '\r'; s++; break;
			case 't': c = '\t'; s++; break;
			case 'x': {
				unsigned v;
				if (sscanf(s + 1, "%2x", &v) != 1 || !s[1] || !s[2]) return -1;
				c = (int)v;
				s += 3;
				break;
			}
			default: return -1;
			}
		}
		if (n >= 32) return -1;
		out[n++] = (unsigned char)c;
	}
	return n;
}

/* An SSID as wpa_supplicant prints it (escaped) -> text to show: decoded; control characters as '?';
 * not valid UTF-8 (or not decodable): the escaped form as it is. */
static inline void wpa_ssid_text(const char *s, char *out, size_t size)
{
	unsigned char raw[32];
	int n = wpa_ssid_decode(s, raw);
	int ok = n >= 0;
	for (int i = 0; ok && i < n; ) {                 /* UTF-8 check */
		unsigned c = raw[i];
		int k = c < 0x80 ? 0 : (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : -1;
		if (k < 0 || (k == 1 && c < 0xc2) || i + k >= n + (k ? 0 : 1)) { ok = 0; break; }
		for (int j = 1; j <= k; j++) if ((raw[i + j] & 0xc0) != 0x80) ok = 0;
		i += k + 1;
	}
	if (!ok) { snprintf(out, size, "%s", s); return; }
	size_t o = 0;
	for (int i = 0; i < n && o + 1 < size; i++) out[o++] = raw[i] < 0x20 || raw[i] == 0x7f ? '?' : (char)raw[i];
	out[o] = 0;
}

/* bytes -> lowercase hex (SET_NETWORK ssid takes hex without quotes: any SSID, no quoting issues) */
static inline void wpa_hex(const unsigned char *b, int n, char *out)
{
	for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
	out[2 * n] = 0;
}

/* Signal in dBm -> 0..100 % (-100 dBm = 0, -50 dBm and better = 100; the usual rough scale). */
static inline int wpa_quality(int dbm)
{
	int q = 2 * (dbm + 100);
	return q < 0 ? 0 : q > 100 ? 100 : q;
}

#endif
