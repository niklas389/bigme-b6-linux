/*
 * b6lv: LVGL on an einkd surface (docs/user-environment.md "LVGL apps").
 *
 *   struct b6lv ui;
 *   b6lv_init(&ui, EINKD_ROLE_STATUSBAR, 0, "statusbar");    // LVGL display = the einkd surface
 *   ... create LVGL objects on lv_screen_active() ...
 *   ui.on_msg = my_handler;                                  // optional: VISIBLE, FOCUS, keys, ...
 *   return b6lv_run(&ui);                                    // until einkd closes the connection
 *
 * LVGL renders straight into the surface (L8 = Y8, direct mode); every rendered area becomes one
 * DAMAGE with ui.refresh (default EINKD_RF_UI; einkd merges and picks the waveform). Touch is
 * LVGL's pointer (first finger). Keys go to ui.on_key. Fonts: b6lv_font() (TrueType via tiny_ttf).
 */
#ifndef B6LV_H
#define B6LV_H
#include "einkd_client.h"
#include "lvgl.h"

/* Font files on the device (Alpine font-dejavu, font-awesome-free, font-awesome-brands); env B6_FONT_DIR overrides the
 * directory for tests. */
#define B6LV_FONT_TEXT "dejavu/DejaVuSans.ttf"
#define B6LV_FONT_BOLD "dejavu/DejaVuSans-Bold.ttf"
#define B6LV_FONT_ICONS "font-awesome/Font Awesome 7 Free-Solid-900.otf"
#define B6LV_FONT_BRANDS "font-awesome/Font Awesome 7 Brands-Regular-400.otf"   /* font-awesome-brands */

struct b6lv {
	struct einkd_conn c;
	lv_display_t *disp;
	lv_indev_t *touch;
	int refresh;                       /* refresh class of the next flushes (EINKD_RF_*) */
	int refresh_once;                  /* != 0: class for all flushes of the next render only */
	int flushed;                       /* internal: a flush happened in the current render */
	int visible;
	int tx, ty, pressed;               /* touch state from INPUT */
	/* callbacks (optional) */
	void (*on_msg)(struct b6lv *ui, const union einkd_msg *m);   /* every message, before b6lv */
	void (*on_key)(struct b6lv *ui, int code, int value);        /* EV_KEY other than BTN_TOUCH */
	void *user;
};

int b6lv_init(struct b6lv *ui, int role, uint32_t flags, const char *name);
int b6lv_run(struct b6lv *ui);
/* TrueType/OpenType font at px pixels; NULL if the file is missing (caller falls back). Files are
 * loaded once and shared between sizes. */
lv_font_t *b6lv_font(const char *file, int px);
/* Text of a UTF-8 code point (icon fonts): buf must hold 5 bytes. */
const char *b6lv_utf8(uint32_t cp, char *buf);
long long b6lv_now_ms(void);
/* One control request over a separate connection (the app's own connection keeps its messages).
 * Returns einkd's status (0 = ok) or -1; reply text into reply if not NULL. */
int b6lv_ctl(int op, int arg, struct einkd_ctl_reply *reply);
/* The same with text (CTL_APP_POLICY); text NULL = none. */
int b6lv_ctl_text(int op, int arg, const char *text, struct einkd_ctl_reply *reply);
/* Run cmd with /bin/sh -c, detached (own session, no zombie); output to /dev/null. */
int b6lv_spawn(const char *cmd);

#endif
