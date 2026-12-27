/*
 * einkd display protocol, version 2 (docs/user-environment.md "Design").
 *
 * One connection = one client = one surface. UNIX SOCK_SEQPACKET socket (default
 * /run/einkd/display.sock, env EINKD_SOCK). Every message starts with struct einkd_hdr; all fields
 * little endian (native on the B6), fixed layout, no pointers, so LuaJIT FFI can declare the same
 * structs.
 *
 *   client                               einkd
 *   HELLO(version, role, flags, name) ->
 *                                     <- CONFIGURE(surface id, x, y, w, h, stride, shm name)
 *   map the file <shm> (Y8, 0 = black, 255 = white), draw, then
 *   DAMAGE(x, y, w, h, refresh)       ->      (surface coordinates)
 *                                     <- VISIBLE / HIDDEN (focus changes; to the status bar when a
 *                                        full-screen app hides it)
 *                                     <- INPUT (evdev events, touch in surface coordinates, MT type B)
 *                                     <- PREPARE_SLEEP(serial, deadline)   (flag EINKD_FL_SLEEP)
 *   SLEEP_READY(serial)               ->      (after drawing a sleep screen)
 *                                     <- RESUMED
 *                                     <- FOCUS(surface, role, flags, profile, name)  (status bar and
 *                                        overlay: on connect, on focus or profile changes)
 *   SET_PROFILE(profile, flags)       ->      (an app sets its own refresh profile; PERSIST = store
 *                                        it for its name, else only while it runs; 0xffff = back)
 *                                     <- PROFILE(profile)   (flag EINKD_FL_PROFILE: the user chose a
 *                                        profile for this app in the overlay; already applied)
 *                                     <- KEY(code, value, mods, text)   (flag EINKD_FL_KEYS: a key of an
 *                                        external keyboard; soft keys stay INPUT)
 *                                     <- ORIENT(rotation)   (after the first CONFIGURE and on every change)
 *
 * Rotation (system-wide, CTL_ROTATE): the screen is SCREEN_W x SCREEN_H in portrait (0, 2) and
 * SCREEN_H x SCREEN_W in landscape (1, 3). On a change einkd sends every surface client a new
 * CONFIGURE (new file, new size; the old file is gone) and ORIENT. A full-screen client with
 * EINKD_FL_ROTATES keeps its portrait surface and portrait touch coordinates and draws rotated
 * itself (KOReader: ORIENT = its DEVICE_ROTATED_* value).
 *
 * Overlay (role OVERLAY, one client): a surface einkd draws over the focused app while it is open
 * (VISIBLE/HIDDEN). einkd opens it on a tap on the status bar or a swipe down from the top edge
 * (only while an overlay client exists); a touch outside or the Back key closes it.
 * Control clients (role CONTROL, no surface) send CTL and get CTL_REPLY. A CTL may carry text after
 * op/arg (struct einkd_ctl_text, same type; CTL_APP_POLICY).
 */
#ifndef EINKD_PROTO_H
#define EINKD_PROTO_H
#include <stdint.h>
#if defined(__cplusplus) && !defined(_Static_assert)
#define _Static_assert static_assert   /* also included from C++ (qt/qpa) */
#endif

#define EINKD_PROTO_VERSION 2
#define EINKD_MAGIC2 0x324b4945u          /* "EIK2" */
#define EINKD_SOCK_PATH "/run/einkd/display.sock"
#define EINKD_SCREEN_W 1072               /* portrait, soft keys at the bottom */
#define EINKD_SCREEN_H 1448

enum einkd_role {
	EINKD_ROLE_APP = 1,          /* normal app, below the status bar unless FULLSCREEN */
	EINKD_ROLE_LAUNCHER = 2,     /* like an app; the Home key brings it to the front */
	EINKD_ROLE_STATUSBAR = 3,    /* top strip, shown while the focused app is not full screen */
	EINKD_ROLE_CONTROL = 4,      /* no surface: CTL requests (einkctl, b6-suspend) */
	EINKD_ROLE_OVERLAY = 5,      /* drawn over the focused app while open (refresh modes, later quick panel) */
};

enum einkd_flags {
	EINKD_FL_FULLSCREEN = 1,     /* app covers the whole screen, status bar hidden */
	EINKD_FL_SLEEP = 2,          /* wants PREPARE_SLEEP before the device sleeps */
	EINKD_FL_PROFILE = 4,        /* handles profile choices itself (gets PROFILE; e.g. KOReader per book) */
	EINKD_FL_KEYS = 16,          /* wants the keys of an external keyboard (KEY); others never see them */
	EINKD_FL_ROTATES = 8,        /* with FULLSCREEN: rotates itself, surface and touch stay portrait */
};

/* Refresh class of a DAMAGE: einkd maps it to a waveform via the active profile. */
enum einkd_refresh {
	EINKD_RF_AUTO = 0,           /* einkd decides: profile mode, fast mode while updates are frequent */
	EINKD_RF_FULL = 1,           /* flashing full-quality update (GC16) */
	EINKD_RF_PARTIAL = 2,        /* content: profile mode (default fast, magazine hd, comic regal) */
	EINKD_RF_UI = 3,             /* UI elements: profile mode */
	EINKD_RF_FAST = 4,           /* fast, little gray (DU with dithering) */
	EINKD_RF_A2 = 5,             /* fastest, black and white (A2): scrolling, animation */
	EINKD_RF_N
};

enum einkd_msg_type {
	EINKD_HELLO = 1, EINKD_DAMAGE = 2, EINKD_SLEEP_READY = 3, EINKD_CTL = 4, EINKD_SET_PROFILE = 5,
	EINKD_CONFIGURE = 0x81, EINKD_VISIBLE = 0x82, EINKD_HIDDEN = 0x83, EINKD_INPUT = 0x84,
	EINKD_PREPARE_SLEEP = 0x85, EINKD_RESUMED = 0x86, EINKD_CTL_REPLY = 0x87, EINKD_FOCUS = 0x88,
	EINKD_PROFILE = 0x89, EINKD_LAUNCH = 0x8a, EINKD_PAGE = 0x8b, EINKD_ORIENT = 0x8c,
	EINKD_KEY = 0x8d,
};

enum einkd_ctl_op {
	EINKD_CTL_PROFILE = 1,       /* arg = default profile for apps without their own (einkd.h names;
	                                stored in the policy file); arg EINKD_PROFILE_BACK = query. Reply:
	                                the default profile's name */
	EINKD_CTL_CLEAN = 2,         /* full GC16 update of the screen */
	EINKD_CTL_SLEEP = 3,         /* PREPARE_SLEEP to the focused app, wait, flush; reply when done */
	EINKD_CTL_RESUME = 4,        /* allow updates again, RESUMED to clients; reply text "redraw" when an app drew
	                              * the sleep screen (it repaints now: an update follows), else none */
	EINKD_CTL_LIST = 5,          /* reply text: one line per client */
	EINKD_CTL_HOME = 6,          /* as the Home key: launcher to the front */
	EINKD_CTL_FOCUS = 7,         /* arg = surface id of an app: bring it to the front */
	EINKD_CTL_APP_PROFILE = 8,   /* arg = profile for the focused app (stored per name; FL_PROFILE apps
	                                get PROFILE and decide themselves) */
	EINKD_CTL_OVERLAY = 9,       /* arg 1 = open the overlay, 0 = close it, 2 = open it on the power
				      * page (PAGE to the overlay first; b6keys at 1.5 s, step 7) */
	EINKD_CTL_APP_POLICY = 10,   /* focused app's display policy. No text: reply "app=NAME preset=P
	                                key=value ..." (effective values). Text "key=value ...": change the
	                                app's Custom values (stored per name) and select Custom; "preset=P"
	                                alone selects a preset (as CTL_APP_PROFILE). arg flag
	                                EINKD_POLICY_KEEP_OVERLAY: an open overlay stays open
	                                (its settings page). docs/eink-center.md */
	EINKD_CTL_OVERLAY_HEIGHT = 11, /* arg = shown height of the overlay surface (64 .. einkd -o; the
	                                surface keeps its size): its pages differ in height. Shrinking an
	                                open overlay redraws the uncovered strip (GC16). */
	EINKD_CTL_KEYS = 12,         /* soft keys. No text: reply "1=ACTION\n…5=ACTION\n"; text "N=ACTION" (one
	                              * or more, newline separated): set and store (docs/user-environment.md) */
	EINKD_CTL_IDLE = 14,         /* auto sleep after arg minutes without input (0 = off; not stored: the
	                                caller keeps AUTO_SLEEP in /etc/b6-power.conf); arg EINKD_PROFILE_BACK
	                                = query; the reply text is the minutes */
	EINKD_CTL_LAUNCH = 13,       /* text = app name: closes the overlay, LAUNCH to the launcher (start or
	                                focus that app, as its tile); ENOENT without a launcher */
	EINKD_CTL_ROTATE = 15,       /* arg = rotation (EINKD_ROT_*; stored in the policy file); arg
	                                EINKD_PROFILE_BACK = query. Reply text: the rotation */
	EINKD_CTL_SLEEP_MODE = 16,   /* how the sleep screen is drawn: arg 0 app (as the app sends it), 1 gc16 (one
	                                GC16 in 16 greys), 2 hd, 3 regal (flash, then a pass in that mode); stored
	                                in the policy file (then it wins over EINKD_SLEEP_MODE); arg
	                                EINKD_PROFILE_BACK = query. Reply text: the mode's name */
	EINKD_CTL_SLEEP_SCREEN = 17, /* sleep-screen options, text = "key=value ..." (none = query): screen=dim|keep
	                                (einkd's own sleep screen when the app draws none: the screen blurred and
	                                faded with the picture, or left as it is), blur=0..4 (0 = faded only,
	                                2 = default), wake=app|page (page: after a sleep whose screen an app drew,
	                                einkd shows the screen from before the sleep at once; the app's redraw
	                                follows), clock=off|charging|always (clock on the sleep screen: for
	                                b6-suspend, which asks for it with CTL_SLEEP arg 1 and CTL_SLEEP_CLOCK).
	                                cover=keep|frost (frost: einkd's blur, fade and picture also over a sleep
	                                screen the app drew, e.g. a book cover), digits=fine|dots (dots: the clock's lower-power look,
	                                the picture behind the digits in black and white dots). Stored in the
	                                policy file. Reply text: all six */
	EINKD_CTL_SLEEP_CLOCK = 18,  /* while asleep: arg 1 = the clock on the sleep screen shows the time of now
	                                (drawn or updated: HD update of its area, every 60th update and the first
	                                one a GC16; nothing when it shows that minute), arg 0 = the clock is taken off
	                                again. The reply comes when the update is on the panel and the output is
	                                off. CTL_SLEEP with arg 1 draws the clock as part of the sleep screen */
	EINKD_CTL_KEYBOARD = 19,     /* layout of external keyboards: text "us" or "de" (stored in the policy file,
	                                default us); no text = query. Reply text: "layout=us connected=0|1" */
};

/* modifiers held with a key (KEY) */
enum { EINKD_MOD_SHIFT = 1, EINKD_MOD_CTRL = 2, EINKD_MOD_ALT = 4, EINKD_MOD_ALTGR = 8, EINKD_MOD_META = 16,
       EINKD_MOD_CAPS = 32 };            /* CAPS: caps lock is on */

struct einkd_hdr { uint32_t magic; uint16_t type, len; };

struct einkd_hello {
	struct einkd_hdr h;
	uint16_t version, role;
	uint32_t flags;
	char name[32];
};

struct einkd_configure {
	struct einkd_hdr h;
	uint32_t surface;
	uint16_t x, y, w, h_, stride, pad;   /* screen position and size of the surface */
	char shm[48];                        /* path of the surface file (/dev/shm/einkd-PID-ID) */
};

struct einkd_damage {
	struct einkd_hdr h;
	uint16_t x, y, w, h_;                /* surface coordinates; w = h = 0: whole surface */
	uint16_t refresh, pad;
};

struct einkd_event {                     /* struct input_event without the 64-bit timeval */
	uint32_t sec, usec;
	uint16_t type, code;
	int32_t value;
};

#define EINKD_INPUT_MAX 32
struct einkd_input {
	struct einkd_hdr h;
	uint16_t count, pad;
	struct einkd_event ev[EINKD_INPUT_MAX];
};

struct einkd_sleep {                     /* PREPARE_SLEEP, SLEEP_READY, RESUMED */
	struct einkd_hdr h;
	uint32_t serial, deadline_ms;
};

#define EINKD_PROFILE_BACK 0xffff        /* SET_PROFILE: drop the app's temporary/stored profile */
#define EINKD_PROFILE_PERSIST 1          /* SET_PROFILE flag: store for the app's name */

struct einkd_focus {                     /* surface 0, role 0, empty name: no app */
	struct einkd_hdr h;
	uint32_t surface;
	uint16_t role, flags;
	uint16_t profile, pad;               /* refresh profile in effect for the focused app */
	char name[32];
};

#define EINKD_PAGE_POWER 1
struct einkd_page {                      /* PAGE (einkd -> overlay): show this page (EINKD_PAGE_*) */
	struct einkd_hdr h;
	uint16_t page, pad;
};

/* Rotation = how the device is turned from portrait, as KOReader's DEVICE_ROTATED_* values */
enum { EINKD_ROT_UPRIGHT = 0,            /* portrait, soft keys at the bottom */
       EINKD_ROT_CW = 1,                 /* turned clockwise: landscape, soft keys on the left */
       EINKD_ROT_UPSIDE_DOWN = 2,
       EINKD_ROT_CCW = 3 };              /* turned counter-clockwise: landscape, soft keys on the right */
struct einkd_orient {                    /* ORIENT (einkd -> surface clients) */
	struct einkd_hdr h;
	uint16_t rotation, pad;
};

struct einkd_key {                       /* KEY (einkd -> the app in front): external keyboard */
	struct einkd_hdr h;
	uint16_t code, value;                /* evdev code; 1 press, 2 repeat, 0 release */
	uint16_t mods, pad;                  /* EINKD_MOD_* */
	char text[8];                        /* what the key types in the chosen layout (UTF-8, "" = nothing);
						also with Ctrl/Alt/Super held: then it is a shortcut, not text */
};

struct einkd_launch {                    /* LAUNCH (einkd -> launcher): start or focus this app (.app name) */
	struct einkd_hdr h;
	char app[48];
};

struct einkd_profile {                   /* SET_PROFILE (app -> einkd), PROFILE (einkd -> app) */
	struct einkd_hdr h;
	uint16_t profile, flags;
};

struct einkd_ctl {
	struct einkd_hdr h;
	uint16_t op, arg;
};

#define EINKD_POLICY_KEEP_OVERLAY 1       /* CTL_APP_POLICY arg */
#define EINKD_CTL_TEXT_MAX 256
struct einkd_ctl_text {                  /* CTL with text; len = 12 + text length incl. the NUL */
	struct einkd_hdr h;
	uint16_t op, arg;
	char text[EINKD_CTL_TEXT_MAX];
};

struct einkd_ctl_reply {
	struct einkd_hdr h;
	int32_t status;                      /* 0 = ok, else errno */
	char text[1024];
};

union einkd_msg {
	struct einkd_hdr h;
	struct einkd_hello hello;
	struct einkd_configure configure;
	struct einkd_damage damage;
	struct einkd_input input;
	struct einkd_sleep sleep;
	struct einkd_ctl ctl;
	struct einkd_ctl_text ctl_text;
	struct einkd_ctl_reply reply;
	struct einkd_focus focus;
	struct einkd_profile profile;
	struct einkd_launch launch;
	struct einkd_page page;
	struct einkd_orient orient;
	struct einkd_key key;
};

_Static_assert(sizeof(struct einkd_hello) == 48, "hello");
_Static_assert(sizeof(struct einkd_configure) == 72, "configure");
_Static_assert(sizeof(struct einkd_damage) == 20, "damage");
_Static_assert(sizeof(struct einkd_event) == 16, "event");
_Static_assert(sizeof(struct einkd_input) == 12 + 16 * EINKD_INPUT_MAX, "input");
_Static_assert(sizeof(struct einkd_sleep) == 16, "sleep");
_Static_assert(sizeof(struct einkd_focus) == 52, "focus");
_Static_assert(sizeof(struct einkd_profile) == 12, "profile");
_Static_assert(sizeof(struct einkd_page) == 12, "page");
_Static_assert(sizeof(struct einkd_orient) == 12, "orient");
_Static_assert(sizeof(struct einkd_key) == 24, "key");

#endif
