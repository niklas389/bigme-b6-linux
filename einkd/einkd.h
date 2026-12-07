/*
 * einkd: waveform modes and refresh profiles (shared by einkd and its tools). The client protocol
 * is in einkd_proto.h, client helpers in einkd_client.h.
 */
#ifndef EINKD_H_INCLUDED
#define EINKD_H_INCLUDED
#include <string.h>

#include "einkd_proto.h"

#define EINKD_W EINKD_SCREEN_W
#define EINKD_H EINKD_SCREEN_H

/* Waveform modes. Mapping to the driver: docs/eink-driver.md, MODES in einkd.c. */
enum { EINKD_AUTO = 0, EINKD_FAST, EINKD_EXTREME, EINKD_HD, EINKD_REGAL, EINKD_GC16, EINKD_NMODES };
static const char *const einkd_mode_names[EINKD_NMODES] = {
	"auto", "fast", "extreme", "hd", "regal", "gc16" };

/* Profiles = Bigme's presets (Default = fast, Magazine = hd, Comic = regal, Video = extreme) plus
 * Custom: the app's own policy values (docs/eink-center.md). The first EINKD_NPRESETS are fixed. */
enum { EINKD_PROF_DEFAULT = 0, EINKD_PROF_MAGAZINE, EINKD_PROF_COMIC, EINKD_PROF_VIDEO, EINKD_PROF_CUSTOM,
       EINKD_NPROFILES };
#define EINKD_NPRESETS 4
static const char *const einkd_profile_names[EINKD_NPROFILES] = {
	"default", "magazine", "comic", "video", "custom" };

static const char *const einkd_refresh_names[EINKD_RF_N] = {
	"auto", "full", "partial", "ui", "fast", "a2" };

static inline int einkd_lookup(const char *const *names, int n, const char *s)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(names[i], s))
			return i;
	return -1;
}

#endif
