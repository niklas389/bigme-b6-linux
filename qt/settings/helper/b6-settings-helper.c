/*
 * b6-settings-helper: the root side of the Settings app (docs/system-app.md "Settings"). The app runs as user b6;
 * the few things it needs root for go through this helper, and only these (allowlist, each argument checked):
 *   conf KEY VALUE     /etc/b6-power.conf: AUTO_SLEEP 0|2|5|10|15|30|60, USB_STAY_AWAKE|USB_WAKE|COVER_WAKE yes|no;
 *                      /etc/b6-time.conf: CLOCK_FORMAT 12|24 (shell-style KEY=value, replaced or appended, atomic)
 *   wpa COMMAND        one wpa_supplicant control request (wlan0), allowlisted: STATUS SCAN SCAN_RESULTS
 *                      LIST_NETWORKS ADD_NETWORK SAVE_CONFIG RECONNECT, ENABLE_NETWORK id|all, DISABLE/SELECT/
 *                      REMOVE_NETWORK id, GET_NETWORK id ssid|key_mgmt|ieee80211w (never psk), SET_NETWORK id with
 *                      ssid HEX | psk "8..63 printable ASCII" | key_mgmt (fixed choices) | ieee80211w 0|1|2.
 *                      The passphrase goes only to wpa_supplicant (no argv, no log; ui/wpa.h).
 *   country XX|auto    b6-wifi country (WiFi regulatory country)
 *   apt check|upgrade  apt-get update + simulated upgrade / upgrade -y; output streamed
 * Time zone, clock and language need no helper: timedated/localed, allowed for group b6 by polkit (50-b6.rules).
 *
 * Started by systemd per connection (b6-settings-helper.socket, Accept=yes, socket 0660 root:b6): stdin and
 * stdout are the connection. Run by hand (tests) it serves stdin/stdout the same way.
 * Protocol: request = one line, fields separated by TAB. Reply frames "STATUS<TAB>LEN\n" + LEN bytes, STATUS
 * OK | ERR | OUT (OUT: streamed output, more frames follow; OK/ERR ends the request).
 * Env (tests): B6_POWER_CONF, B6_TIME_CONF, B6_WPA_CTRL (ui/wpa.h), B6_WIFI_CMD (default
 * /usr/local/sbin/b6-wifi), B6_APT (default apt-get), B6_HELPER_ANY_PEER=1 (no peer check: the test's client runs in
 * a user namespace). The helper's environment comes from its unit, never from the client.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../../ui/wpa.h"

static const char *env_or(const char *k, const char *d)
{
	const char *v = getenv(k);
	return v && *v ? v : d;
}

static void frame(const char *st, const char *buf, size_t n)
{
	char h[48];
	int hl = snprintf(h, sizeof h, "%s\t%zu\n", st, n);
	if (write(1, h, (size_t)hl) != hl || (n && write(1, buf, n) != (ssize_t)n)) exit(0);
}

static void reply(const char *st, const char *fmt, ...)
{
	char b[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(b, sizeof b, fmt, ap);
	va_end(ap);
	frame(st, b, n < 0 ? 0 : (size_t)n < sizeof b ? (size_t)n : sizeof b - 1);
}

/* ---- conf ---- */

static int conf_set_at(const char *path, const char *key, const char *val)
{
	static char buf[16384], out[16600];
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0, kl = strlen(key), o = 0;
	if (f) fclose(f);
	buf[n] = 0;
	int done = 0;
	for (char *l = buf; *l;) {
		char *e = strchr(l, '\n');
		size_t len = e ? (size_t)(e - l) + 1 : strlen(l);
		if (!strncmp(l, key, kl) && l[kl] == '=') {
			if (!done) o += (size_t)snprintf(out + o, sizeof out - o, "%s=%s\n", key, val);
			done = 1;
		} else if (o + len < sizeof out) {
			memcpy(out + o, l, len);
			o += len;
		}
		l += len;
	}
	if (!done) {
		if (o && out[o - 1] != '\n') out[o++] = '\n';
		o += (size_t)snprintf(out + o, sizeof out - o, "%s=%s\n", key, val);
	}
	char tmp[600];
	snprintf(tmp, sizeof tmp, "%s.new", path);
	f = fopen(tmp, "w");
	if (!f) return -1;
	int ok = fwrite(out, 1, o, f) == o;
	ok = fclose(f) == 0 && ok;
	if (!ok || rename(tmp, path) < 0) { unlink(tmp); return -1; }
	return 0;
}

static int one_of(const char *v, const char *const *list)
{
	for (; *list; list++) if (!strcmp(v, *list)) return 1;
	return 0;
}

static void do_conf(const char *key, const char *val)
{
	static const char *const yn[] = { "yes", "no", NULL }, *const mins[] = { "0", "2", "5", "10", "15", "30", "60", NULL },
			  *const fmt[] = { "12", "24", NULL };
	const char *path;
	if (!strcmp(key, "AUTO_SLEEP") && one_of(val, mins)) path = env_or("B6_POWER_CONF", "/etc/b6-power.conf");
	else if ((!strcmp(key, "USB_STAY_AWAKE") || !strcmp(key, "USB_WAKE") || !strcmp(key, "COVER_WAKE")) && one_of(val, yn))
		path = env_or("B6_POWER_CONF", "/etc/b6-power.conf");
	else if (!strcmp(key, "CLOCK_FORMAT") && one_of(val, fmt)) path = env_or("B6_TIME_CONF", "/etc/b6-time.conf");
	else { reply("ERR", "not allowed"); return; }
	if (conf_set_at(path, key, val) < 0) reply("ERR", "%s: %s", path, strerror(errno));
	else reply("OK", "");
}

/* ---- wpa ---- */

static int is_id(const char *s)
{
	if (!*s || strlen(s) > 4) return 0;
	for (; *s; s++) if (!isdigit((unsigned char)*s)) return 0;
	return 1;
}

static int is_hex(const char *s)
{
	size_t n = strlen(s);
	if (n < 2 || n > 64 || n % 2) return 0;
	for (; *s; s++) if (!isxdigit((unsigned char)*s)) return 0;
	return 1;
}

/* "passphrase" with 8..63 printable ASCII characters inside the quotes */
static int is_psk(const char *s)
{
	size_t n = strlen(s);
	if (n < 10 || n > 65 || s[0] != '"' || s[n - 1] != '"') return 0;
	for (size_t i = 1; i + 1 < n; i++) if (s[i] < 32 || s[i] > 126) return 0;
	return 1;
}

/* The request allowed? cmd is checked as a whole: verb, then the fixed argument shapes. */
static int wpa_allowed(const char *cmd)
{
	static const char *const plain[] = { "STATUS", "SCAN", "SCAN_RESULTS", "LIST_NETWORKS", "ADD_NETWORK", "SAVE_CONFIG",
					     "RECONNECT", NULL };
	static const char *const km[] = { "NONE", "WPA-PSK", "SAE", "SAE WPA-PSK WPA-PSK-SHA256", NULL },
			  *const pmf[] = { "0", "1", "2", NULL }, *const getf[] = { "ssid", "key_mgmt", "ieee80211w", NULL };
	if (strlen(cmd) > 200 || strpbrk(cmd, "\n\r\t")) return 0;
	if (one_of(cmd, plain)) return 1;
	char verb[24], a[8];
	const char *sp = strchr(cmd, ' ');
	if (!sp || (size_t)(sp - cmd) >= sizeof verb) return 0;
	snprintf(verb, sizeof verb, "%.*s", (int)(sp - cmd), cmd);
	const char *rest = sp + 1;
	if (!strcmp(verb, "ENABLE_NETWORK")) return !strcmp(rest, "all") || is_id(rest);
	if (!strcmp(verb, "DISABLE_NETWORK") || !strcmp(verb, "SELECT_NETWORK") || !strcmp(verb, "REMOVE_NETWORK"))
		return is_id(rest);
	const char *sp2 = strchr(rest, ' ');
	if (!sp2 || (size_t)(sp2 - rest) >= sizeof a) return 0;
	snprintf(a, sizeof a, "%.*s", (int)(sp2 - rest), rest);
	if (!is_id(a)) return 0;
	const char *field = sp2 + 1;
	if (!strcmp(verb, "GET_NETWORK")) return one_of(field, getf);
	if (strcmp(verb, "SET_NETWORK")) return 0;
	const char *sp3 = strchr(field, ' ');
	if (!sp3) return 0;
	size_t fl = (size_t)(sp3 - field);
	const char *val = sp3 + 1;
	if (fl == 4 && !strncmp(field, "ssid", 4)) return is_hex(val);
	if (fl == 3 && !strncmp(field, "psk", 3)) return is_psk(val);
	if (fl == 8 && !strncmp(field, "key_mgmt", 8)) return one_of(val, km);
	if (fl == 10 && !strncmp(field, "ieee80211w", 10)) return one_of(val, pmf);
	return 0;
}

static void do_wpa(char *cmd)
{
	static char r[16384];
	if (!wpa_allowed(cmd)) { reply("ERR", "not allowed"); return; }
	int n = wpa_request(cmd, r, sizeof r);
	memset(cmd, 0, strlen(cmd));                 /* a passphrase: gone from this process */
	if (n < 0) reply("ERR", "wpa_supplicant did not answer");
	else frame("OK", r, (size_t)n);
}

/* ---- commands with output (b6-wifi country, apt) ---- */

/* Run argv with the output streamed as OUT frames; OK with the exit code, ERR if it could not start. */
static void run(char *const argv[], const char *const envp_add[])
{
	int p[2];
	if (pipe(p) < 0) { reply("ERR", "pipe: %s", strerror(errno)); return; }
	pid_t pid = fork();
	if (pid < 0) { reply("ERR", "fork: %s", strerror(errno)); return; }
	if (pid == 0) {
		dup2(p[1], 1);
		dup2(p[1], 2);
		close(p[0]);
		close(p[1]);
		int nul = open("/dev/null", O_RDONLY);
		if (nul >= 0) { dup2(nul, 0); close(nul); }
		for (; envp_add && *envp_add; envp_add++) putenv((char *)*envp_add);
		execvp(argv[0], argv);
		fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	close(p[1]);
	char b[4096];
	ssize_t n;
	while ((n = read(p[0], b, sizeof b)) > 0) frame("OUT", b, (size_t)n);
	close(p[0]);
	int st = 0;
	waitpid(pid, &st, 0);
	reply("OK", "%d", WIFEXITED(st) ? WEXITSTATUS(st) : 128);
}

static void do_country(const char *c)
{
	if (!(strlen(c) == 2 && ((isupper((unsigned char)c[0]) && isupper((unsigned char)c[1])) || !strcmp(c, "00"))) &&
	    strcmp(c, "auto") && *c) { reply("ERR", "not allowed"); return; }
	char *argv[] = { (char *)env_or("B6_WIFI_CMD", "/usr/local/sbin/b6-wifi"), "country", (char *)c, NULL };
	if (!*c) argv[2] = NULL;                     /* query */
	run(argv, NULL);
}

static void do_apt(const char *what)
{
	static const char *const envp[] = { "DEBIAN_FRONTEND=noninteractive", "APT_LISTCHANGES_FRONTEND=none", NULL };
	char *apt = (char *)env_or("B6_APT", "apt-get");
	if (!strcmp(what, "check")) {
		char *u[] = { apt, "-q", "update", NULL }, *s[] = { apt, "-q", "-s", "upgrade", NULL };
		run(u, envp);
		run(s, envp);
	} else if (!strcmp(what, "upgrade")) {
		char *u[] = { apt, "-q", "-y", "-o", "Dpkg::Options::=--force-confold", "upgrade", NULL };
		run(u, envp);
	} else reply("ERR", "not allowed");
}

/* ---- peer ---- */

/* Connection from root or a member of group b6 (the socket's mode already says so; checked again). Not a socket
 * (started by hand): the caller has this process's rights anyway. */
static int peer_ok(void)
{
	struct ucred cr;
	socklen_t l = sizeof cr;
	if (getsockopt(0, SOL_SOCKET, SO_PEERCRED, &cr, &l) < 0) return errno == ENOTSOCK;
	if (getenv("B6_HELPER_ANY_PEER") && !strcmp(getenv("B6_HELPER_ANY_PEER"), "1")) return 1;
	if (cr.uid == 0) return 1;
	struct group *g = getgrnam("b6");
	struct passwd *pw = getpwuid(cr.uid);
	if (!g || !pw) return 0;
	if (pw->pw_gid == g->gr_gid) return 1;
	for (char **m = g->gr_mem; *m; m++) if (!strcmp(*m, pw->pw_name)) return 1;
	return 0;
}

int main(void)
{
	if (!peer_ok()) { reply("ERR", "not allowed"); return 1; }
	static char line[1024];
	size_t n = 0;
	for (;;) {
		ssize_t k = read(0, line + n, 1);
		if (k <= 0) return 0;
		if (line[n] != '\n') {
			if (++n >= sizeof line - 1) { reply("ERR", "too long"); return 1; }
			continue;
		}
		line[n] = 0;
		n = 0;
		char *f[3] = { line, NULL, NULL };
		for (int i = 1; i < 3; i++) { f[i] = f[i - 1] ? strchr(f[i - 1], '\t') : NULL; if (f[i]) *f[i]++ = 0; }
		if (!strcmp(f[0], "ping")) reply("OK", "b6-settings-helper");
		else if (!strcmp(f[0], "conf") && f[1] && f[2]) do_conf(f[1], f[2]);
		else if (!strcmp(f[0], "wpa") && f[1]) do_wpa(f[1]);
		else if (!strcmp(f[0], "country")) do_country(f[1] ? f[1] : "");
		else if (!strcmp(f[0], "apt") && f[1]) do_apt(f[1]);
		else reply("ERR", "unknown request");
		memset(line, 0, sizeof line);
	}
}
