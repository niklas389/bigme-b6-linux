#!/bin/sh
# lv_conf.h for the B6 LVGL apps = LVGL's lv_conf_template.h with these changes (ui/build.sh runs it).
# Usage: lv_conf.sh lv_conf_template.h > lv_conf.h
set -eu
sed \
	-e 's|^#if 0 /\* Set this to "1" to enable content \*/|#if 1|' \
	-e 's|^#define LV_COLOR_FORMAT_DEFAULT .*|#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_L8   /* einkd surfaces are Y8 */|' \
	-e 's|^#define LV_USE_STDLIB_MALLOC .*|#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB|' \
	-e 's|^#define LV_USE_STDLIB_STRING .*|#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB|' \
	-e 's|^#define LV_USE_STDLIB_SPRINTF .*|#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB|' \
	-e 's|^#define LV_USE_LOG 0|#define LV_USE_LOG 1|' \
	-e 's|^#define LV_LOG_PRINTF 0|#define LV_LOG_PRINTF 1|' \
	-e 's|^#define LV_THEME_DEFAULT_TRANSITION_TIME .*|#define LV_THEME_DEFAULT_TRANSITION_TIME 0   /* e-ink: no animations */|' \
	-e 's|^#define LV_FONT_MONTSERRAT_14 .*|#define LV_FONT_MONTSERRAT_14 1|' \
	-e 's|^#define LV_USE_TINY_TTF 0|#define LV_USE_TINY_TTF 1|' \
	-e 's|^#define LV_TINY_TTF_CACHE_GLYPH_CNT .*|#define LV_TINY_TTF_CACHE_GLYPH_CNT 256|' \
	-e 's|^#define LV_USE_ASSERT_NULL 0|#define LV_USE_ASSERT_NULL 1|' \
	-e 's|^#define LV_USE_ASSERT_MALLOC 0|#define LV_USE_ASSERT_MALLOC 1|' \
	-e 's|^#define LV_USE_LODEPNG 0|#define LV_USE_LODEPNG 1   /* b6-screen -I: the image after Shutdown */|' \
	-e 's|^#define LV_USE_FS_STDIO 0|#define LV_USE_FS_STDIO 1|' \
	-e "s|^#define LV_FS_STDIO_LETTER .*|#define LV_FS_STDIO_LETTER 'A'   /* \"A:/path\" */|" \
	-e 's|^#define LV_BUILD_EXAMPLES 1|#define LV_BUILD_EXAMPLES 0|' \
	-e 's|^#define LV_BUILD_DEMOS 1|#define LV_BUILD_DEMOS 0|' \
	"$1"
