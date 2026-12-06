/*
 * PSF1/PSF2 console fonts (uncompressed, optional Unicode table) for einkd clients: load a font
 * and draw glyphs into an 8-bit einkd surface at an integer scale.
 */
#ifndef EINKD_PSF_H
#define EINKD_PSF_H
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "einkd.h"

/* Drawing target: 8-bit gray, stride = w (an einkd surface). */
struct canvas { uint8_t *p; int w, h; };

struct font {
	int w, h, n, bpr;
	uint8_t *glyphs;
	uint16_t map[65536];         /* code point -> glyph, 0xffff = none */
};

__attribute__((unused)) static uint32_t utf8_next(const uint8_t **p, const uint8_t *end)
{
	uint32_t c = *(*p)++;
	int extra = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
	if (extra) c &= 0x3f >> extra;
	while (extra-- && *p < end) c = (c << 6) | (*(*p)++ & 0x3f);
	return c;
}

/* Parse a PSF1/PSF2 font from memory; returns 0 on success. */
__attribute__((unused)) static int font_parse(struct font *f, const uint8_t *d, size_t len)
{
	size_t off, gsz;
	int has_table = 0, psf2 = 0;
	memset(f->map, 0xff, sizeof f->map);
	if (len >= 4 && d[0] == 0x36 && d[1] == 0x04) {
		f->w = 8; f->h = d[3]; f->n = d[2] & 1 ? 512 : 256;
		has_table = (d[2] & 6) != 0;
		off = 4;
	} else if (len >= 32 && d[0] == 0x72 && d[1] == 0xb5 && d[2] == 0x4a && d[3] == 0x86) {
		uint32_t v[8];
		memcpy(v, d, 32);
		off = v[2]; has_table = v[3] & 1; f->n = (int)v[4]; f->h = (int)v[6]; f->w = (int)v[7];
		psf2 = 1;
	} else {
		return -1;
	}
	f->bpr = (f->w + 7) / 8;
	gsz = (size_t)f->bpr * f->h;
	if (f->w <= 0 || f->h <= 0 || f->n <= 0 || off + gsz * f->n > len) return -1;
	f->glyphs = malloc(gsz * f->n);
	if (!f->glyphs) return -1;
	memcpy(f->glyphs, d + off, gsz * f->n);
	const uint8_t *p = d + off + gsz * f->n, *end = d + len;
	if (!has_table) {
		for (int i = 0; i < f->n && i < 65536; i++) f->map[i] = (uint16_t)i;
		return 0;
	}
	for (int g = 0; g < f->n && p < end; g++) {
		int seq = 0;
		if (psf2) {
			while (p < end && *p != 0xff) {
				if (*p == 0xfe) { seq = 1; p++; continue; }
				uint32_t c = utf8_next(&p, end);
				if (!seq && c < 65536 && f->map[c] == 0xffff) f->map[c] = (uint16_t)g;
			}
			p++;
		} else {
			while (p + 1 < end) {
				uint16_t c = (uint16_t)(p[0] | p[1] << 8);
				p += 2;
				if (c == 0xffff) break;
				if (c == 0xfffe) { seq = 1; continue; }
				if (!seq && f->map[c] == 0xffff) f->map[c] = (uint16_t)g;
			}
		}
	}
	return 0;
}

__attribute__((unused)) static int font_load(struct font *f, const char *path)
{
	FILE *fp = fopen(path, "rb");
	if (!fp) return -1;
	uint8_t *d = malloc(1 << 22);
	size_t len = d ? fread(d, 1, 1 << 22, fp) : 0;
	fclose(fp);
	int r = d ? font_parse(f, d, len) : -1;
	free(d);
	return r;
}

/* Glyph index for a code point; falls back to '?' and then glyph 0. */
__attribute__((unused)) static uint16_t font_glyph(const struct font *f, uint32_t c)
{
	uint16_t g = c < 65536 ? f->map[c] : 0xffff;
	if (g == 0xffff) g = f->map['?'] != 0xffff ? f->map['?'] : 0;
	return g;
}

/* Draw code point c at canvas (x0, y0), scale s, clipped; inv = 1 draws white on black. */
__attribute__((unused)) static void font_draw(const struct canvas *cv, const struct font *f, int x0, int y0,
					      int s, uint32_t c, int inv)
{
	const uint8_t *gl = f->glyphs + (size_t)font_glyph(f, c) * f->bpr * f->h;
	for (int gy = 0; gy < f->h; gy++)
		for (int sy = 0; sy < s; sy++) {
			int y = y0 + gy * s + sy;
			if (y < 0 || y >= cv->h) continue;
			for (int gx = 0; gx < f->w; gx++) {
				int on = (gl[gy * f->bpr + gx / 8] >> (7 - gx % 8)) & 1;
				for (int sx = 0; sx < s; sx++) {
					int x = x0 + gx * s + sx;
					if (x >= 0 && x < cv->w)
						cv->p[(size_t)y * cv->w + x] = (on ^ inv) ? 0x00 : 0xff;
				}
			}
		}
}

#endif
