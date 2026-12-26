/*
 * Layouts of external keyboards (Bluetooth): evdev key code + modifiers -> text (UTF-8). Used by einkd only, the
 * clients get the finished text (EINKD_KEY). No dead keys: ^ ´ ` are typed as they are.
 */
#ifndef EINKD_KEYMAP_H
#define EINKD_KEYMAP_H
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include "einkd_proto.h"

struct keyrow { int first; const char *plain, *shift, *altgr; };   /* one character per key from code first on;
								      altgr: ' ' = none */
#define KEYROWS 7
struct layout { const char *name; int altgr; struct keyrow rows[KEYROWS]; };

static const struct layout LAYOUTS[] = {
	{ "us", 0, {
		{ KEY_1, "1234567890-=", "!@#$%^&*()_+", "" },
		{ KEY_Q, "qwertyuiop[]", "QWERTYUIOP{}", "" },
		{ KEY_A, "asdfghjkl;'`", "ASDFGHJKL:\"~", "" },
		{ KEY_BACKSLASH, "\\", "|", "" },
		{ KEY_Z, "zxcvbnm,./", "ZXCVBNM<>?", "" },
		{ KEY_102ND, "\\", "|", "" },
		{ KEY_KPDOT, ".", ".", "" } } },
	{ "de", 1, {
		{ KEY_1, "1234567890ß´", "!\"§$%&/()=?`", " ²³   {[]}\\ " },
		{ KEY_Q, "qwertzuiopü+", "QWERTZUIOPÜ*", "@ €        ~" },
		{ KEY_A, "asdfghjklöä^", "ASDFGHJKLÖÄ°", "" },
		{ KEY_BACKSLASH, "#", "'", "" },
		{ KEY_Z, "yxcvbnm,.-", "YXCVBNM;:_", "      µ   " },
		{ KEY_102ND, "<", ">", "|" },
		{ KEY_KPDOT, ",", ",", "" } } },
};
#define NLAYOUTS ((int)(sizeof LAYOUTS / sizeof LAYOUTS[0]))

/* character n of a UTF-8 string: its bytes in out (NUL-terminated), length (0: past the end) */
static int utf8_nth(const char *s, int n, char out[8])
{
	for (; *s; n--) {
		int l = 1;
		while ((s[l] & 0xc0) == 0x80) l++;
		if (n == 0) { memcpy(out, s, (size_t)l); out[l] = 0; return l; }
		s += l;
	}
	out[0] = 0;
	return 0;
}

static int layout_find(const char *name)
{
	for (int i = 0; i < NLAYOUTS; i++)
		if (!strcmp(LAYOUTS[i].name, name)) return i;
	return -1;
}

/* Text of a key; "" = none. mods: EINKD_MOD_*; Ctrl, Alt and Super do not change it (the clients decide). */
static void key_text(int layout, int code, int mods, char out[8])
{
	static const char pad[] = "789-456+1230";       /* KEY_KP7 .. KEY_KP0; num lock always on */
	const struct layout *l = &LAYOUTS[layout];
	char a[8], b[8];
	out[0] = 0;
	if (code == KEY_SPACE) { strcpy(out, " "); return; }
	if (code >= KEY_KP7 && code <= KEY_KP0) { out[0] = pad[code - KEY_KP7]; out[1] = 0; return; }
	if (code == KEY_KPASTERISK || code == KEY_KPSLASH) { strcpy(out, code == KEY_KPSLASH ? "/" : "*"); return; }
	for (int r = 0; r < KEYROWS; r++) {
		const struct keyrow *k = &l->rows[r];
		if (code < k->first || !utf8_nth(k->plain, code - k->first, a)) continue;
		if (l->altgr && (mods & EINKD_MOD_ALTGR)) {
			if (utf8_nth(k->altgr, code - k->first, b) && b[0] != ' ') strcpy(out, b);
			return;
		}
		utf8_nth(k->shift, code - k->first, b);
		/* caps lock: letters only (a-z, and the umlauts: same first byte, second byte 0x20 apart) */
		int letter = (a[0] >= 'a' && a[0] <= 'z') || (a[1] && b[1] && a[0] == b[0] && a[1] == b[1] + 0x20);
		int up = !!(mods & EINKD_MOD_SHIFT) ^ (letter && (mods & EINKD_MOD_CAPS));
		strcpy(out, up ? b : a);
		return;
	}
}
#endif
