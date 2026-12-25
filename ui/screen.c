/*
 * b6-screen: a full-screen message for the power menu (docs/settings-app.md step 7), e.g. the screen left
 * on the panel after Shutdown (e-ink keeps it without power):
 *
 *     b6-screen [-i ICON] [-I IMAGE] TITLE [TEXT]
 *
 * ICON: a Tabler Icons code point in hex (default eb0d, power; ui/style.h). IMAGE: a PNG shown alone instead of icon
 * and text, scaled to fit the screen (aspect kept, white around it); if it cannot be read, the text is
 * shown (the off screen after Shutdown, the owner 2026-12-07; set in KOReader, plugins/b6offscreen).
 * einkd's focus refresh waits for the first frame, so the screen goes out as one full refresh (GC16).
 * Runs until killed; b6-power then holds the panel with "einkctl sleep".
 * Env: B6_FONT_DIR, EINKD_SOCK.
 */
#include <stdio.h>
#include <stdlib.h>

#include "b6lv.h"
#include "style.h"

int main(int argc, char **argv)
{
	unsigned icon = TI_POWER;
	const char *image = NULL;
	int a = 1;
	while (a + 1 < argc && (!strcmp(argv[a], "-i") || !strcmp(argv[a], "-I"))) {
		if (argv[a][1] == 'i') icon = (unsigned)strtoul(argv[a + 1], NULL, 16);
		else image = argv[a + 1];
		a += 2;
	}
	if (a >= argc || argc > a + 2) {
		fprintf(stderr, "usage: b6-screen [-i ICON] [-I IMAGE] TITLE [TEXT]\n");
		return 2;
	}
	struct b6lv ui;
	if (b6lv_init(&ui, EINKD_ROLE_APP, EINKD_FL_FULLSCREEN, "screen") < 0) return 1;
	ui.refresh = EINKD_RF_FULL;
	lv_font_t *icon_f = st_font(ST_ICON, 200), *title_f = st_font(ST_BOLD, 60), *text_f = st_font(ST_TEXT, 38);

	lv_obj_t *scr = lv_screen_active();
	lv_obj_set_scrollable(scr, false);
	lv_obj_set_style_bg_color(scr, lv_color_white(), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	int w = ui.c.w, h = ui.c.h;
	if (image && *image == '/') {
		static char src[600];
		snprintf(src, sizeof src, "A:%s", image);
		lv_image_header_t hd;
		if (lv_image_decoder_get_info(src, &hd) == LV_RESULT_OK && hd.w > 0 && hd.h > 0) {
			lv_obj_t *im = lv_image_create(scr);
			lv_image_set_src(im, src);
			lv_obj_set_size(im, w, h);
			lv_image_set_inner_align(im, LV_IMAGE_ALIGN_CONTAIN);
			lv_obj_center(im);
			return b6lv_run(&ui);
		}
		fprintf(stderr, "b6-screen: %s: not a readable PNG, text instead\n", image);
	}
	char b[5];
	lv_obj_t *il = lv_label_create(scr);
	if (icon_f) lv_obj_set_style_text_font(il, icon_f, 0);
	lv_label_set_text(il, icon_f ? b6lv_utf8(icon, b) : "");
	lv_obj_align(il, LV_ALIGN_TOP_MID, 0, h * 30 / 100);
	lv_obj_t *tl = lv_label_create(scr);
	if (title_f) lv_obj_set_style_text_font(tl, title_f, 0);
	lv_obj_set_width(tl, w - 96);
	lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
	lv_label_set_text(tl, argv[a]);
	lv_obj_align(tl, LV_ALIGN_TOP_MID, 0, h * 30 / 100 + 220);
	if (a + 1 < argc) {
		lv_obj_t *xl = lv_label_create(scr);
		if (text_f) lv_obj_set_style_text_font(xl, text_f, 0);
		lv_obj_set_width(xl, w - 96);
		lv_obj_set_style_text_align(xl, LV_TEXT_ALIGN_CENTER, 0);
		lv_label_set_long_mode(xl, LV_LABEL_LONG_MODE_WRAP);
		lv_label_set_text(xl, argv[a + 1]);
		lv_obj_align(xl, LV_ALIGN_TOP_MID, 0, h * 30 / 100 + 330);
	}
	return b6lv_run(&ui);
}
