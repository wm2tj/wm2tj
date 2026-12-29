/*
 * wm2tj-bar-wl — the wm2tj top bar for Wayland (wm2tj-wl)
 *
 * The same bar as wm2tj-bar (../../bar/wm2tj-bar.c, X11), carried over to
 * Wayland. What it shows, its menus and how it reads the machine are that
 * program's, nearly line for line; what changed is how it gets onto the
 * screen and hears the pointer:
 *
 *  - the bar is a layer-shell surface on the top layer, across the top of
 *    the output, reserving its height (the exclusive zone takes the
 *    place of _NET_WM_STRUT_PARTIAL)
 *  - the running programs come from wlr-foreign-toplevel-management (in
 *    place of _NET_CLIENT_LIST / _NET_ACTIVE_WINDOW); a click brings one
 *    forward, or hides it when it is in front already
 *  - menus are drawn into one transparent layer surface over the whole
 *    output that takes every key and click while it is up: the X11 bar's
 *    override-redirect windows under a pointer and keyboard grab, with the
 *    same root coordinates
 *  - the volume and brightness keys come from wm2tj-wl over a socket
 *    ($XDG_RUNTIME_DIR/wm2tj-bar.$WAYLAND_DISPLAY.keys), since a Wayland
 *    client cannot grab keys
 *  - drawing is cairo and Pango in shared memory; the output's scale is
 *    honoured
 *
 *  - the virtual desktops come from ext-workspace; a window of another
 *    desktop is one that is on no output
 *  - the system tray is StatusNotifierItem over D-Bus (tray.c) in place of
 *    XEmbed, and the bar draws the icons' menus itself
 *  - the screen goes off through ext-idle-notify and wlr-output-power
 *  - the bar on another monitor is another process ("--output NAME", started
 *    by this one), without the tray and the keys
 *
 * Left out for now: the XKB layout indicator.
 *
 * It shares the configuration (~/.config/wm2tj-bar/config), the
 * translations and the settings dialog with the X11 bar.
 *
 * Copyright (c) 2026 tetsu. MIT licence, see ../../bar/COPYING.
 */

#define _GNU_SOURCE
#include <cairo.h>
#include <fontconfig/fontconfig.h>
#include <linux/input-event-codes.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "cursor-shape-v1-client-protocol.h"
#include "ext-idle-notify-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "wlr-output-power-management-unstable-v1-client-protocol.h"
#include "xdg-activation-v1-client-protocol.h"
#include "tray.h"

#include <ctype.h>
#include <stdint.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <locale.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* PROGNAME names what the X11 bar shares: its configuration directory, its
   translations and its settings dialog. EXENAME is this program. */
#define PROGNAME "wm2tj-bar"
#define EXENAME  "wm2tj-bar-wl"
#define SETTINGS_PROG PROGNAME "-settings"
#ifndef VERSION
#define VERSION  "0.1.0"
#endif
#ifndef LOCALEDIR
#define LOCALEDIR "/usr/local/share/locale"
#endif

#define _(s)  gettext(s)
#define N_(s) (s)

static volatile sig_atomic_t gotHup, gotTerm, gotUsr;


/* ------------------------------------------------------------------ */
/* configuration                                                      */

static struct {
    int  height;		/* 0: tab_width + 2 from ~/.wm2rc */
    int  tabWidth;		/* from ~/.wm2rc */
    int  tabLength;		/* 0: just long enough for the label */
    char tabLabel[128];		/* "": the host name */
    char borders[64];		/* tab border, from ~/.wm2rc */
    char buttonBackground[64];	/* from ~/.wm2rc */
    char barBackground[64];	/* right of the tab */
    char textColour[64];	/* status text on the bar */
    char taskGloss[64];	/* the active window's button: a colour, or "theme" (the tab's) */
    char taskStyle[16];	/* flat (with a theme-colour line), gloss */
    char font[256];
    char menuFont[256];
    char gloss[64];		/* "none": flat background */
    char glossShade[64];	/* deep side of the gloss: auto, none or a colour */
    char background[64];	/* used when gloss is none */
    char texture[16];		/* tab_texture: none, marble (on the flat background) */
    char textureColour[64];	/* the marble's veins */
    char foreground[64];
    char clockFormat[64];
    char lockCmd[512];
    char logoutCmd[512];
    char suspendCmd[256];
    char clockCmd[256];
    char rebootCmd[256];
    char poweroffCmd[256];
    char terminal[256];
    int  brightnessStep;	/* % per key press, 0: leave the keys alone */
    char backlight[64];		/* "": the first in /sys/class/backlight */
    int  autoBrightness;	/* follow the light sensor */
    char lightSensor[128];	/* its sysfs file, "": the first one found */
    char profileAc[32];		/* power-profiles-daemon, "": leave it alone */
    char profileBattery[32];
    int  screenOffAc;		/* minutes, 0: never, -1: leave DPMS alone */
    int  screenOffBattery;
    char wifiSettingsCmd[256];	/* "": no settings item in the Wi-Fi menu */
    char btSettingsCmd[256];	/* "": no settings item in the Bluetooth menu */
    int  volumeStep;		/* % per key press, 0: leave the keys alone */
    char soundSettingsCmd[256];	/* "": no settings item in the sound menu */
    char inputMethod[16];	/* auto, fcitx5, ibus, xkb, none */
    char imeSettingsCmd[256];	/* "": no settings item in the input method menu */
    int  tray;			/* be the system tray */
    char trayHide[256];		/* WM_CLASS names whose tray icons stay hidden */
    int  syncWm2tj;		/* share the favourites with the wm2tj menu */
    char monitors[256];		/* primary, all, or monitor names (eDP-1 HDMI-1 ...) */
    char syncCmd[512];		/* ... and rebuild that menu after a change */
} cfg;

/* with sync_wm2tj: regenerate ~/.wm2rc and make wm2tj reread it. wm2-menu-gen
   is wm2tj's (extras/), installed to ~/.local/bin or /usr/local/bin; with
   --hup it restarts wm2tj (SIGHUP) only when the menu changed and wm2tj
   does not reread the menu by itself (2026-10-24). Nothing to do while
   wm2tj's wm2-menu-sync.path (systemd --user) watches the favourites file:
   it does the same. */
#define DEFAULT_SYNC_CMD \
    "systemctl --user -q is-active wm2-menu-sync.path 2>/dev/null && exit 0; " \
    "g=$(command -v wm2-menu-gen) || for d in \"$HOME/.local/bin\" /usr/local/bin; do " \
    "[ -x \"$d/wm2-menu-gen\" ] && g=\"$d/wm2-menu-gen\" && break; done; " \
    "[ -n \"$g\" ] && \"$g\" --hup >/dev/null 2>&1"

static char configDir[512];
static int inPath(const char *prog);

static void setStr(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src);
}
#define SET(f, v) setStr(cfg.f, sizeof(cfg.f), v)
static int foregroundGiven;	/* tab_foreground / foreground set in a file */

/* "key value  # comment" or 'key "value with #"', the ~/.wm2rc syntax */
static int splitLine(char *line, char **key, char **val)
{
    char *p = line, *q;

    while (isspace((unsigned char)*p)) ++p;
    if (!*p || *p == '#') return 0;
    *key = p;
    while (*p && !isspace((unsigned char)*p)) ++p;
    if (*p) *p++ = '\0';
    while (isspace((unsigned char)*p)) ++p;

    if (*p == '"') {
	++p;
	if ((q = strchr(p, '"'))) *q = '\0';
    } else {
	if ((q = strchr(p, '#'))) *q = '\0';
	q = p + strlen(p);
	while (q > p && isspace((unsigned char)q[-1])) *--q = '\0';
    }
    *val = p;
    return 1;
}

static void readWm2rc(void)
{
    char path[512], line[1024], *k, *v;
    const char *home = getenv("HOME");
    FILE *f;

    snprintf(path, sizeof path, "%s/.wm2rc", home ? home : ".");
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
	if (!splitLine(line, &k, &v)) continue;
	if      (!strcmp(k, "tab_width"))      cfg.tabWidth = atoi(v);
	else if (!strcmp(k, "font"))           SET(font, v);
	else if (!strcmp(k, "tab_gloss"))      SET(gloss, v);
	else if (!strcmp(k, "tab_gloss_shade")) SET(glossShade, v);
	else if (!strcmp(k, "tab_background")) SET(background, v);
	else if (!strcmp(k, "tab_texture"))    SET(texture, v);
	else if (!strcmp(k, "tab_texture_colour")) SET(textureColour, v);
	else if (!strcmp(k, "tab_foreground")) { SET(foreground, v); foregroundGiven = 1; }
	else if (!strcmp(k, "borders"))        SET(borders, v);
	else if (!strcmp(k, "button_background")) SET(buttonBackground, v);
    }
    fclose(f);
}

static void readConfig(void)
{
    char path[600], line[1024], *k, *v;
    FILE *f;

    snprintf(path, sizeof path, "%s/config", configDir);
    if (!(f = fopen(path, "r"))) return;
    while (fgets(line, sizeof line, f)) {
	if (!splitLine(line, &k, &v)) continue;
	if      (!strcmp(k, "height"))           cfg.height = atoi(v);
	else if (!strcmp(k, "font"))             SET(font, v);
	else if (!strcmp(k, "menu_font"))        SET(menuFont, v);
	else if (!strcmp(k, "gloss"))            SET(gloss, v);
	else if (!strcmp(k, "gloss_shade"))      SET(glossShade, v);
	else if (!strcmp(k, "background"))       SET(background, v);
	else if (!strcmp(k, "foreground"))       { SET(foreground, v); foregroundGiven = 1; }
	else if (!strcmp(k, "tab_length"))       cfg.tabLength = atoi(v);
	else if (!strcmp(k, "borders"))          SET(borders, v);
	else if (!strcmp(k, "button_background")) SET(buttonBackground, v);
	else if (!strcmp(k, "bar_background"))   SET(barBackground, v);
	else if (!strcmp(k, "text"))             SET(textColour, v);
	else if (!strcmp(k, "task_gloss"))       SET(taskGloss, v);
	else if (!strcmp(k, "task_style"))       SET(taskStyle, v);
	else if (!strcmp(k, "clock_format"))     SET(clockFormat, v);
	else if (!strcmp(k, "tab_label"))        SET(tabLabel, strcmp(v, "none") ? v : " ");
	else if (!strcmp(k, "lock_command"))     SET(lockCmd, v);
	else if (!strcmp(k, "logout_command"))   SET(logoutCmd, v);
	else if (!strcmp(k, "suspend_command"))  SET(suspendCmd, v);
	else if (!strcmp(k, "clock_command"))    SET(clockCmd, v);
	else if (!strcmp(k, "reboot_command"))   SET(rebootCmd, v);
	else if (!strcmp(k, "poweroff_command")) SET(poweroffCmd, v);
	else if (!strcmp(k, "terminal"))         SET(terminal, v);
	else if (!strcmp(k, "brightness_step"))  cfg.brightnessStep = atoi(v);
	else if (!strcmp(k, "backlight"))        SET(backlight, v);
	else if (!strcmp(k, "profile_on_ac"))    SET(profileAc, v);
	else if (!strcmp(k, "profile_on_battery")) SET(profileBattery, v);
	else if (!strcmp(k, "auto_brightness"))
	    cfg.autoBrightness = !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "1");
	else if (!strcmp(k, "light_sensor"))     SET(lightSensor, v);
	else if (!strcmp(k, "screen_off_on_ac"))   cfg.screenOffAc = atoi(v);
	else if (!strcmp(k, "screen_off_on_battery")) cfg.screenOffBattery = atoi(v);
	else if (!strcmp(k, "wifi_settings_command")) SET(wifiSettingsCmd, v);
	else if (!strcmp(k, "bluetooth_settings_command")) SET(btSettingsCmd, v);
	else if (!strcmp(k, "volume_step"))      cfg.volumeStep = atoi(v);
	else if (!strcmp(k, "sound_settings_command")) SET(soundSettingsCmd, v);
	else if (!strcmp(k, "input_method"))     SET(inputMethod, v);
	else if (!strcmp(k, "ime_settings_command")) SET(imeSettingsCmd, v);
	else if (!strcmp(k, "tray"))
	    cfg.tray = !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "1");
	else if (!strcmp(k, "tray_hide"))        SET(trayHide, v);
	else if (!strcmp(k, "sync_wm2tj"))
	    cfg.syncWm2tj = !strcmp(v, "yes") || !strcmp(v, "true") || !strcmp(v, "1");
	else if (!strcmp(k, "wm2tj_menu_command")) SET(syncCmd, v);
	else if (!strcmp(k, "monitors"))         SET(monitors, v);
	else fprintf(stderr, PROGNAME ": %s: unknown key \"%s\"\n", path, k);
    }
    fclose(f);
}

static void loadConfig(void)
{
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");

    if (xdg && *xdg) snprintf(configDir, sizeof configDir, "%s/" PROGNAME, xdg);
    else snprintf(configDir, sizeof configDir, "%s/.config/" PROGNAME,
		  home ? home : ".");

    /* the wm2tj defaults (the same as the wm2 tab) */
    cfg.height = 0;
    cfg.tabWidth = 32;
    cfg.tabLength = 0;
    SET(borders, "black");	/* wm2tj's default too; "white" showed as a pale outline around the tab */
    SET(buttonBackground, "#1a4f9c");
    SET(barBackground, "black");
    SET(textColour, "white");
    SET(taskGloss, "#53575f");	/* grey: the blue tab at the left end stands out */
    SET(taskStyle, "flat");
    SET(font, "Noto Sans CJK JP:style=Bold:pixelsize=13");
    SET(menuFont, "Noto Sans CJK JP:pixelsize=14");
    SET(gloss, "#2a7de1");
    SET(glossShade, "auto");
    SET(background, "gray80");
    SET(texture, "none");
    SET(textureColour, "#25272b");
    SET(foreground, "white");
    foregroundGiven = 0;
    SET(clockFormat, "%H:%M");
    SET(clockCmd, "");		/* "": the first calendar found (openClock) */
    SET(lockCmd, "swaylock -f");	/* wm2tj-wl has no screen lock yet: hidden unless installed */
    SET(logoutCmd, "pkill -TERM -x wm2tj-wl");
    /* systemd, else elogind (Void, Alpine, Gentoo/OpenRC...): its loginctl has these verbs */
    if (inPath("systemctl")) {
	SET(suspendCmd, "systemctl suspend");
	SET(rebootCmd, "systemctl reboot");
	SET(poweroffCmd, "systemctl poweroff");
    } else {
	SET(suspendCmd, "loginctl suspend");
	SET(rebootCmd, "loginctl reboot");
	SET(poweroffCmd, "loginctl poweroff");
    }
    SET(terminal, "");		/* "": $TERMINAL or the first terminal found (checkCommands) */
    cfg.brightnessStep = 10;
    cfg.backlight[0] = '\0';
    cfg.autoBrightness = 0;
    cfg.lightSensor[0] = '\0';
    cfg.profileAc[0] = cfg.profileBattery[0] = '\0';
    cfg.screenOffAc = cfg.screenOffBattery = -1;
    SET(wifiSettingsCmd, "nm-connection-editor");
    SET(btSettingsCmd, "blueman-manager");
    cfg.volumeStep = 5;
    SET(soundSettingsCmd, "pavucontrol");
    SET(inputMethod, "auto");
    SET(imeSettingsCmd, "ibus-setup");
    cfg.tray = 1;
    cfg.trayHide[0] = '\0';
    cfg.syncWm2tj = 0;
    SET(monitors, "primary");
    SET(syncCmd, DEFAULT_SYNC_CMD);

    readWm2rc();
    readConfig();
}


/* ------------------------------------------------------------------ */
/* colours and drawing helpers                                        */

/* what Xft gave the X11 bar: a colour with its alpha, a font with its
   ascent and descent; drawing goes to a cairo context in bar units (the
   output's scale is applied underneath) */
typedef struct { double r, g, b, a; } Colour;
typedef struct { PangoFontDescription *desc; int ascent, descent; } Font;

static Font *barFont, *menuFont;
static int barH;
static int glossOn;
static double glossBase[3], taskBase[3];
/* tab_gloss_shade, as Border.C: 0 none, 1 auto (the built-in deep blue),
   2 a colour. It goes with the theme colour: the active window's button
   takes it only when that has the theme colour too (task_gloss theme). */
static int glossShade = 1, taskShade = 1;
static double glossShadeTo[3];

static Colour cFg, cShadow, cHover, cDeskCur, cDeskLine, cWarn;
static Colour cMenuBg, cMenuFg, cMenuDim, cMenuLine, cBorder, cMenuBorder, cFlatBg,
    cEntryBg;
static Colour cButton, cButtonOn, cBarBg, cText, cDim, cWell, cWellLine, cMeter, cHot, cOff, cBatFill,
    cTask, cTaskHover, cTaskFlat;

/* X11 colour names, as XParseColor reads them: #rgb, #rrggbb, #rrrrggggbbbb,
   the names in rgb.txt (gray80, "light blue"), and without an rgb.txt the
   few names the themes use (the same as wm2tj-wl's config.c) */
static int sameName(const char *a, const char *b)
{
    for (;;) {
	while (*a == ' ') ++a;
	while (*b == ' ') ++b;
	if (!*a || !*b) return !*a && !*b;
	if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
	++a; ++b;
    }
}

static int rgbTxt(const char *name, double *rgb)
{
    static const char *const files[] = {
	"/usr/share/X11/rgb.txt", "/etc/X11/rgb.txt", "/usr/share/emacs/etc/rgb.txt", 0 };
    int i;

    for (i = 0; files[i]; ++i) {
	FILE *f = fopen(files[i], "r");
	char line[256];
	int found = 0;
	if (!f) continue;
	while (!found && fgets(line, sizeof line, f)) {
	    int r, g, b, n = 0;
	    if (sscanf(line, "%d %d %d %n", &r, &g, &b, &n) < 3 || !n) continue;
	    line[strcspn(line, "\r\n")] = '\0';
	    if (sameName(line + n, name)) {
		rgb[0] = r / 255.0; rgb[1] = g / 255.0; rgb[2] = b / 255.0;
		found = 1;
	    }
	}
	fclose(f);
	if (found) return 1;
    }
    return 0;
}

static int parseColour(const char *name, double *rgb)
{
    static const struct { const char *name; unsigned rgb; } basic[] = {
	{"black", 0x000000}, {"white", 0xffffff}, {"red", 0xff0000},
	{"green", 0x00ff00}, {"blue", 0x0000ff}, {"yellow", 0xffff00},
	{"cyan", 0x00ffff}, {"magenta", 0xff00ff}, {"gray", 0xbebebe},
	{"grey", 0xbebebe}, {"orange", 0xffa500}, {"navy", 0x000080},
    };
    size_t i;

    if (!name || !*name) return 0;
    if (*name == '#') {
	size_t len = strlen(name + 1), per, k;
	if (len != 3 && len != 6 && len != 12) return 0;
	per = len / 3;
	for (i = 0; i < 3; ++i) {
	    unsigned v = 0, max = 0;
	    for (k = 0; k < per; ++k) {
		int c = tolower((unsigned char)name[1 + i * per + k]);
		int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
		if (d < 0) return 0;
		v = v * 16 + d;
		max = max * 16 + 15;
	    }
	    rgb[i] = (double)v / max;
	}
	return 1;
    }
    if (rgbTxt(name, rgb)) return 1;
    for (i = 0; i < sizeof basic / sizeof *basic; ++i)
	if (sameName(basic[i].name, name)) {
	    rgb[0] = ((basic[i].rgb >> 16) & 255) / 255.0;
	    rgb[1] = ((basic[i].rgb >> 8) & 255) / 255.0;
	    rgb[2] = (basic[i].rgb & 255) / 255.0;
	    return 1;
	}
    if ((!strncasecmp(name, "gray", 4) || !strncasecmp(name, "grey", 4)) &&
	isdigit((unsigned char)name[4])) {
	int n = atoi(name + 4);
	if (n < 0 || n > 100) return 0;
	rgb[0] = rgb[1] = rgb[2] = (int)(n * 255 / 100.0 + 0.5) / 255.0;
	return 1;
    }
    return 0;
}

static void allocColor(Colour *c, const char *name, unsigned short alpha)
{
    double rgb[3] = { 0, 0, 0 };

    if (!parseColour(name, rgb))
	fprintf(stderr, EXENAME ": unknown colour \"%s\"\n", name);
    c->r = rgb[0]; c->g = rgb[1]; c->b = rgb[2];
    c->a = alpha / 65535.0;
}

static void mix(double *c, double r, double g, double b, double t)
{
    if (t < 0) t = 0; else if (t > 1) t = 1;
    c[0] += (r - c[0]) * t;
    c[1] += (g - c[1]) * t;
    c[2] += (b - c[2]) * t;
}

/*
 * The wm2tj tab colour, from Border::glossColour(). s runs across the
 * tab (0 = its left edge, deep; 1 = its right edge, light), t along it
 * (0 = its top). Turned clockwise into a bar, the tab's left edge is
 * the bar's top and the tab's top is the bar's right end.
 */
static void glossColour(double *c, const double *base, double s, double t)
{
    double g;

    int shade = base == taskBase ? taskShade : glossShade;

    c[0] = base[0]; c[1] = base[1]; c[2] = base[2];
    if (shade == 2)
	mix(c, glossShadeTo[0], glossShadeTo[1], glossShadeTo[2], 0.50 * pow(1 - s, 1.4));
    else if (shade)
	mix(c, 0, 0.02, 0.15, 0.50 * pow(1 - s, 1.4));
    mix(c, 1, 1, 1, 0.45 * s * s);
    g = (s - 0.72) / 0.10;
    mix(c, 1, 1, 1, 0.45 * exp(-g * g));
    if (t < 0.3) mix(c, 1, 1, 1, 0.25 * (1 - t / 0.3));
    if (shade == 2)
	mix(c, glossShadeTo[0], glossShadeTo[1], glossShadeTo[2], 0.20 * t);
    else if (shade)
	mix(c, 0, 0, 0.1, 0.20 * t);
}

/* an opaque pixel of a cairo ARGB32 image */
static uint32_t packPixel(const double *c)
{
    return 0xff000000u | (uint32_t)(c[0] * 255 + 0.5) << 16 |
	(uint32_t)(c[1] * 255 + 0.5) << 8 | (uint32_t)(c[2] * 255 + 0.5);
}

static void fillRect(cairo_t *d, const Colour *c, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    cairo_set_source_rgba(d, c->r, c->g, c->b, c->a);
    cairo_rectangle(d, x, y, w, h);
    cairo_fill(d);
}

/* XCopyArea: the pixels as they are, edges sharp at any scale */
static void copyArea(cairo_surface_t *src, cairo_t *dst, int sx, int sy, int w, int h,
		     int dx, int dy)
{
    if (!src || w <= 0 || h <= 0) return;
    cairo_save(dst);
    cairo_rectangle(dst, dx, dy, w, h);
    cairo_clip(dst);
    cairo_set_operator(dst, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(dst, src, dx - sx, dy - sy);
    cairo_pattern_set_filter(cairo_get_source(dst), CAIRO_FILTER_NEAREST);
    cairo_paint(dst);
    cairo_restore(dst);
}

/* a w x h image of the tab colour (on base), turned clockwise */
static cairo_surface_t *renderGloss(int w, int h, const double *base)
{
    cairo_surface_t *p = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    uint32_t *px;
    int x, y, stride;

    if (!glossOn) {
	cairo_t *cr = cairo_create(p);
	fillRect(cr, &cTaskFlat, 0, 0, w, h);	/* active button, menu selection */
	cairo_destroy(cr);
	return p;
    }
    cairo_surface_flush(p);
    px = (uint32_t *)cairo_image_surface_get_data(p);
    stride = cairo_image_surface_get_stride(p) / 4;
    for (y = 0; y < h; ++y) {
	double s = h > 1 ? (double)y / (h - 1) : 0;
	for (x = 0; x < w; ++x) {
	    double c[3];
	    glossColour(c, base, s, w > 1 ? (double)(w - 1 - x) / (w - 1) : 0);
	    px[y * stride + x] = packPixel(c);
	}
    }
    cairo_surface_mark_dirty(p);
    return p;
}

/* text: Pango, with the metrics not hinted, so that a width measured here
   is the width drawn at any scale */
static cairo_font_options_t *fontOptions(void)
{
    static cairo_font_options_t *o;
    if (!o) {
	o = cairo_font_options_create();
	cairo_font_options_set_hint_metrics(o, CAIRO_HINT_METRICS_OFF);
	cairo_font_options_set_antialias(o, CAIRO_ANTIALIAS_GRAY);
    }
    return o;
}

static PangoContext *measureContext(void)
{
    static PangoContext *c;
    if (!c) {
	c = pango_font_map_create_context(pango_cairo_font_map_get_default());
	pango_cairo_context_set_font_options(c, fontOptions());
    }
    return c;
}

static PangoLayout *textLayout(cairo_t *cr, Font *f, const char *s)
{
    PangoLayout *l;

    if (cr) {
	l = pango_cairo_create_layout(cr);
	pango_cairo_context_set_font_options(pango_layout_get_context(l), fontOptions());
	pango_layout_context_changed(l);
    } else {
	l = pango_layout_new(measureContext());
    }
    pango_layout_set_font_description(l, f->desc);
    pango_layout_set_single_paragraph_mode(l, TRUE);
    pango_layout_set_text(l, s, -1);
    return l;
}

static int textWidth(Font *f, const char *s)
{
    PangoLayout *l = textLayout(0, f, s);
    PangoRectangle ink, logical;
    pango_layout_get_pixel_extents(l, &ink, &logical);
    g_object_unref(l);
    return logical.width;
}

/* s with its baseline at y, as XftDrawStringUtf8 */
static void drawText(cairo_t *d, Font *f, const Colour *c, int x, int y, const char *s)
{
    PangoLayout *l = textLayout(d, f, s);
    cairo_set_source_rgba(d, c->r, c->g, c->b, c->a);
    cairo_move_to(d, x, y - pango_layout_get_baseline(l) / (double)PANGO_SCALE);
    pango_cairo_show_layout(d, l);
    g_object_unref(l);
}

/* label text with the wm2 tab's drop shadow (down-left once turned) */
static void drawLabel(cairo_t *d, Font *f, Colour *fg, int x, int y,
		      const char *s, int shadow)
{
    if (shadow) drawText(d, f, &cShadow, x - 1, y + 1, s);
    drawText(d, f, fg, x, y, s);
}

static void drawBox(cairo_t *d, Colour *c, int x, int y, int w, int h)
{
    fillRect(d, c, x, y, w, 1);
    fillRect(d, c, x, y + h - 1, w, 1);
    fillRect(d, c, x, y + 1, 1, h - 2);
    fillRect(d, c, x + w - 1, y + 1, 1, h - 2);
}

/* cut a UTF-8 string so that it fits in w pixels, adding an ellipsis */
static void fitText(Font *f, char *s, size_t size, int w)
{
    size_t n = strlen(s);

    if (textWidth(f, s) <= w) return;
    while (n > 0) {
	do --n; while (n > 0 && ((unsigned char)s[n] & 0xc0) == 0x80);
	if (n + 4 > size) continue;
	memcpy(s + n, "\xe2\x80\xa6", 4);	/* … */
	if (textWidth(f, s) <= w) return;
    }
    s[0] = '\0';
}

/* a fontconfig name, as Xft takes it ("Noto Sans CJK JP:style=Bold:pixelsize=13"):
   fontconfig picks the face, Pango draws it at the size asked for */
static Font *openFont(const char *name, const char *fallback)
{
    Font *f = calloc(1, sizeof *f);
    PangoFontMetrics *m;
    double pixels = 13;
    FcPattern *pat = FcNameParse((const FcChar8 *)name);

    if (pat) {
	double v;
	FcResult r;
	FcPattern *match;
	if (FcPatternGetDouble(pat, FC_PIXEL_SIZE, 0, &v) == FcResultMatch) pixels = v;
	else if (FcPatternGetDouble(pat, FC_SIZE, 0, &v) == FcResultMatch) pixels = v * 96.0 / 72.0;
	FcConfigSubstitute(0, pat, FcMatchPattern);
	FcDefaultSubstitute(pat);
	if ((match = FcFontMatch(0, pat, &r))) {
	    f->desc = pango_fc_font_description_from_pattern(match, FALSE);
	    FcPatternDestroy(match);
	}
	FcPatternDestroy(pat);
    }
    if (!f->desc) {
	fprintf(stderr, EXENAME ": cannot open font \"%s\"\n", name);
	f->desc = pango_font_description_from_string(fallback);
    }
    pango_font_description_set_absolute_size(f->desc, pixels * PANGO_SCALE);
    m = pango_context_get_metrics(measureContext(), f->desc, 0);
    f->ascent = PANGO_PIXELS_CEIL(pango_font_metrics_get_ascent(m));
    f->descent = PANGO_PIXELS_CEIL(pango_font_metrics_get_descent(m));
    pango_font_metrics_unref(m);
    return f;
}

static int baseline(Font *f, int h)
{
    return (h - (f->ascent + f->descent)) / 2 + f->ascent;
}

/* ------------------------------------------------------------------ */
/* system information                                                 */

static int cpuPct = -1;
static unsigned long long cpuPrevTotal, cpuPrevIdle;
static long memTotalKb, memAvailKb;
static char wifiIf[32], lanIf[32];	/* the interfaces that are up, "": none */
static int netQ = -1;			/* Wi-Fi link quality in %, -1: unknown */
static int batPresent, batCap, batCharging, batFull;
static int acOnline = -1;	/* -1: not read yet */

static int readFile(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n;

    buf[0] = '\0';
    if (fd < 0) return -1;
    n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = '\0';
    return (int)n;
}

static void readCpu(void)
{
    char buf[512];
    unsigned long long v[8] = { 0 }, total = 0, idle;
    int i;

    if (readFile("/proc/stat", buf, sizeof buf) <= 0) return;
    if (sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
	       &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) < 4)
	return;
    for (i = 0; i < 8; ++i) total += v[i];
    idle = v[3] + v[4];		/* idle + iowait */
    if (cpuPrevTotal && total > cpuPrevTotal) {
	unsigned long long dt = total - cpuPrevTotal, di = idle - cpuPrevIdle;
	cpuPct = (int)((dt - di) * 100 / dt);
    }
    cpuPrevTotal = total;
    cpuPrevIdle = idle;
}

static void readMem(void)
{
    char buf[4096], *p;

    if (readFile("/proc/meminfo", buf, sizeof buf) <= 0) return;
    if ((p = strstr(buf, "MemTotal:")))     memTotalKb = atol(p + 9);
    if ((p = strstr(buf, "MemAvailable:"))) memAvailKb = atol(p + 13);
}

/*
 * Wi-Fi: a wireless interface that is up, with its link quality from
 * /proc/net/wireless. Wired: a physical interface that is up (virtual ones
 * such as tailscale0 have no device link). Both can be up at once.
 */
static void readNet(void)
{
    DIR *d = opendir("/sys/class/net");
    struct dirent *e;
    char path[512], buf[4096];

    netQ = -1;
    wifiIf[0] = lanIf[0] = '\0';
    if (!d) return;
    while ((e = readdir(d))) {
	struct stat st;

	if (e->d_name[0] == '.' || !strcmp(e->d_name, "lo")) continue;
	snprintf(path, sizeof path, "/sys/class/net/%s/operstate", e->d_name);
	if (readFile(path, buf, sizeof buf) <= 0 || strcmp(buf, "up")) continue;

	snprintf(path, sizeof path, "/sys/class/net/%s/wireless", e->d_name);
	if (stat(path, &st) == 0) {
	    snprintf(wifiIf, sizeof wifiIf, "%.31s", e->d_name);
	    if (readFile("/proc/net/wireless", buf, sizeof buf) > 0) {
		char key[300], *p;
		snprintf(key, sizeof key, "%s:", e->d_name);
		if ((p = strstr(buf, key))) {
		    int status;
		    double link;
		    if (sscanf(p + strlen(key), "%x %lf", &status, &link) == 2) {
			netQ = (int)(link * 100 / 70 + 0.5);
			if (netQ > 100) netQ = 100;
		    }
		}
	    }
	} else {
	    snprintf(path, sizeof path, "/sys/class/net/%s/device", e->d_name);
	    if (stat(path, &st) == 0 && !lanIf[0])
		snprintf(lanIf, sizeof lanIf, "%.31s", e->d_name);
	}
    }
    closedir(d);
}

/* a number from /sys/class/power_supply/<dev>/<what>, -1 if missing */
static long readSupply(const char *dev, const char *what)
{
    char path[512], buf[32];

    snprintf(path, sizeof path, "/sys/class/power_supply/%s/%s", dev, what);
    return readFile(path, buf, sizeof buf) > 0 ? atol(buf) : -1;
}

/* the system batteries (scope "Device" is a mouse or keyboard), added up
   when there are several (ThinkPads with BAT0 + BAT1) */
static void readBattery(void)
{
    DIR *d = opendir("/sys/class/power_supply");
    struct dirent *e;
    char path[512], buf[64];
    long now, full, sumNow = 0, sumFull = 0;
    int mains = -1, capSum = 0, nCap = 0, charging = 0, isFull = 0;

    batPresent = 0;
    if (!d) return;
    while ((e = readdir(d))) {
	if (e->d_name[0] == '.') continue;
	snprintf(path, sizeof path, "/sys/class/power_supply/%s/type", e->d_name);
	if (readFile(path, buf, sizeof buf) <= 0) continue;
	/* USB: USB-PD adapters (Chromebooks, Pinebook, many thin laptops) */
	if (!strcmp(buf, "Mains") || !strcmp(buf, "USB")) {
	    snprintf(path, sizeof path, "/sys/class/power_supply/%s/online", e->d_name);
	    if (readFile(path, buf, sizeof buf) > 0 && mains != 1) mains = atoi(buf) != 0;
	    continue;
	}
	if (strcmp(buf, "Battery")) continue;
	snprintf(path, sizeof path, "/sys/class/power_supply/%s/scope", e->d_name);
	if (readFile(path, buf, sizeof buf) > 0 && !strcmp(buf, "Device")) continue;
	snprintf(path, sizeof path, "/sys/class/power_supply/%s/present", e->d_name);
	if (readFile(path, buf, sizeof buf) > 0 && atoi(buf) == 0) continue;	/* empty bay */
	/* capacity is against the design size on some batteries (Apple's
	   bq20z451): a worn one never gets near 100, so prefer now/full */
	if ((now = readSupply(e->d_name, "charge_now")) >= 0 &&
	    (full = readSupply(e->d_name, "charge_full")) > 0)
	    ;
	else if ((now = readSupply(e->d_name, "energy_now")) >= 0)
	    full = readSupply(e->d_name, "energy_full");
	if (now >= 0 && full > 0) {
	    sumNow += now;
	    sumFull += full;
	} else if ((now = readSupply(e->d_name, "capacity")) >= 0) {
	    capSum += (int)now;
	    ++nCap;
	} else continue;
	snprintf(path, sizeof path, "/sys/class/power_supply/%s/status", e->d_name);
	if (readFile(path, buf, sizeof buf) > 0) {
	    charging |= !strcmp(buf, "Charging");
	    isFull |= !strcmp(buf, "Full") || !strcmp(buf, "Not charging");
	}
	batPresent = 1;
    }
    closedir(d);
    if (batPresent) {
	if (sumFull > 0)
	    batCap = sumNow >= sumFull ? 100 : (int)((sumNow * 100 + sumFull / 2) / sumFull);
	else batCap = capSum / nCap;
	batCharging = charging;
	batFull = isFull && !charging;
    }
    /* some batteries report Discharging while topped up on the adapter */
    if (mains == 1 && batPresent && !batCharging) batFull = 1;
    /* no adapter listed: on AC unless the battery is running down */
    acOnline = mains >= 0 ? mains : !batPresent || batCharging || batFull;
}

/*
 * Bluetooth, from the kernel: blocked in rfkill, or the adapter up
 * (HCIGETDEVINFO on an HCI socket, which needs no privileges), and the
 * connections, which show up as /sys/class/bluetooth/hci0:<handle>.
 */
#define BTPROTO_HCI	1
#define HCIGETDEVINFO	_IOR('H', 211, int)
#define HCI_UP		0x1

static int btState = -1;	/* -1: no adapter, 0: off, 1: on */
static int btConns;
static char btDev[16];		/* "hci0" */

static int btBlocked(void)
{
    DIR *d = opendir("/sys/class/rfkill");
    struct dirent *e;
    char path[512], buf[32];
    int blocked = 0;

    if (!d) return 0;
    while ((e = readdir(d))) {
	if (e->d_name[0] == '.') continue;
	snprintf(path, sizeof path, "/sys/class/rfkill/%s/type", e->d_name);
	if (readFile(path, buf, sizeof buf) <= 0 || strcmp(buf, "bluetooth")) continue;
	snprintf(path, sizeof path, "/sys/class/rfkill/%s/soft", e->d_name);
	if (readFile(path, buf, sizeof buf) > 0 && atoi(buf)) blocked = 1;
	snprintf(path, sizeof path, "/sys/class/rfkill/%s/hard", e->d_name);
	if (readFile(path, buf, sizeof buf) > 0 && atoi(buf)) blocked = 1;
    }
    closedir(d);
    return blocked;
}

static int btUp(int devId)
{
    static int sock = -2;
    union { uint16_t devId; unsigned char raw[512]; } info;
    uint32_t flags;

    if (sock == -2) sock = socket(AF_BLUETOOTH, SOCK_RAW | SOCK_CLOEXEC, BTPROTO_HCI);
    if (sock < 0) return 1;		/* cannot tell: trust rfkill */
    memset(&info, 0, sizeof info);
    info.devId = (uint16_t)devId;
    if (ioctl(sock, HCIGETDEVINFO, &info) < 0) return 0;
    memcpy(&flags, info.raw + 16, sizeof flags);	/* after dev_id, name, bdaddr */
    return (flags & HCI_UP) != 0;
}

static void readBluetooth(void)
{
    DIR *d = opendir("/sys/class/bluetooth");
    struct dirent *e;
    size_t n;

    btState = -1;
    btConns = 0;
    btDev[0] = '\0';
    if (!d) return;
    while ((e = readdir(d)))		/* the first adapter */
	if (!strncmp(e->d_name, "hci", 3) && !strchr(e->d_name, ':') &&
	    (!btDev[0] || strcmp(e->d_name, btDev) < 0))
	    snprintf(btDev, sizeof btDev, "%.15s", e->d_name);
    if (!btDev[0]) { closedir(d); return; }
    n = strlen(btDev);
    rewinddir(d);
    while ((e = readdir(d)))
	if (!strncmp(e->d_name, btDev, n) && e->d_name[n] == ':') ++btConns;
    closedir(d);
    btState = !btBlocked() && btUp(atoi(btDev + 3));
}

/* unblock Bluetooth in rfkill (the session user may write /dev/rfkill) */
static void btUnblock(void)
{
    struct { uint32_t idx; uint8_t type, op, soft, hard; } ev = { 0, 2, 3, 0, 0 };
    int fd = open("/dev/rfkill", O_WRONLY | O_CLOEXEC);	/* type 2: bluetooth, */
							/* op 3: change all */
    if (fd < 0) return;
    if (write(fd, &ev, sizeof ev) < 0)
	fprintf(stderr, PROGNAME ": /dev/rfkill: %s\n", strerror(errno));
    close(fd);
}


/* ------------------------------------------------------------------ */
/* applications (.desktop files)                                      */

typedef struct {
    char *id;			/* e.g. "firefox.desktop" */
    char *name;
    char *exec;
    int   terminal;
    int   cat;
} App;

static App *apps;
static int nApps;

/* main categories, in menu order; the last one catches everything else */
static const struct { const char *keys; const char *label; } cats[] = {
    { "Utility;",                  N_("Accessories") },
    { "Network;",                  N_("Internet") },
    { "Office;",                   N_("Office") },
    { "Graphics;",                 N_("Graphics") },
    { "AudioVideo;Audio;Video;",   N_("Multimedia") },
    { "Development;",              N_("Development") },
    { "Education;",                N_("Education") },
    { "Science;",                  N_("Science") },
    { "Game;",                     N_("Games") },
    { "System;",                   N_("System") },
    { "Settings;",                 N_("Settings") },
    { "",                          N_("Other") },
};
#define NCATS ((int)(sizeof cats / sizeof cats[0]))

static int categoryOf(const char *list)
{
    char tok[128];
    const char *p = list;

    while (*p) {
	size_t n = strcspn(p, ";");
	int i;
	if (n > 0 && n + 2 < sizeof tok) {
	    memcpy(tok, p, n);
	    tok[n] = ';'; tok[n + 1] = '\0';
	    for (i = 0; i < NCATS - 1; ++i) {
		const char *k = cats[i].keys;
		while ((k = strstr(k, tok))) {
		    if (k == cats[i].keys || k[-1] == ';') return i;
		    ++k;
		}
	    }
	}
	p += n;
	if (*p) ++p;
    }
    return NCATS - 1;
}

/* is any of the ';' separated names in list in XDG_CURRENT_DESKTOP? */
static int inCurrentDesktop(const char *list)
{
    const char *cur = getenv("XDG_CURRENT_DESKTOP");
    char buf[256], *tok, *save;

    if (!cur || !*cur) return 0;
    snprintf(buf, sizeof buf, "%s", cur);
    for (tok = strtok_r(buf, ":", &save); tok; tok = strtok_r(0, ":", &save)) {
	const char *p = list;
	size_t n = strlen(tok);
	while ((p = strstr(p, tok))) {
	    if ((p == list || p[-1] == ';') && (p[n] == ';' || p[n] == '\0'))
		return 1;
	    p += n;
	}
    }
    return 0;
}

static int inPath(const char *prog)
{
    const char *path = getenv("PATH");
    char *buf, *dir, *save, full[PATH_MAX];
    int found = 0;

    if (!prog || !*prog) return 0;
    if (strchr(prog, '/')) return access(prog, X_OK) == 0;
    buf = strdup(path && *path ? path : "/usr/local/bin:/usr/bin:/bin");	/* NixOS: PATH > 1 KB */
    for (dir = strtok_r(buf, ":", &save); dir && !found; dir = strtok_r(0, ":", &save)) {
	snprintf(full, sizeof full, "%s/%s", dir, prog);
	found = access(full, X_OK) == 0;
    }
    free(buf);
    return found;
}

/* drop the %f %u ... field codes; "%%" is a literal % */
static char *cleanExec(const char *e)
{
    char *out = malloc(strlen(e) + 1), *o = out;

    while (*e) {
	if (*e == '%') {
	    if (e[1] == '%') *o++ = '%';
	    e += e[1] ? 2 : 1;
	} else {
	    *o++ = *e++;
	}
    }
    while (o > out && isspace((unsigned char)o[-1])) --o;
    *o = '\0';
    return out;
}

static int isTrue(const char *v)
{
    return !strcmp(v, "true") || !strcmp(v, "1");
}

typedef struct { char **ids; int n, cap; } StrList;

static int strListHas(StrList *l, const char *s)
{
    int i;
    for (i = 0; i < l->n; ++i) if (!strcmp(l->ids[i], s)) return 1;
    return 0;
}

static void strListAdd(StrList *l, const char *s)
{
    if (l->n == l->cap) {
	l->cap = l->cap ? l->cap * 2 : 64;
	l->ids = realloc(l->ids, l->cap * sizeof *l->ids);
    }
    l->ids[l->n++] = strdup(s);
}

static void strListFree(StrList *l)
{
    int i;
    for (i = 0; i < l->n; ++i) free(l->ids[i]);
    free(l->ids);
    l->ids = 0; l->n = l->cap = 0;
}

/* "Name[ja_JP]" and "Name[ja]" for LC_MESSAGES=ja_JP.UTF-8 */
static char locKey[40], langKey[40];

static void setLocaleKeys(void)
{
    const char *l = setlocale(LC_MESSAGES, 0);
    char ll[32];
    size_t n;

    locKey[0] = langKey[0] = '\0';
    if (!l || !strcmp(l, "C") || !strcmp(l, "POSIX") || !strncmp(l, "C.", 2)) return;
    n = strcspn(l, ".@");
    if (n >= sizeof ll) return;
    memcpy(ll, l, n);
    ll[n] = '\0';
    snprintf(locKey, sizeof locKey, "Name[%s]", ll);
    ll[strcspn(ll, "_")] = '\0';
    snprintf(langKey, sizeof langKey, "Name[%s]", ll);
    if (!strcmp(langKey, locKey)) langKey[0] = '\0';
}

static void loadDesktopFile(const char *path, const char *id)
{
    char line[2048], name[512] = "", nameLoc[512] = "", nameLang[512] = "",
	exec[1024] = "",
	catList[512] = "", type[64] = "", tryExec[512] = "",
	onlyShow[256] = "", notShow[256] = "", domain[128] = "";
    int inEntry = 0, noDisplay = 0, terminal = 0;
    FILE *f;
    App *a;

    /* the compositor: the session starts it, and a second one from the
       menu only finds the first and exits, so the entry looks dead */
    if (!strcmp(id, "picom.desktop") || !strcmp(id, "compton.desktop")) return;
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
	char *k = line, *v, *p;

	line[strcspn(line, "\r\n")] = '\0';
	if (line[0] == '[') {
	    inEntry = !strcmp(line, "[Desktop Entry]");
	    continue;
	}
	if (!inEntry || line[0] == '#' || !(v = strchr(line, '='))) continue;
	p = v;
	while (p > k && isspace((unsigned char)p[-1])) --p;
	*p = '\0';
	++v;
	while (isspace((unsigned char)*v)) ++v;

	if      (!strcmp(k, "Name"))          setStr(name, sizeof name, v);
	else if (locKey[0] && !strcmp(k, locKey))  setStr(nameLoc, sizeof nameLoc, v);
	else if (langKey[0] && !strcmp(k, langKey)) setStr(nameLang, sizeof nameLang, v);
	else if (!strcmp(k, "Exec"))          setStr(exec, sizeof exec, v);
	else if (!strcmp(k, "Categories"))    setStr(catList, sizeof catList, v);
	else if (!strcmp(k, "Type"))          setStr(type, sizeof type, v);
	else if (!strcmp(k, "TryExec"))       setStr(tryExec, sizeof tryExec, v);
	else if (!strcmp(k, "OnlyShowIn"))    setStr(onlyShow, sizeof onlyShow, v);
	else if (!strcmp(k, "NotShowIn"))     setStr(notShow, sizeof notShow, v);
	else if (!strcmp(k, "NoDisplay"))     noDisplay |= isTrue(v);
	else if (!strcmp(k, "Hidden"))        noDisplay |= isTrue(v);
	else if (!strcmp(k, "Terminal"))      terminal = isTrue(v);
	else if (!strcmp(k, "X-GNOME-Gettext-Domain") ||
		 (!domain[0] && !strcmp(k, "X-Ubuntu-Gettext-Domain")))
					      setStr(domain, sizeof domain, v);
    }
    fclose(f);

    if (strcmp(type, "Application") || noDisplay || !name[0] || !exec[0])
	return;
    if (tryExec[0] && !inPath(tryExec)) return;
    if (onlyShow[0] && !inCurrentDesktop(onlyShow)) return;
    if (notShow[0] && inCurrentDesktop(notShow)) return;

    apps = realloc(apps, (nApps + 1) * sizeof *apps);
    a = &apps[nApps++];
    a->id = strdup(id);
    /* Ubuntu keeps many translations in language packs, not in the file */
    if (!nameLoc[0]) setStr(nameLoc, sizeof nameLoc, nameLang);
    if (!nameLoc[0] && domain[0]) setStr(nameLoc, sizeof nameLoc, dgettext(domain, name));
    a->name = strdup(nameLoc[0] ? nameLoc : name);
    a->exec = cleanExec(exec);
    a->terminal = terminal;
    a->cat = categoryOf(catList);
}

static int appCmp(const void *x, const void *y)
{
    return strcoll(((const App *)x)->name, ((const App *)y)->name);
}

static void freeApps(void)
{
    int i;
    for (i = 0; i < nApps; ++i) {
	free(apps[i].id); free(apps[i].name); free(apps[i].exec);
    }
    free(apps);
    apps = 0; nApps = 0;
}

/*
 * $XDG_DATA_HOME/applications first, then each of $XDG_DATA_DIRS. The
 * first file with a given id wins, so a Hidden=true copy in
 * ~/.local/share/applications hides the system one.
 */
static void loadApps(void)
{
    const char *home = getenv("HOME"), *dh = getenv("XDG_DATA_HOME"),
	*dd = getenv("XDG_DATA_DIRS");
    char *dirs, *dir, *save;
    StrList seen = { 0 };
    size_t n;

    freeApps();
    if (!home) home = ".";
    if (!(dd && *dd)) dd = "/usr/local/share:/usr/share";
    /* XDG_DATA_HOME, XDG_DATA_DIRS (any length: NixOS), then the Flatpak
       exports in case the session did not add them; missing dirs are skipped */
    n = strlen(home) * 2 + strlen(dd) + (dh ? strlen(dh) : 0) + 128;
    dirs = malloc(n);
    snprintf(dirs, n, "%s%s%s:%s:%s/.local/share/flatpak/exports/share:/var/lib/flatpak/exports/share",
	     dh && *dh ? dh : home, dh && *dh ? "" : "/.local/share", "", dd, home);

    for (dir = strtok_r(dirs, ":", &save); dir; dir = strtok_r(0, ":", &save)) {
	char path[1024], file[1400];
	DIR *d;
	struct dirent *e;

	snprintf(path, sizeof path, "%s/applications", dir);
	if (!(d = opendir(path))) continue;
	while ((e = readdir(d))) {
	    size_t n = strlen(e->d_name);
	    if (n < 9 || strcmp(e->d_name + n - 8, ".desktop")) continue;
	    if (strListHas(&seen, e->d_name)) continue;
	    strListAdd(&seen, e->d_name);
	    snprintf(file, sizeof file, "%s/%s", path, e->d_name);
	    loadDesktopFile(file, e->d_name);
	}
	closedir(d);
    }
    strListFree(&seen);
    qsort(apps, nApps, sizeof *apps, appCmp);
}


/* ------------------------------------------------------------------ */
/* favourites: one .desktop file name per line. With sync_wm2tj they are
   the wm2tj menu's (~/.config/wm2tj/favorites), which may also hold
   "Name" command lines; those are kept as they are. Until that file
   exists (wm2tj may still take its favourites from elsewhere) our own
   list is shown; the first change writes the shared file. Each change
   then runs wm2tj_menu_command so wm2tj's menu follows. */

#define FAVS_HEADER "# wm2tj favourites (edited with wm2tj-favorites; shown top to bottom)\n" \
		    "# format: foo.desktop  or  \"name\" command\n"

static StrList favs;
static void spawn(const char *cmd);

static void favsDir(char *buf, size_t n)
{
    size_t len = strlen(configDir) - strlen("/" PROGNAME);

    if (cfg.syncWm2tj) snprintf(buf, n, "%.*s/wm2tj", (int)len, configDir);
    else snprintf(buf, n, "%s", configDir);
}

static void loadFavs(void)
{
    char dir[560], path[600], line[512];
    FILE *f;

    strListFree(&favs);
    favsDir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s/favorites", dir);
    if (!(f = fopen(path, "r")) && cfg.syncWm2tj) {
	snprintf(path, sizeof path, "%s/favorites", configDir);
	f = fopen(path, "r");
    }
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
	line[strcspn(line, "\r\n")] = '\0';
	if (line[0] && line[0] != '#' && !strListHas(&favs, line))
	    strListAdd(&favs, line);
    }
    fclose(f);
}

/* a "Name" command line: the name into name, returns the command */
static const char *favCommand(const char *line, char *name, size_t n)
{
    const char *q;

    if (line[0] != '"' || !(q = strchr(line + 1, '"'))) return 0;
    snprintf(name, n, "%.*s", (int)(q - line - 1), line + 1);
    while (isspace((unsigned char)*++q)) ;
    return *q ? q : 0;
}

static void saveFavs(void)
{
    char dir[560], path[600], tmp[620], line[512];
    FILE *f, *old;
    int i;

    favsDir(dir, sizeof dir);
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/favorites", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    if (!(f = fopen(tmp, "w"))) {
	fprintf(stderr, PROGNAME ": cannot write %s: %s\n", tmp, strerror(errno));
	return;
    }
    if ((old = fopen(path, "r"))) {	/* keep the comments at the top */
	while (fgets(line, sizeof line, old) && line[0] == '#') fputs(line, f);
	fclose(old);
    } else if (cfg.syncWm2tj) {
	fputs(FAVS_HEADER, f);
    }
    for (i = 0; i < favs.n; ++i) fprintf(f, "%s\n", favs.ids[i]);
    if (fclose(f) == 0 && rename(tmp, path) == 0 && cfg.syncWm2tj)
	spawn(cfg.syncCmd);
}

static void toggleFav(const char *id)
{
    int i;

    for (i = 0; i < favs.n; ++i) {
	if (!strcmp(favs.ids[i], id)) {
	    free(favs.ids[i]);
	    memmove(&favs.ids[i], &favs.ids[i + 1], (favs.n - i - 1) * sizeof *favs.ids);
	    --favs.n;
	    saveFavs();
	    return;
	}
    }
    strListAdd(&favs, id);
    saveFavs();
}


/* ------------------------------------------------------------------ */
/* launching                                                          */

static void spawn(const char *cmd)
{
    pid_t pid;

    if (!cmd || !*cmd) return;
    pid = fork();
    if (pid == 0) {
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	sigaction(SIGCHLD, &sa, 0);
	sigaction(SIGHUP, &sa, 0);
	sigaction(SIGTERM, &sa, 0);
	setsid();
	execl("/bin/sh", "sh", "-c", cmd, (char *)0);
	_exit(127);
    }
    if (pid < 0) fprintf(stderr, PROGNAME ": fork: %s\n", strerror(errno));
}

static void launchApp(const App *a)
{
    if (a->terminal) {
	char *cmd = malloc(strlen(cfg.terminal) + strlen(a->exec) + 8);
	sprintf(cmd, "%s -e %s", cfg.terminal, a->exec);
	spawn(cmd);
	free(cmd);
    } else {
	spawn(a->exec);
    }
}

/* copy text that may be cut short without leaving half a UTF-8 character */
static void copyText(char *dst, size_t n, const char *src)
{
    size_t len = strlen(src);

    if (len >= n) {
	len = n - 1;
	while (len > 0 && ((unsigned char)src[len] & 0xc0) == 0x80) --len;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

/* run a command and wait for it; the sound and input method ones are quick */
static void runWait(char *const argv[])
{
    pid_t pid = fork();

    if (pid == 0) {
	struct sigaction sa;
	int fd = open("/dev/null", O_RDWR | O_CLOEXEC);
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	sigaction(SIGCHLD, &sa, 0);
	sigaction(SIGPIPE, &sa, 0);
	if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); }
	execvp(argv[0], argv);
	_exit(127);
    }
    if (pid > 0) waitpid(pid, 0, 0);	/* SA_NOCLDWAIT: returns once it has gone */
}


/* ------------------------------------------------------------------ */
/* sound (PipeWire through wpctl, or PulseAudio through pactl)        */

enum { SND_NONE, SND_WPCTL, SND_PACTL };
static int sndTool;
static int volPct = -1, volMuted, micMuted;	/* volPct -1: no sound server */

typedef struct { char id[128]; char name[96]; int isDefault; } Sink;
#define MAXSINKS 16
static Sink sinks[MAXSINKS];
static int nSinks;

static const char *sndDevice(int source)
{
    if (sndTool == SND_WPCTL) return source ? "@DEFAULT_AUDIO_SOURCE@" : "@DEFAULT_AUDIO_SINK@";
    return source ? "@DEFAULT_SOURCE@" : "@DEFAULT_SINK@";
}

/*
 * The level of the default output (or input) in %, -1 without a server.
 * wpctl: "Volume: 0.40 [MUTED]"; pactl: "Volume: front-left: 26214 /  40% /
 * -23.88 dB, ..." and "Mute: yes".
 */
static int readLevel(int source, int *muted)
{
    const char *kind = source ? "source" : "sink", *dev = sndDevice(source);
    char cmd[256], line[512], *s;
    int pct = -1;
    FILE *p;

    *muted = 0;
    if (sndTool == SND_WPCTL)
	snprintf(cmd, sizeof cmd, "LC_ALL=C wpctl get-volume %s 2>/dev/null", dev);
    else if (sndTool == SND_PACTL)
	snprintf(cmd, sizeof cmd, "LC_ALL=C pactl get-%s-volume %s 2>/dev/null; "
		 "LC_ALL=C pactl get-%s-mute %s 2>/dev/null", kind, dev, kind, dev);
    else return -1;
    if (!(p = popen(cmd, "r"))) return -1;
    while (fgets(line, sizeof line, p)) {
	if (!strncmp(line, "Volume:", 7)) {
	    if (sndTool == SND_WPCTL) {
		pct = (int)(strtod(line + 7, 0) * 100 + 0.5);
		*muted = strstr(line, "[MUTED]") != 0;
	    } else if ((s = strchr(line, '%'))) {
		while (s > line && isdigit((unsigned char)s[-1])) --s;
		pct = atoi(s);
	    }
	} else if (!strncmp(line, "Mute:", 5)) {
	    *muted = strstr(line, "yes") != 0;
	}
    }
    pclose(p);
    return pct;
}

static void readVolume(void)
{
    volPct = readLevel(0, &volMuted);
}

/* the output to v%, and out of mute if asked */
static void setVolumePct(int v, int unmute)
{
    char pct[16], *dev = (char *)sndDevice(0);

    if (!sndTool) return;
    snprintf(pct, sizeof pct, "%d%%", v);
    if (sndTool == SND_WPCTL) {
	char *um[] = { "wpctl", "set-mute", dev, "0", 0 };
	char *set[] = { "wpctl", "set-volume", dev, pct, 0 };
	if (volMuted && unmute) runWait(um);
	runWait(set);
    } else {
	char *um[] = { "pactl", "set-sink-mute", dev, "0", 0 };
	char *set[] = { "pactl", "set-sink-volume", dev, pct, 0 };
	if (volMuted && unmute) runWait(um);
	runWait(set);
    }
    volPct = v;
    if (unmute) volMuted = 0;
}

/* the volume keys and the scroll wheel: up to 100%, or what it already is */
static void changeVolume(int steps)
{
    int v, top;

    if (!sndTool || cfg.volumeStep <= 0) return;
    if (volPct < 0) readVolume();
    if (volPct < 0) return;
    top = volPct > 100 ? volPct : 100;
    v = volPct + steps * cfg.volumeStep;
    if (v > top) v = top;
    if (v < 0) v = 0;
    setVolumePct(v, steps > 0);
    readVolume();
}

static void toggleMute(int source)
{
    char *dev = (char *)sndDevice(source);
    char *wp[] = { "wpctl", "set-mute", dev, "toggle", 0 };
    char *pa[] = { "pactl", source ? "set-source-mute" : "set-sink-mute", dev, "toggle", 0 };

    if (!sndTool) return;
    runWait(sndTool == SND_WPCTL ? wp : pa);
    if (source) readLevel(1, &micMuted);
    else readVolume();
}

static void addSink(const char *id, const char *name, int isDefault)
{
    Sink *s;
    if (nSinks >= MAXSINKS) return;
    s = &sinks[nSinks++];
    copyText(s->id, sizeof s->id, id);
    copyText(s->name, sizeof s->name, name);
    s->isDefault = isDefault;
}

/* a filter's own name is a node name ("audio_effect.j313-convolver"):
   its description ("MacBook Air J313 Speakers") reads better */
static void sinkDescription(Sink *s)
{
    char cmd[64], line[512], *b, *e;
    FILE *p;

    snprintf(cmd, sizeof cmd, "LC_ALL=C wpctl inspect %s 2>/dev/null", s->id);
    if (!(p = popen(cmd, "r"))) return;
    while (fgets(line, sizeof line, p))
	if (strstr(line, "node.description = \"") && (b = strchr(line, '"') + 1) &&
	    (e = strrchr(b, '"')) && e > b) {
	    *e = '\0';
	    copyText(s->name, sizeof s->name, b);
	    break;
	}
    pclose(p);
}

/*
 * The outputs. wpctl status lists them under Audio, as
 * " │  *   55. Built-in Audio Analog Stereo [vol: 0.40]" (* for the default);
 * filters that take sound in are outputs too, as
 * " │  *   77. audio_effect.j313-convolver   [Audio/Sink]" (the speakers of
 * an Apple silicon Mac under Asahi Linux, behind their DSP).
 * pactl prints the default's name, then "Name:" and "Description:" per sink.
 */
static void loadSinks(void)
{
    char line[512], def[128] = "", id[128] = "", *s, *e;
    FILE *p;

    nSinks = 0;
    if (sndTool == SND_WPCTL) {
	int audio = 0, in = 0, star, first = -1, i;
	if (!(p = popen("LC_ALL=C wpctl status 2>/dev/null", "r"))) return;
	while (fgets(line, sizeof line, p)) {
	    int filter;
	    line[strcspn(line, "\n")] = '\0';
	    if (isalpha((unsigned char)line[0])) { audio = !strncmp(line, "Audio", 5); continue; }
	    if (!audio) continue;
	    if (strstr(line, "─ ")) {
		in = strstr(line, "Sinks:") ? 1 : strstr(line, "Filters:") ? 2 : 0;
		continue;
	    }
	    if (!in) continue;
	    filter = in == 2;
	    if (filter && !strstr(line, "[Audio/Sink]")) continue;
	    for (s = line, star = 0; *s && !isdigit((unsigned char)*s); ++s)
		if (*s == '*') star = 1;
	    snprintf(id, sizeof id, "%ld", strtol(s, &e, 10));
	    if (!*s || *e != '.') continue;
	    for (++e; *e == ' '; ++e) ;
	    if ((s = strstr(e, filter ? " [Audio/Sink]" : " [vol:"))) *s = '\0';
	    for (s = e + strlen(e); s > e && s[-1] == ' '; ) *--s = '\0';
	    if (!*e) continue;
	    if (filter && first < 0) first = nSinks;
	    addSink(id, e, star);
	}
	pclose(p);
	for (i = first; i >= 0 && i < nSinks; ++i) sinkDescription(&sinks[i]);
    } else if (sndTool == SND_PACTL) {
	if (!(p = popen("LC_ALL=C pactl get-default-sink 2>/dev/null; "
			"LC_ALL=C pactl list sinks 2>/dev/null", "r"))) return;
	while (fgets(line, sizeof line, p)) {
	    line[strcspn(line, "\n")] = '\0';
	    for (s = line; *s == ' ' || *s == '\t'; ++s) ;
	    if (!def[0] && s == line && strncmp(line, "Sink #", 6))
		copyText(def, sizeof def, line);
	    else if (!strncmp(s, "Name: ", 6))
		copyText(id, sizeof id, s + 6);
	    else if (!strncmp(s, "Description: ", 13) && id[0]) {
		addSink(id, s + 13, !strcmp(id, def));
		id[0] = '\0';
	    }
	}
	pclose(p);
    }
}

static void setDefaultSink(const Sink *s)
{
    char *wp[] = { "wpctl", "set-default", (char *)s->id, 0 };
    char *pa[] = { "pactl", "set-default-sink", (char *)s->id, 0 };

    runWait(sndTool == SND_WPCTL ? wp : pa);
    readVolume();
}

/* ------------------------------------------------------------------ */
/* input method: fcitx5 (fcitx5-remote), IBus (ibus), or the XKB group */

enum { IM_NONE, IM_FCITX5, IM_IBUS, IM_XKB };
static int haveFcitx, haveIbus, xkbBase = -1;
static int imKind;		/* which one the indicator shows */
static char imName[64];		/* "keyboard-jp", "mozc-on", "xkb:us::eng", "1:ru"; "": none */
static char imTitle[96], imLabel[32];
static int imActive;		/* an input method, not just a keyboard layout */

static int imNameOk(const char *s)
{
    if (!*s) return 0;
    for (; *s; ++s)
	if (!isalnum((unsigned char)*s) && !strchr("-_.:+@", *s)) return 0;
    return 1;
}

/* input_method auto (the first one running) or one of them */
static int imWanted(int kind)
{
    static const char *names[] = { "none", "fcitx5", "ibus", "xkb" };
    return !strcmp(cfg.inputMethod, "auto") || !strcmp(cfg.inputMethod, names[kind]);
}

/* the first line a command prints, if it is a plausible name */
static int readName(const char *cmd, char *buf, size_t n)
{
    FILE *p;

    buf[0] = '\0';
    if ((p = popen(cmd, "r"))) {
	if (!fgets(buf, n, p)) buf[0] = '\0';
	pclose(p);
    }
    buf[strcspn(buf, "\r\n")] = '\0';
    if (!imNameOk(buf)) buf[0] = '\0';	/* not running: an error message */
    return buf[0] != '\0';
}

/* fcitx5: the layout of a keyboard, or Label= and Name= from the input
   method's fcitx5/inputmethod/<name>.conf, what fcitx5 itself shows */
static void fcitxDescribe(void)
{
    const char *dirs = getenv("XDG_DATA_DIRS");
    char *list, *d, *save, path[PATH_MAX], line[256];
    FILE *f;

    snprintf(imTitle, sizeof imTitle, "%s", imName);
    imActive = strncmp(imName, "keyboard-", 9) != 0;
    if (!imActive) {			/* keyboard-us-dvorak: "us" */
	snprintf(imLabel, sizeof imLabel, "%.*s", (int)strcspn(imName + 9, "-"), imName + 9);
	snprintf(imTitle, sizeof imTitle, "%s", imLabel);
	return;
    }
    snprintf(imLabel, sizeof imLabel, "%.2s", imName);
    list = strdup(dirs && *dirs ? dirs : "/usr/local/share:/usr/share");
    for (d = strtok_r(list, ":", &save); d; d = strtok_r(0, ":", &save)) {
	snprintf(path, sizeof path, "%s/fcitx5/inputmethod/%s.conf", d, imName);
	if (!(f = fopen(path, "re"))) continue;
	while (fgets(line, sizeof line, f)) {
	    line[strcspn(line, "\r\n")] = '\0';
	    if (!strncmp(line, "Label=", 6) && line[6])
		copyText(imLabel, sizeof imLabel, line + 6);
	    else if (!strncmp(line, "Name=", 5) && line[5])
		copyText(imTitle, sizeof imTitle, line + 5);
	}
	fclose(f);
	break;
    }
}

/*
 * IBus. An engine is described in a component file (ibus/component/NAME.xml)
 * by an <engine> block with <name>, <symbol> (what IBus's own panel shows:
 * "あ", "拼", "한"), <longname> and <layout>. Some components list their
 * engines by running a program instead: <engines exec="… --xml"/>.
 */
typedef struct { char name[64], symbol[32], longname[96], layout[32]; } IbusEngine;
#define IBUS_CACHE 32
static IbusEngine ibusCache[IBUS_CACHE];
static int nIbusCache;

/* the text of <tag> inside [blk, end), with the usual entities */
static void xmlTag(const char *blk, const char *end, const char *tag, char *out, size_t n)
{
    static const char *ent[][2] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" },
				    { "&quot;", "\"" }, { "&apos;", "'" } };
    char open[40], close[40], tmp[256];
    const char *s, *e;
    size_t k = 0, i;

    out[0] = '\0';
    snprintf(open, sizeof open, "<%s>", tag);
    snprintf(close, sizeof close, "</%s>", tag);
    if (!(s = strstr(blk, open)) || s >= end) return;
    s += strlen(open);
    if (!(e = strstr(s, close)) || e > end) return;
    while (s < e && k + 1 < sizeof tmp) {
	for (i = 0; i < 5; ++i)
	    if (!strncmp(s, ent[i][0], strlen(ent[i][0]))) break;
	if (i < 5) { tmp[k++] = ent[i][1][0]; s += strlen(ent[i][0]); }
	else tmp[k++] = *s++;
    }
    tmp[k] = '\0';
    copyText(out, n, tmp);
}

static int ibusFindIn(const char *xml, const char *name, IbusEngine *out)
{
    const char *b = xml, *e;
    char nm[128];

    while ((b = strstr(b, "<engine>")) && (e = strstr(b, "</engine>"))) {
	xmlTag(b, e, "name", nm, sizeof nm);
	if (!strcmp(nm, name)) {
	    snprintf(out->name, sizeof out->name, "%s", name);
	    xmlTag(b, e, "symbol", out->symbol, sizeof out->symbol);
	    xmlTag(b, e, "longname", out->longname, sizeof out->longname);
	    xmlTag(b, e, "layout", out->layout, sizeof out->layout);
	    return 1;
	}
	b = e + 9;
    }
    return 0;
}

static char *slurp(FILE *f)
{
    size_t len = 0, cap = 0, r;
    char *buf = 0;

    do {
	if (cap - len < 4097) buf = realloc(buf, cap += 65536);
	r = fread(buf + len, 1, cap - len - 1, f);
	len += r;
    } while (r > 0);
    buf[len] = '\0';
    return buf;
}

/* look the engine up in every component file; the result is kept */
static const IbusEngine *ibusEngine(const char *name)
{
    const char *env = getenv("IBUS_COMPONENT_PATH"), *dd = getenv("XDG_DATA_DIRS");
    const char *sub = "";
    char *list, *d, *save, path[PATH_MAX + 300], compdir[PATH_MAX];
    IbusEngine e;
    int i, found = 0;

    for (i = 0; i < nIbusCache; ++i)
	if (!strcmp(ibusCache[i].name, name)) return &ibusCache[i];
    memset(&e, 0, sizeof e);
    /* IBUS_COMPONENT_PATH, else <each XDG data dir>/ibus/component (NixOS has
       no /usr/share; its dirs are in XDG_DATA_DIRS) */
    if (env && *env) list = strdup(env);
    else {
	list = strdup(dd && *dd ? dd : "/usr/local/share:/usr/share");
	sub = "/ibus/component";
    }
    for (d = strtok_r(list, ":", &save); d && !found; d = strtok_r(0, ":", &save)) {
	DIR *dir;
	snprintf(compdir, sizeof compdir, "%s%s", d, sub);
	d = compdir;
	dir = opendir(d);
	struct dirent *de;
	if (!dir) continue;
	while (!found && (de = readdir(dir))) {
	    char *xml, *x, *q;
	    FILE *f;
	    size_t l = strlen(de->d_name);
	    if (l < 5 || strcmp(de->d_name + l - 4, ".xml")) continue;
	    snprintf(path, sizeof path, "%s/%s", d, de->d_name);
	    if (!(f = fopen(path, "re"))) continue;
	    xml = slurp(f);
	    fclose(f);
	    found = ibusFindIn(xml, name, &e);
	    if (!found && (x = strstr(xml, "<engines exec=\"")) &&
		(q = strchr(x += 15, '"'))) {
		*q = '\0';
		if ((f = popen(x, "r"))) {
		    char *out = slurp(f);
		    pclose(f);
		    found = ibusFindIn(out, name, &e);
		    free(out);
		}
	    }
	    free(xml);
	}
	closedir(dir);
    }
    if (!found) snprintf(e.name, sizeof e.name, "%s", name);
    i = nIbusCache < IBUS_CACHE ? nIbusCache++ : IBUS_CACHE - 1;
    ibusCache[i] = e;
    return &ibusCache[i];
}

/* xkb:us::eng is a plain layout; another engine is an input method, shown
   lit unless its symbol is plain ASCII (a direct-input mode: Mozc's "A") */
static void ibusDescribe(void)
{
    const IbusEngine *e = ibusEngine(imName);
    const char *s;

    snprintf(imTitle, sizeof imTitle, "%s", e->longname[0] ? e->longname : imName);
    if (!strncmp(imName, "xkb:", 4)) {
	imActive = 0;
	snprintf(imLabel, sizeof imLabel, "%.*s", (int)strcspn(imName + 4, ":"), imName + 4);
	return;
    }
    if (e->symbol[0]) {
	copyText(imLabel, sizeof imLabel, e->symbol);
	for (imActive = 0, s = e->symbol; *s; ++s)
	    if ((unsigned char)*s >= 0x80) imActive = 1;
    } else {
	snprintf(imLabel, sizeof imLabel, "%.2s", imName);
	imActive = 1;
    }
}

/*
 * XKB: several layouts without an input method framework (setxkbmap -layout
 * us,ru). The layouts are in the root window's _XKB_RULES_NAMES, the
 * current one is the keyboard's group; a change arrives as an XKB event.
 */
/* the XKB layout group belongs to the compositor under Wayland: not shown */
static int readXkb(char *buf, size_t n)
{
    (void)n;
    buf[0] = '\0';
    return 0;
}

static void xkbDescribe(void)
{
    imActive = 0;
    snprintf(imLabel, sizeof imLabel, "%.31s", imName);
    snprintf(imTitle, sizeof imTitle, "%s", imName);
}

static int readOne(int kind, char *buf, size_t n)
{
    switch (kind) {
    case IM_FCITX5:
	return haveFcitx && imWanted(kind) && readName("fcitx5-remote -n 2>/dev/null", buf, n);
    case IM_IBUS:
	return haveIbus && imWanted(kind) && readName("ibus engine 2>/dev/null", buf, n);
    case IM_XKB:
	return xkbBase >= 0 && imWanted(kind) && readXkb(buf, n);
    }
    return 0;
}

/* the current input method; every second while one is shown (fcitx5
   about 5 ms, ibus about 20 ms), every five seconds otherwise */
static void trayRefilter(void);

static void readIme(void)
{
    char buf[64] = "";
    int kind = IM_NONE, k, was = imKind;

    if (imKind != IM_NONE && readOne(imKind, buf, sizeof buf)) kind = imKind;
    for (k = IM_FCITX5; !kind && k <= IM_XKB; ++k)
	if (k != imKind && readOne(k, buf, sizeof buf)) kind = k;
    if (kind == imKind && !strcmp(buf, imName)) return;
    imKind = kind;
    snprintf(imName, sizeof imName, "%s", buf);
    if (kind == IM_FCITX5) fcitxDescribe();
    else if (kind == IM_IBUS) ibusDescribe();
    else if (kind == IM_XKB) xkbDescribe();
    if (kind != was) trayRefilter();	/* the input method's own icon comes and goes with ours */
}

/* the menu of input methods (IBus) or layouts (XKB) */
typedef struct { char id[64]; char label[128]; int current; } Ime;
#define MAXIMES 24
static Ime imes[MAXIMES];
static int nImes;

static void addIme(const char *id, const char *label, int current)
{
    Ime *m;
    if (nImes >= MAXIMES) return;
    m = &imes[nImes++];
    snprintf(m->id, sizeof m->id, "%s", id);
    copyText(m->label, sizeof m->label, label);
    m->current = current;
}

/* IBus: the engines chosen in its preferences (preload-engines), as
   ['xkb:us::eng', 'mozc-jp'] */
static void loadImes(void)
{
    char line[2048], *s, *e;
    FILE *p;
    int cur = 0;

    nImes = 0;
    if (imKind == IM_IBUS) {
	if ((p = popen("gsettings get org.freedesktop.ibus.general preload-engines 2>/dev/null", "r"))) {
	    if (!fgets(line, sizeof line, p)) line[0] = '\0';
	    pclose(p);
	    for (s = line; (s = strchr(s, '\'')) && (e = strchr(s + 1, '\'')); s = e + 1) {
		const IbusEngine *en;
		*e = '\0';
		if (!imNameOk(s + 1)) continue;
		en = ibusEngine(s + 1);
		addIme(s + 1, en->longname[0] ? en->longname : en->name, !strcmp(s + 1, imName));
		cur |= !strcmp(s + 1, imName);
	    }
	}
	if (!cur && imName[0]) {	/* chosen some other way: still listed */
	    memmove(&imes[1], &imes[0], (nImes < MAXIMES ? nImes : MAXIMES - 1) * sizeof *imes);
	    if (nImes < MAXIMES) ++nImes;
	    snprintf(imes[0].id, sizeof imes[0].id, "%s", imName);
	    copyText(imes[0].label, sizeof imes[0].label, imTitle);
	    imes[0].current = 1;
	}
    }
}

static void selectIme(const Ime *m)
{
    if (imKind == IM_IBUS) {
	char *argv[] = { "ibus", "engine", (char *)m->id, 0 };
	runWait(argv);
    }
    readIme();
}

/* a click on the clock: clock_command, else a calendar that is installed
   ("none" for nothing) */
static void openClock(void)
{
    static const char *const cals[] = { "gsimplecal", "orage", "gnome-calendar",
					"zenity --calendar", "yad --calendar" };
    size_t i;

    if (!strcmp(cfg.clockCmd, "none")) return;
    if (cfg.clockCmd[0]) { spawn(cfg.clockCmd); return; }
    for (i = 0; i < sizeof cals / sizeof *cals; ++i) {
	char prog[32];
	snprintf(prog, sizeof prog, "%.*s", (int)strcspn(cals[i], " "), cals[i]);
	if (inPath(prog)) { spawn(cals[i]); return; }
    }
}

/* fcitx5 has no menu: a click switches, like its own key */
static void toggleIme(void)
{
    char *argv[] = { "fcitx5-remote", "-t", 0 };
    runWait(argv);
    readIme();
}


/* ------------------------------------------------------------------ */
/* Wayland                                                            */

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct wl_keyboard *keyboard;
static struct wl_output *output;		/* the bar's; 0: unplugged, waiting for one */
static struct ext_workspace_manager_v1 *workspaceManager;
static struct ext_idle_notifier_v1 *idleNotifier;
static struct zwlr_output_power_manager_v1 *powerManager;
static struct xdg_activation_v1 *activation;
static struct zwlr_layer_shell_v1 *layerShell;
static struct zwlr_foreign_toplevel_manager_v1 *toplevelManager;
static struct wp_cursor_shape_manager_v1 *cursorShapeManager;
static struct wp_cursor_shape_device_v1 *cursorShape;
static int outW, outH, outScale = 1;		/* the output's mode, in pixels */
static struct xkb_context *xkbCtx;
static struct xkb_keymap *xkbMap;
static struct xkb_state *xkbState;

/* shared memory the compositor shows; each surface draws in turn into one
   it does not hold */
typedef struct {
    struct wl_buffer *wb;
    cairo_surface_t *img;
    void *data;
    size_t size;
    int w, h, busy;
} Buf;

#define NBUF 3
typedef struct {
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    int w, h;			/* in bar units (surface coordinates), from configure */
    int configured;
    int scale;			/* of the buffers drawn last */
    Buf buf[NBUF];
} Surf;

static Surf barSurf, menuSurf, tipSurf;

static void drawBar(void);
static void outputGone(void);
static void closeMenus(int from);
static void flushMenus(void);
static void drawTip(void);
static void barConfigured(void);

static void bufReleased(void *data, struct wl_buffer *wb)
{
    (void)wb;
    ((Buf *)data)->busy = 0;
}
static const struct wl_buffer_listener bufListener = { bufReleased };

static void bufFree(Buf *b)
{
    if (b->wb) wl_buffer_destroy(b->wb);
    if (b->img) cairo_surface_destroy(b->img);
    if (b->data) munmap(b->data, b->size);
    memset(b, 0, sizeof *b);
}

static int bufMake(Buf *b, int w, int h)
{
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w), fd;
    size_t size = (size_t)stride * h;
    struct wl_shm_pool *pool;
    void *data;

    fd = memfd_create(EXENAME, MFD_CLOEXEC);
    if (fd < 0) return 0;
    if (ftruncate(fd, (off_t)size) < 0 ||
	(data = mmap(0, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
	close(fd);
	return 0;
    }
    pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    b->wb = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(b->wb, &bufListener, b);
    b->img = cairo_image_surface_create_for_data(data, CAIRO_FORMAT_ARGB32, w, h, stride);
    b->data = data;
    b->size = size;
    b->w = w;
    b->h = h;
    return 1;
}

/* a cairo context in bar units on a free buffer of s; 0 until s is
   configured (or while the compositor holds every buffer) */
static cairo_t *surfBegin(Surf *s, Buf **out)
{
    int pw, ph, i, tries;
    Buf *b = 0;
    cairo_t *cr;

    if (!s->surface || !s->configured || s->w <= 0 || s->h <= 0) return 0;
    s->scale = outScale;
    pw = s->w * s->scale;
    ph = s->h * s->scale;
    for (tries = 0; !b && tries < 2; ++tries) {
	for (i = 0; i < NBUF && !b; ++i) if (!s->buf[i].busy) b = &s->buf[i];
	if (!b) wl_display_roundtrip(display);	/* let it give one back */
    }
    if (!b) return 0;
    if (b->w != pw || b->h != ph) {
	bufFree(b);
	if (!bufMake(b, pw, ph)) return 0;
    }
    cr = cairo_create(b->img);
    cairo_set_font_options(cr, fontOptions());
    cairo_scale(cr, s->scale, s->scale);
    *out = b;
    return cr;
}

/* show what was drawn; the rectangle (bar units, w 0: all) is what changed */
static void surfEnd(Surf *s, Buf *b, cairo_t *cr, int x, int y, int w, int h)
{
    cairo_destroy(cr);
    cairo_surface_flush(b->img);
    wl_surface_set_buffer_scale(s->surface, s->scale);
    wl_surface_attach(s->surface, b->wb, 0, 0);
    if (w > 0 && h > 0)
	wl_surface_damage_buffer(s->surface, x * s->scale, y * s->scale,
				 w * s->scale, h * s->scale);
    else
	wl_surface_damage_buffer(s->surface, 0, 0, INT32_MAX, INT32_MAX);
    b->busy = 1;
    wl_surface_commit(s->surface);
}

static void surfDestroy(Surf *s)
{
    int i;

    if (s->layer) zwlr_layer_surface_v1_destroy(s->layer);
    if (s->surface) wl_surface_destroy(s->surface);
    for (i = 0; i < NBUF; ++i) bufFree(&s->buf[i]);
    memset(s, 0, sizeof *s);
}

static void layerConfigure(void *data, struct zwlr_layer_surface_v1 *l, uint32_t serial,
			   uint32_t w, uint32_t h)
{
    Surf *s = data;

    zwlr_layer_surface_v1_ack_configure(l, serial);
    s->w = (int)w;
    s->h = (int)h;
    s->configured = 1;
    if (s == &barSurf) barConfigured();
    else if (s == &menuSurf) flushMenus();
    else if (s == &tipSurf) drawTip();
}

static void layerClosed(void *data, struct zwlr_layer_surface_v1 *l)
{
    Surf *s = data;

    (void)l;
    if (s == &barSurf) outputGone();
    else if (s == &menuSurf) closeMenus(0);
    else surfDestroy(s);
}
static const struct zwlr_layer_surface_v1_listener layerListener = { layerConfigure, layerClosed };

/* a layer surface on the bar's output. w, h 0: as wide or high as the
   anchors stretch it. zone -1: over the whole output, bars included.
   Nothing is shown until the caller commits it. */
static void surfCreate(Surf *s, uint32_t layer, uint32_t anchor, int w, int h,
		       int zone, uint32_t keys, int noInput, const char *name)
{
    s->surface = wl_compositor_create_surface(compositor);
    if (noInput) {		/* the pointer goes through to what is below */
	struct wl_region *r = wl_compositor_create_region(compositor);
	wl_surface_set_input_region(s->surface, r);
	wl_region_destroy(r);
    }
    s->layer = zwlr_layer_shell_v1_get_layer_surface(layerShell, s->surface, output,
						       layer, name);
    zwlr_layer_surface_v1_set_size(s->layer, (uint32_t)w, (uint32_t)h);
    zwlr_layer_surface_v1_set_anchor(s->layer, anchor);
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer, zone);
    zwlr_layer_surface_v1_set_keyboard_interactivity(s->layer, keys);
    zwlr_layer_surface_v1_add_listener(s->layer, &layerListener, s);
    s->configured = 0;
    /* the caller sets anything else (margins) and commits */
}


/* ------------------------------------------------------------------ */
/* the bar                                                            */

static cairo_surface_t *barGloss, *taskGloss;
static cairo_t *barDraw;		/* while drawBar() draws */

/* the bar's output, in bar units: menus and tips open inside it. The bar
   sits at its top left; barW comes from the compositor */
static int barW, barX, barY, monW, monH;

static void outputSize(void)
{
    int s = outScale > 0 ? outScale : 1;
    monW = outW > 0 ? outW / s : barW;
    monH = outH > 0 ? outH / s : 768;
    if (barW > 0 && outW > 0) {	/* the real scale may be a fraction, 1.5 */
	monW = barW;
	monH = (int)((long)outH * barW / outW);
    }
}

static int nDesktops = 1, curDesktop;

/* running applications: wlr-foreign-toplevel handles, in the order they came */
typedef struct {
    struct zwlr_foreign_toplevel_handle_v1 *w;
    char title[256];
    int on;			/* how many outputs show it; 0: on another desktop */
    int iconic;			/* hidden (wm2tj's hide, the bar's minimize) */
    /* what the compositor has sent since its last "done" */
    char newTitle[256];
    int newIconic, newActive, seen;
} Task;
#define MAXTASKS 64
static Task tasks[MAXTASKS];
static int nTasks;
static struct zwlr_foreign_toplevel_handle_v1 *activeWin;

enum { H_NONE, H_MENU, H_DESKTOP, H_CPU, H_MEM, H_NET, H_BT, H_BAT, H_CLOCK, H_TASK,
       H_IME, H_VOL, H_TRAY };
typedef struct { int x0, x1, kind, arg; } Hit;
static Hit hits[160];
static int nHits;
static int hoverKind = H_NONE, hoverArg = -1;
static int menuOpen;		/* the bar's ■ is pressed in */

static void addHit(int x0, int x1, int kind, int arg)
{
    if (nHits < (int)(sizeof hits / sizeof hits[0])) {
	hits[nHits].x0 = x0; hits[nHits].x1 = x1;
	hits[nHits].kind = kind; hits[nHits].arg = arg;
	++nHits;
    }
}

static Hit *hitAt(int x)
{
    int i;
    for (i = 0; i < nHits; ++i)
	if (x >= hits[i].x0 && x < hits[i].x1) return &hits[i];
    return 0;
}

/* tray_hide or the shown input method changed; drawBar() looks at it anyway */
static void trayRefilter(void) { drawBar(); }

/* tray_hide names the Id a program gives its icon. That of the input method
   the bar already shows is hidden too, so there is one indicator, not two. */
static int trayHidden(int i)
{
    char list[sizeof cfg.trayHide + 32], *tok, *save;

    if (!trayShown(i)) return 1;
    snprintf(list, sizeof list, "%s %s", cfg.trayHide,
	     imKind == IM_IBUS ? "ibus-ui-gtk ibus" : imKind == IM_FCITX5 ? "fcitx" : "");
    for (tok = strtok_r(list, " \t,", &save); tok; tok = strtok_r(0, " \t,", &save))
	if (!strcasecmp(tok, trayId(i))) return 1;
    return 0;
}

/*
 * The tab at the left end, a wm2tj window tab laid on its side:
 *
 *   +-------------------------------------------+
 *   | +--+                                     /
 *   | |■ |  label                             /     (the rest is black)
 *   | +--+                                   /
 *   +--------------------------------------+
 *
 * Measured off the real tab (tab_width 26): 1px border, a 2px strip,
 * the button notch (its edge, a 1px see-through gap, the button with
 * its own 1px border), and a 45 degree cut at the far end. The tab is
 * tab_length long before the cut, as in wm2tj.
 */
static int tabLen(void)   { return cfg.tabLength + barH; }
static int taskH(void)    { return barH - 6; }
static int notchLo(void)  { return 3; }
static int notchHi(void)  { return barH - 4; }

/* Marble (tab_texture marble), as Border.C in wm2tj: white stone with
   grey veins from value noise */
static double marbleHash(int ix, int iy, int seed)
{
    unsigned int n = (unsigned int)ix * 374761393u + (unsigned int)iy * 668265263u +
	(unsigned int)seed * 1442695041u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return ((n ^ (n >> 16)) & 0xffff) / 65535.0;
}

static double marbleNoise(double x, double y, int seed)
{
    int ix = (int)floor(x), iy = (int)floor(y);
    double fx = x - ix, fy = y - iy;
    double sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
    double a = marbleHash(ix, iy, seed), b = marbleHash(ix + 1, iy, seed);
    double c = marbleHash(ix, iy + 1, seed), d = marbleHash(ix + 1, iy + 1, seed);
    double top = a + (b - a) * sx, bottom = c + (d - c) * sx;
    return top + (bottom - top) * sy;
}

static double marbleFbm(double x, double y, int seed)
{
    double s = 0, a = 0.5, f = 1;
    int i;
    for (i = 0; i < 5; ++i) {
	s += a * marbleNoise(x * f, y * f, seed + i);
	f *= 2;
	a *= 0.5;
    }
    return s;
}

static void marbleColour(double *c, const double *stone, const double *vein,
			 double x, double y)
{
    double u = x / 22, v = y / 22;
    double w = sin(u * 0.6 + v + 1.6 * marbleFbm(u, v, 7) * 2 * M_PI);
    double k = pow(1 - fabs(w), 9);
    double w2 = sin((u * 0.3 - v * 0.7) * 0.6 + 1.6 * marbleFbm(u + 3, v + 5, 11) * 2 * M_PI);
    double k2 = 0.5 * pow(1 - fabs(w2), 14.4);
    double cloud = (marbleFbm(u * 0.5, v * 0.5, 23) - 0.5) * 0.10;
    double m = k > k2 ? k : k2;
    int i;
    if (m > 1) m = 1;
    for (i = 0; i < 3; ++i) {
	double s = stone[i] * (1 + cloud);
	if (s > 1) s = 1;
	c[i] = s * (1 - m) + vein[i] * m;
    }
}

/* Heat-tinted titanium (tab_texture titanium), as Border.C: s across
   the tab (0 the deep side), t along it */
static const double titaniumBlue[][3] = {
    { 0x2f / 255.0, 0x4f / 255.0, 0xae / 255.0 },
    { 0x5a / 255.0, 0x3c / 255.0, 0x9a / 255.0 },
    { 0x8a / 255.0, 0x3a / 255.0, 0x8a / 255.0 },
    { 0x3a / 255.0, 0x5a / 255.0, 0xb8 / 255.0 },
    { 0x2c / 255.0, 0x7a / 255.0, 0xc0 / 255.0 },
};
static const double titaniumGold[][3] = {	/* titanium_gold */
    { 0xdc / 255.0, 0xb2 / 255.0, 0x4c / 255.0 },
    { 0x8a / 255.0, 0x4a / 255.0, 0x8e / 255.0 },
    { 0x2f / 255.0, 0x5b / 255.0, 0xb8 / 255.0 },
};

static void titaniumColour(double *c, double s, double t, const double (*stops)[3], int n)
{
    int i, k;
    double f, g;
    if (t < 0) t = 0; else if (t > 1) t = 1;
    i = (int)(t * n);
    if (i >= n) i = n - 1;
    f = t * n - i;
    f = f * f * (3 - 2 * f);
    for (k = 0; k < 3; ++k) c[k] = stops[i][k] + (stops[i + 1][k] - stops[i][k]) * f;
    mix(c, 0, 0, 0, 0.45 * pow(1 - s, 1.6));
    g = (s - 0.70) / 0.11;
    mix(c, 1, 1, 1, 0.55 * exp(-g * g));
    mix(c, 1, 1, 1, 0.20 * s * s);
}

/* Glitter (tab_texture glitter), as Border.C: grey flakes in the tint */
#define GLITTER_SIZE 4.2
static void glitterColour(double *c, const double *tint, double x, double y)
{
    double u = x / GLITTER_SIZE, v = y / GLITTER_SIZE, best = 9, g;
    int ix = (int)floor(u), iy = (int)floor(v), bx = ix, by = iy, dx, dy, k;
    for (dy = -1; dy <= 1; ++dy)
	for (dx = -1; dx <= 1; ++dx) {
	    int cx = ix + dx, cy = iy + dy;
	    double px = cx + marbleHash(cx, cy, 1) - u, py = cy + marbleHash(cx, cy, 2) - v;
	    double d = px * px + py * py;
	    if (d < best) { best = d; bx = cx; by = cy; }
	}
    g = 0.55 + 0.40 * marbleHash(bx, by, 3);
    if (marbleHash(bx, by, 4) > 0.88) g = 1;
    for (k = 0; k < 3; ++k) c[k] = g * tint[k];
}

/* tab_texture on a flat tab: 0 none, 1 marble, 2 titanium, 3 glitter,
   4 titanium_gold */
static int textureKind(void)
{
    if (glossOn) return 0;
    if (!strcasecmp(cfg.texture, "marble")) return 1;
    if (!strcasecmp(cfg.texture, "titanium")) return 2;
    if (!strcasecmp(cfg.texture, "glitter")) return 3;
    if (!strcasecmp(cfg.texture, "titanium_gold")) return 4;
    return 0;
}

/* the inside of the ■ button (drawBar): a patterned tab shows through it */
static int bIn(int v) { return v >= notchLo() + 3 && v <= notchHi() - 3; }

static void renderTab(cairo_surface_t *p)
{
    int L = cfg.tabLength, TL = tabLen(), x, y, stride;
    int lo = notchLo() + 1, hi = notchHi() - 1;	/* the see-through gap round the button */
    double border[3] = { 0, 0, 0 }, back[3] = { 0, 0, 0 }, flat[3] = { 0.8, 0.8, 0.8 }, c[3];
    int texture = textureKind(), marble = texture == 1;
    double stone[3] = { 1, 1, 1 }, vein[3] = { 0x25 / 255.0, 0x27 / 255.0, 0x2b / 255.0 };
    uint32_t *px;

    if (texture) {
	parseColour(cfg.background, stone);
	parseColour(cfg.textureColour, vein);
    }
    parseColour(cfg.borders, border);
    parseColour(cfg.barBackground, back);
    parseColour(cfg.background, flat);

    if (TL > cairo_image_surface_get_width(p)) TL = cairo_image_surface_get_width(p);
    cairo_surface_flush(p);
    px = (uint32_t *)cairo_image_surface_get_data(p);
    stride = cairo_image_surface_get_stride(p) / 4;
    for (y = 0; y < barH; ++y) {
	for (x = 0; x < TL; ++x) {
	    int end = L + barH - 1 - y;	/* the cut: one pixel shorter per row */
	    int nx = x >= notchLo() && x <= notchHi(),
		ny = y >= notchLo() && y <= notchHi();
	    if (x >= lo && x <= hi && y >= lo && y <= hi &&
		(x == lo || x == hi || y == lo || y == hi)) {
		px[y * stride + x] = 0;		/* the gap: shaped away under X11 */
		continue;
	    }
	    if (x >= end) {
		memcpy(c, back, sizeof c);
	    } else if (x == 0 || y == 0 || y == barH - 1 || x == end - 1 ||
		       (nx && ny && (x == notchLo() || x == notchHi() ||
				     y == notchLo() || y == notchHi()))) {
		memcpy(c, border, sizeof c);
	    } else if (nx && ny && !(texture && bIn(x) && bIn(y))) {
		memcpy(c, back, sizeof c);
	    } else if (glossOn) {
		glossColour(c, glossBase, (double)y / (barH - 1), (double)x / (TL - 1));
	    } else if (marble) {	/* turned clockwise, as the gloss */
		marbleColour(c, stone, vein, y, x);
	    } else if (texture == 2 || texture == 4) {
		titaniumColour(c, (double)y / (barH - 1), (double)x / (TL - 1),
			       texture == 2 ? titaniumBlue : titaniumGold, texture == 2 ? 4 : 2);
	    } else if (texture == 3) {
		glitterColour(c, stone, y, x);
	    } else {
		memcpy(c, flat, sizeof c);
	    }
	    px[y * stride + x] = packPixel(c);
	}
    }
    cairo_surface_mark_dirty(p);
}

/* x on the bar to x on the output (where menus and tips go) */
static int rootX(int x)
{
    return barX + x;
}

/* the status icons: drawn with rectangles, centred on the bar */
static int iconMid(void) { return barH / 2; }

static int batLow(void)
{
    return batPresent && !batCharging && !batFull && batCap <= 15;
}

/* a small graph frame with a dark inside */
static void drawWell(int x, int y, int w, int h)
{
    fillRect(barDraw, &cWell, x, y, w, h);
    drawBox(barDraw, &cWellLine, x, y, w, h);
}

/* a vertical gauge filled from the bottom; red when nearly full */
#define VBAR_W 8
static void drawVBar(int x, int pct)
{
    int gh = barH - 8, gy = 4, h;

    if (pct < 0) pct = 0; else if (pct > 100) pct = 100;
    drawWell(x, gy, VBAR_W, gh);
    h = (pct * (gh - 2) + 50) / 100;
    if (pct > 0 && h < 1) h = 1;
    fillRect(barDraw, pct >= 90 ? &cHot : &cMeter, x + 1, gy + gh - 1 - h,
		VBAR_W - 2, h);
}

/* CPU: a chip and its gauge */
static void drawCpu(int x)
{
    int m = iconMid(), i;

    drawBox(barDraw, &cText, x + 2, m - 4, 9, 9);
    fillRect(barDraw, &cText, x + 5, m - 1, 3, 3);
    for (i = 0; i < 3; ++i) {
	fillRect(barDraw, &cText, x + 4 + i * 2, m - 6, 1, 2);
	fillRect(barDraw, &cText, x + 4 + i * 2, m + 5, 1, 2);
	fillRect(barDraw, &cText, x, m - 2 + i * 2, 2, 1);
	fillRect(barDraw, &cText, x + 11, m - 2 + i * 2, 2, 1);
    }
    drawVBar(x + 13 + 3, cpuPct);
}

/* memory: a module and its gauge */
static void drawMem(int x)
{
    int m = iconMid(), i;

    drawBox(barDraw, &cText, x, m - 4, 16, 7);
    for (i = 0; i < 3; ++i) fillRect(barDraw, &cText, x + 2 + i * 4, m - 2, 3, 3);
    for (i = 0; i < 7; ++i) fillRect(barDraw, &cText, x + 1 + i * 2, m + 3, 1, 2);
    drawVBar(x + 16 + 3, (int)((memTotalKb - memAvailKb) * 100 / memTotalKb));
}

#define NET_GAP	6	/* between the wired and the Wi-Fi icon */

static int netWidth(void)
{
    return lanIf[0] && wifiIf[0] ? 16 + NET_GAP + 16 : 16;
}

/* wired: a little network; Wi-Fi: four rising bars lit by signal. Side by
   side when both are up */
static void drawNet(int x)
{
    int m = iconMid(), i;

    if (lanIf[0]) {
	drawBox(barDraw, &cText, x + 5, m - 7, 6, 5);
	fillRect(barDraw, &cText, x + 7, m - 2, 1, 3);
	fillRect(barDraw, &cText, x + 2, m + 1, 12, 1);
	fillRect(barDraw, &cText, x + 2, m + 1, 1, 2);
	fillRect(barDraw, &cText, x + 13, m + 1, 1, 2);
	drawBox(barDraw, &cText, x, m + 3, 5, 5);
	drawBox(barDraw, &cText, x + 11, m + 3, 5, 5);
	if (!wifiIf[0]) return;
	x += 16 + NET_GAP;
    }
    for (i = 0; i < 4; ++i) {
	int h = 4 + i * 3;
	int lit = wifiIf[0] && (netQ < 0 ? 1 : netQ > i * 25);
	fillRect(barDraw, lit ? &cText : &cOff, x + i * 4, m + 7 - h, 3, h);
    }
    if (!wifiIf[0]) {	/* a small cross: no network */
	for (i = 0; i < 5; ++i) {
	    fillRect(barDraw, &cHot, x + 11 + i, m - 7 + i, 1, 1);
	    fillRect(barDraw, &cHot, x + 15 - i, m - 7 + i, 1, 1);
	}
    }
}

/* a path through n points, as XDrawLines / XFillPolygon took them */
static void polyPath(cairo_t *d, const double (*p)[2], int n, int close)
{
    int i;

    cairo_move_to(d, p[0][0], p[0][1]);
    for (i = 1; i < n; ++i) cairo_line_to(d, p[i][0], p[i][1]);
    if (close) cairo_close_path(d);
}

/* the Bluetooth rune: grey when off, blue while something is connected */
static void drawBt(int x)
{
    int m = iconMid();
    double cx = x + 5;
    const double p[6][2] = {
	{ cx - 4, m - 4 }, { cx + 4, m + 3 }, { cx, m + 7 },
	{ cx, m - 7 }, { cx + 4, m - 3 }, { cx - 4, m + 4 },
    };
    const Colour *c = btState <= 0 ? &cOff : btConns ? &cMeter : &cText;

    cairo_save(barDraw);
    cairo_set_source_rgba(barDraw, c->r, c->g, c->b, c->a);
    cairo_set_line_width(barDraw, 2);
    cairo_set_line_join(barDraw, CAIRO_LINE_JOIN_MITER);
    polyPath(barDraw, p, 6, 0);
    cairo_stroke(barDraw);
    cairo_restore(barDraw);
}

/* battery: an outline filled to the level, a bolt when charging */
static int drawBattery(int x, int draw)
{
    int m = iconMid(), w = 22, h = 12, fill;

    if (!draw) return w + 2;
    drawBox(barDraw, &cText, x, m - h / 2, w, h);
    fillRect(barDraw, &cText, x + w, m - 3, 2, 6);
    fill = (batCap * (w - 4) + 50) / 100;
    if (fill > w - 4) fill = w - 4;
    fillRect(barDraw, batLow() ? &cHot : &cBatFill, x + 2, m - h / 2 + 2, fill, h - 4);
    if (batCharging) {
	double cx = x + w / 2, top = m - h / 2 - 1;
	const double bolt[6][2] = {
	    { cx + 1, top }, { cx - 4, m + 1 }, { cx, m + 1 },
	    { cx - 1, top + h + 2 }, { cx + 4, m - 1 }, { cx, m - 1 },
	};
	cairo_save(barDraw);
	polyPath(barDraw, bolt, 6, 1);
	cairo_set_source_rgba(barDraw, cBarBg.r, cBarBg.g, cBarBg.b, 1);
	cairo_set_line_width(barDraw, 2);
	cairo_set_line_join(barDraw, CAIRO_LINE_JOIN_ROUND);
	cairo_stroke_preserve(barDraw);
	cairo_set_source_rgba(barDraw, cWarn.r, cWarn.g, cWarn.b, 1);
	cairo_fill(barDraw);
	cairo_restore(barDraw);
    }
    return w + 2;
}

/* the speaker: up to three waves for the level, a red cross when muted */
#define VOL_W 18
static void drawVol(int x)
{
    int m = iconMid(), i, waves = volPct <= 0 ? 0 : volPct < 34 ? 1 : volPct < 67 ? 2 : 3;
    const double cone[4][2] = {
	{ x + 3, m - 2 }, { x + 8, m - 7 }, { x + 8, m + 8 }, { x + 3, m + 3 },
    };
    Colour *c = volMuted ? &cDim : &cText;

    fillRect(barDraw, c, x, m - 2, 3, 5);
    cairo_save(barDraw);
    cairo_set_source_rgba(barDraw, c->r, c->g, c->b, c->a);
    polyPath(barDraw, cone, 4, 1);
    cairo_fill(barDraw);
    cairo_restore(barDraw);
    if (volMuted) {
	for (i = 0; i < 6; ++i) {
	    fillRect(barDraw, &cHot, x + 11 + i, m - 3 + i, 2, 1);
	    fillRect(barDraw, &cHot, x + 16 - i, m - 3 + i, 2, 1);
	}
	return;
    }
    cairo_save(barDraw);
    cairo_set_line_width(barDraw, 2);
    for (i = 0; i < 3; ++i) {
	int r = 3 + i * 3;
	const Colour *w = i < waves ? &cText : &cOff;
	cairo_set_source_rgba(barDraw, w->r, w->g, w->b, w->a);
	cairo_new_path(barDraw);
	cairo_arc(barDraw, x + 8, m, r, -50 * M_PI / 180, 50 * M_PI / 180);
	cairo_stroke(barDraw);
    }
    cairo_restore(barDraw);
}

/* the input method: its label in a box, lit while it is on */
static int imeWidth(void)
{
    int w = textWidth(barFont, imLabel) + 10;
    return w < barH - 8 ? barH - 8 : w;
}

static void drawIme(int x)
{
    int w = imeWidth(), h = barH - 8, tw = textWidth(barFont, imLabel);

    if (imActive) fillRect(barDraw, &cButtonOn, x, 4, w, h);
    else drawBox(barDraw, &cDeskLine, x, 4, w, h);
    drawLabel(barDraw, barFont, imActive ? &cFg : &cText, x + (w - tw) / 2,
	      baseline(barFont, barH), imLabel, imActive && glossOn);
}

/* the numbers behind an icon, shown while the pointer is over it: a layer
   surface of its own under the bar, which the pointer goes through */
static int nMenus;
static char tipCur[300];
static int tipW, tipH;

static void hideTip(void)
{
    if (tipSurf.surface) surfDestroy(&tipSurf);
    tipCur[0] = '\0';
}

static void drawTip(void)
{
    Buf *b;
    cairo_t *cr = surfBegin(&tipSurf, &b);

    if (!cr) return;
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    fillRect(cr, &cMenuBg, 0, 0, tipW, tipH);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    drawBox(cr, &cMenuBorder, 0, 0, tipW, tipH);
    drawLabel(cr, menuFont, &cMenuFg, 8, baseline(menuFont, tipH), tipCur, 0);
    surfEnd(&tipSurf, b, cr, 0, 0, 0, 0);
}

/* a tip shown for a moment without the pointer: after a volume key */
static int flashKind = H_NONE, flashArg;
static time_t flashUntil;

static void flashTip(int kind, int arg)
{
    flashKind = kind;
    flashArg = arg;
    flashUntil = time(0) + 2;
}

static int tipText(int kind, int arg, char *buf, size_t n)
{
    time_t now = time(0);

    switch (kind) {
    case H_CPU:
	if (cpuPct < 0) return 0;
	snprintf(buf, n, "CPU %d%%", cpuPct);
	return 1;
    case H_MEM:
	snprintf(buf, n, _("Memory %.1f / %.1f GB (%ld%%)"),
		 (memTotalKb - memAvailKb) / 1048576.0, memTotalKb / 1048576.0,
		 (memTotalKb - memAvailKb) * 100 / memTotalKb);
	return 1;
    case H_NET: {
	char lan[80] = "", wifi[80] = "";

	if (lanIf[0]) snprintf(lan, sizeof lan, _("Wired (%s)"), lanIf);
	if (wifiIf[0] && netQ >= 0)
	    snprintf(wifi, sizeof wifi, "Wi-Fi %d%% (%s)", netQ, wifiIf);
	else if (wifiIf[0]) snprintf(wifi, sizeof wifi, "Wi-Fi (%s)", wifiIf);
	if (!lan[0] && !wifi[0]) snprintf(buf, n, "%s", _("Not connected"));
	else snprintf(buf, n, "%s%s%s", lan, lan[0] && wifi[0] ? " / " : "", wifi);
	return 1;
    }
    case H_BT:
	if (btState <= 0) snprintf(buf, n, "%s", _("Bluetooth off"));
	else if (!btConns) snprintf(buf, n, "%s", _("Bluetooth on"));
	else snprintf(buf, n, ngettext("Bluetooth: %d device connected",
				       "Bluetooth: %d devices connected", btConns), btConns);
	return 1;
    case H_BAT:
	snprintf(buf, n, _("Battery %d%% %s"), batCap,
		 batCharging ? _("charging") : batFull ? _("plugged in") : _("on battery"));
	return 1;
    case H_CLOCK:
	/* TRANSLATORS: strftime(3) format of the date shown over the clock */
	/* xgettext:no-c-format */
	strftime(buf, n, _("%a %d %b %Y %H:%M"), localtime(&now));
	return 1;
    case H_TASK:
	if (arg < 0 || arg >= nTasks || !tasks[arg].title[0]) return 0;
	snprintf(buf, n, "%s", tasks[arg].title);
	return 1;
    case H_VOL:
	if (arg == 1) snprintf(buf, n, "%s", micMuted ? _("Microphone muted") : _("Microphone on"));
	else if (volPct < 0) return 0;
	else snprintf(buf, n, volMuted ? _("Volume %d%% (muted)") : _("Volume %d%%"), volPct);
	return 1;
    case H_TRAY:
	if (arg < 0 || arg >= trayCount() || !*trayTip(arg)) return 0;
	snprintf(buf, n, "%s", trayTip(arg));
	return 1;
    case H_IME:
	if (!imName[0]) return 0;
	snprintf(buf, n, imActive ? _("Input method: %s") : _("Keyboard: %s"), imTitle);
	return 1;
    }
    return 0;
}

static void showTip(void)
{
    char text[300];
    int i, x = 0, x1 = 0, flash = flashKind != H_NONE;
    int kind = flash ? flashKind : hoverKind, arg = flash ? flashArg : hoverArg;

    if (nMenus || !tipText(kind, arg, text, sizeof text)) { hideTip(); return; }
    if (tipSurf.surface && !strcmp(text, tipCur)) return;
    hideTip();
    snprintf(tipCur, sizeof tipCur, "%s", text);
    for (i = 0; i < nHits; ++i)
	if (hits[i].kind == kind && (flash || hits[i].arg == arg)) {
	    x = hits[i].x0; x1 = hits[i].x1;
	}
    tipW = textWidth(menuFont, text) + 16;
    tipH = menuFont->ascent + menuFont->descent + 8;
    x = rootX((x + x1) / 2) - tipW / 2;
    if (x + tipW > barX + monW - 2) x = barX + monW - 2 - tipW;
    if (x < barX + 2) x = barX + 2;

    surfCreate(&tipSurf, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
	       ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
	       tipW, tipH, -1, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE, 1,
	       EXENAME "-tip");
    zwlr_layer_surface_v1_set_margin(tipSurf.layer, barY + barH + 2, 0, 0, x);
    wl_surface_commit(tipSurf.surface);
}

static int taskVisible(const Task *t)
{
    return t->seen && (t->on > 0 || nDesktops <= 1);
}

/*
 * The running applications of this desktop, between the tab and the
 * desktops: the active one lit like a wm2tj tab, hidden ones dimmed.
 */
static void drawTasks(int x0, int x1)
{
    int i, n = 0, w, x = x0, y = 3, h = taskH(), by;

    for (i = 0; i < nTasks; ++i) n += taskVisible(&tasks[i]);
    if (!n || x1 - x0 < 30) return;
    w = (x1 - x0 - (n - 1) * 4) / n;
    if (w > 200) w = 200;
    if (w < 30) w = 30;
    by = y + baseline(barFont, h);

    for (i = 0; i < nTasks; ++i) {
	Task *t = &tasks[i];
	char s[256];
	int on = t->w == activeWin && !t->iconic;

	if (!taskVisible(t)) continue;
	if (x + w > x1) break;
	if (on) {
	    copyArea(taskGloss, barDraw, 0, 0, w, h, x, y);
	    if (glossOn && !strcmp(cfg.taskStyle, "flat"))
		drawBox(barDraw, &cMeter, x, y, w, h);	/* a thin line of the theme colour */
	} else if (!t->iconic) {
	    fillRect(barDraw, hoverKind == H_TASK && hoverArg == i ? &cTaskHover : &cTask,
			x, y, w, h);
	    drawBox(barDraw, &cWellLine, x, y, w, h);
	} else {
	    if (hoverKind == H_TASK && hoverArg == i) fillRect(barDraw, &cTask, x, y, w, h);
	    drawBox(barDraw, &cOff, x, y, w, h);
	}
	snprintf(s, sizeof s, "%s", t->title[0] ? t->title : _("(untitled)"));
	fitText(barFont, s, sizeof s, w - 12);
	drawLabel(barDraw, barFont, on ? &cFg : t->iconic ? &cDim : &cText,
		  x + 6, by, s, on && glossOn);
	addHit(x, x + w, H_TASK, i);
	x += w + 4;
    }
}


static void drawBar(void)
{
    int by, i, right;
    int b0 = notchLo() + 2, bs = notchHi() - notchLo() - 3;
    char clock[64];
    int gap = 14;
    time_t now = time(0);
    Buf *buf;

    /* the window list may come in before the fonts are open */
    if (!barFont || !barGloss || !(barDraw = surfBegin(&barSurf, &buf))) return;
    by = baseline(barFont, barH);
    nHits = 0;
    copyArea(barGloss, barDraw, 0, 0, barW, barH, 0, 0);

    /* the button: wm2tj's tab button, the ■ menu */
    fillRect(barDraw, &cBorder, b0, b0, bs, bs);
    if (menuOpen || !textureKind())
	fillRect(barDraw, menuOpen ? &cButtonOn : &cButton,
		 b0 + 1, b0 + 1, bs - 2, bs - 2);
    else			/* the pattern of the tab, from renderTab */
	copyArea(barGloss, barDraw, b0 + 1, b0 + 1, bs - 2, bs - 2, b0 + 1, b0 + 1);
    addHit(0, notchHi() + 3, H_MENU, 0);

    /* the label, as on a wm2tj tab */
    if (cfg.tabLabel[0]) {
	char t[128];
	int x = notchHi() + 8;
	snprintf(t, sizeof t, "%s", cfg.tabLabel);
	fitText(barFont, t, sizeof t, cfg.tabLength - x - 4);
	drawLabel(barDraw, barFont, &cFg, x, by, t, glossOn || textureKind() == 2 || textureKind() == 4);
    }

    /* right side, built right to left: clock, status icons, desktops */
    strftime(clock, sizeof clock, cfg.clockFormat, localtime(&now));
    right = barW - 10 - textWidth(barFont, clock);
    drawLabel(barDraw, barFont, &cText, right, by, clock, 0);
    addHit(right - 4, barW, H_CLOCK, 0);

    if (batPresent) {
	char pct[16];
	int w;
	snprintf(pct, sizeof pct, "%d%%", batCap);
	right -= gap + textWidth(barFont, pct);
	drawLabel(barDraw, barFont, batLow() ? &cWarn : &cText, right, by, pct, 0);
	w = drawBattery(right - 4, 0);		/* measure */
	right -= 4 + w;
	drawBattery(right, 1);
	addHit(right - 4, right + w + 4 + textWidth(barFont, pct) + 4, H_BAT, 0);
    }
    if (volPct >= 0) {
	right -= gap + VOL_W;
	drawVol(right);
	addHit(right - 4, right + VOL_W + 4, H_VOL, 0);
    }
    if (btState >= 0) {
	right -= gap + 10;
	drawBt(right);
	addHit(right - 4, right + 14, H_BT, 0);
    }
    if (imName[0]) {
	int w = imeWidth();
	right -= gap + w;
	drawIme(right);
	addHit(right - 4, right + w + 4, H_IME, 0);
    }
    right -= gap + netWidth();
    drawNet(right);
    addHit(right - 4, right + netWidth() + 4, H_NET, 0);
    if (memTotalKb > 0) {
	right -= gap + 16 + 3 + VBAR_W;
	drawMem(right);
	addHit(right - 4, right + 16 + 3 + VBAR_W + 4, H_MEM, 0);
    }
    right -= gap + 13 + 3 + VBAR_W;
    drawCpu(right);
    addHit(right - 4, right + 13 + 3 + VBAR_W + 4, H_CPU, 0);

    /* the tray's icons, as in the X11 bar */
    if (trayCount()) {
	int s = barH - 10;
	s = s > 24 ? 24 : s < 16 ? 16 : s;
	right -= gap - 6;
	for (i = trayCount() - 1; i >= 0; --i) {
	    cairo_surface_t *img;
	    if (trayHidden(i)) continue;
	    if (right - s - 6 < tabLen() + 60) break;
	    right -= s + 6;
	    img = trayImage(i, s * barSurf.scale, (double[]){ cText.r, cText.g, cText.b });
	    cairo_save(barDraw);
	    cairo_translate(barDraw, right, (barH - s) / 2);
	    cairo_scale(barDraw, 1.0 / barSurf.scale, 1.0 / barSurf.scale);
	    cairo_set_source_surface(barDraw, img, 0, 0);
	    cairo_paint_with_alpha(barDraw, hoverKind == H_TRAY && hoverArg == i ? 1 : 0.9);
	    cairo_restore(barDraw);
	    addHit(right - 3, right + s + 3, H_TRAY, i);
	}
    }

    /* virtual desktops, numbered boxes; the current one is lit.  None with
       a single desktop: there is nothing to switch to */
    if (nDesktops > 1) right -= gap + 4;
    for (i = nDesktops > 1 ? nDesktops - 1 : -1; i >= 0; --i) {
	char num[16];
	int tw, w, h = barH - 8, x;
	snprintf(num, sizeof num, "%d", i + 1);
	tw = textWidth(barFont, num);
	w = tw + 10 > h ? tw + 10 : h;
	x = right - w;
	if (x < tabLen() + 4) break;
	if (i == curDesktop) {
	    fillRect(barDraw, &cButtonOn, x, 4, w, h);
	    drawLabel(barDraw, barFont, &cFg, x + (w - tw) / 2, by, num, glossOn);
	} else {
	    if (hoverKind == H_DESKTOP && hoverArg == i)
		fillRect(barDraw, &cHover, x, 4, w, h);
	    drawBox(barDraw, &cDeskLine, x, 4, w, h);
	    drawLabel(barDraw, barFont, &cDim, x + (w - tw) / 2, by, num, 0);
	}
	addHit(x - 2, x + w + 2, H_DESKTOP, i);
	right = x - 4;
    }

    drawTasks(tabLen() + 6, right - gap);

    surfEnd(&barSurf, buf, barDraw, 0, 0, 0, 0);
    barDraw = 0;
    if (flashKind != H_NONE || hoverKind >= H_CPU) showTip(); else hideTip();
}

static void makeBarBuffers(void)
{
    cairo_t *cr;

    if (barGloss) cairo_surface_destroy(barGloss);
    barGloss = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, barW, barH);
    cr = cairo_create(barGloss);
    fillRect(cr, &cBarBg, 0, 0, barW, barH);
    cairo_destroy(cr);
    renderTab(barGloss);
    if (!taskGloss) {
	taskGloss = renderGloss(200, taskH(), taskBase);
	if (glossOn && !strcmp(cfg.taskStyle, "flat")) {	/* one colour, no gloss */
	    Colour c = { taskBase[0], taskBase[1], taskBase[2], 1 };
	    cr = cairo_create(taskGloss);
	    fillRect(cr, &c, 0, 0, 200, taskH());
	    cairo_destroy(cr);
	}
    }
}

/* the compositor has given the bar its width (again) */
static void barConfigured(void)
{
    if (barSurf.w != barW || !barGloss) {
	barW = barSurf.w;
	outputSize();
	makeBarBuffers();
    }
    drawBar();
}

/* across the top of the output, on the top layer (over windows, under
   full-screen ones), reserving its height */
static void createBar(void)
{
    surfCreate(&barSurf, ZWLR_LAYER_SHELL_V1_LAYER_TOP,
	       ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
	       ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
	       0, barH, barH, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE, 0, EXENAME);
    wl_surface_commit(barSurf.surface);
}

/* ---- the running applications (wlr-foreign-toplevel-management) ---- */

static Task *taskOf(struct zwlr_foreign_toplevel_handle_v1 *w)
{
    int i;
    for (i = 0; i < nTasks; ++i) if (tasks[i].w == w) return &tasks[i];
    return 0;
}

static void tlTitle(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title)
{
    Task *t = taskOf(h);
    (void)data;
    if (t) snprintf(t->newTitle, sizeof t->newTitle, "%s", title ? title : "");
}

static void tlAppId(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *id)
{
    (void)data; (void)h; (void)id;
}

static void tlOutputEnter(void *data, struct zwlr_foreign_toplevel_handle_v1 *h,
			  struct wl_output *o)
{
    Task *t = taskOf(h);
    (void)data; (void)o;
    if (t) ++t->on;
}

static void tlOutputLeave(void *data, struct zwlr_foreign_toplevel_handle_v1 *h,
			  struct wl_output *o)
{
    Task *t = taskOf(h);
    (void)data; (void)o;
    if (t && t->on > 0) --t->on;
}

static void tlState(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *st)
{
    Task *t = taskOf(h);
    uint32_t *s;

    (void)data;
    if (!t) return;
    t->newIconic = t->newActive = 0;
    wl_array_for_each(s, st) {
	if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED) t->newIconic = 1;
	if (*s == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) t->newActive = 1;
    }
}

/* all that changed has arrived */
static void tlDone(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
    Task *t = taskOf(h);

    (void)data;
    if (!t) return;
    memcpy(t->title, t->newTitle, sizeof t->title);
    t->iconic = t->newIconic;
    t->seen = 1;
    if (t->newActive) activeWin = h;
    else if (activeWin == h) activeWin = 0;
    drawBar();
}

static void tlClosed(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
    Task *t = taskOf(h);

    (void)data;
    if (activeWin == h) activeWin = 0;
    if (t) {
	int i = (int)(t - tasks);
	memmove(&tasks[i], &tasks[i + 1], (size_t)(nTasks - i - 1) * sizeof *tasks);
	--nTasks;
	if (hoverKind == H_TASK) { hoverKind = H_NONE; hoverArg = -1; }
    }
    zwlr_foreign_toplevel_handle_v1_destroy(h);
    drawBar();
}

static void tlParent(void *data, struct zwlr_foreign_toplevel_handle_v1 *h,
		     struct zwlr_foreign_toplevel_handle_v1 *parent)
{
    (void)data; (void)h; (void)parent;
}

static const struct zwlr_foreign_toplevel_handle_v1_listener tlListener = {
    tlTitle, tlAppId, tlOutputEnter, tlOutputLeave, tlState, tlDone, tlClosed, tlParent,
};

static void tlmToplevel(void *data, struct zwlr_foreign_toplevel_manager_v1 *m,
			struct zwlr_foreign_toplevel_handle_v1 *h)
{
    (void)data; (void)m;
    if (nTasks >= MAXTASKS) {
	zwlr_foreign_toplevel_handle_v1_destroy(h);
	return;
    }
    memset(&tasks[nTasks], 0, sizeof *tasks);
    tasks[nTasks].w = h;
    ++nTasks;
    zwlr_foreign_toplevel_handle_v1_add_listener(h, &tlListener, 0);
}

static void tlmFinished(void *data, struct zwlr_foreign_toplevel_manager_v1 *m)
{
    (void)data;
    zwlr_foreign_toplevel_manager_v1_destroy(m);
    toplevelManager = 0;
}

static const struct zwlr_foreign_toplevel_manager_v1_listener tlmListener = {
    tlmToplevel, tlmFinished,
};

/* click on a task: bring it up, or hide it if it is already in front */
static void clickTask(int i)
{
    Task *t;

    if (i < 0 || i >= nTasks || !seat) return;
    t = &tasks[i];
    if (t->w == activeWin && !t->iconic) {
	zwlr_foreign_toplevel_handle_v1_set_minimized(t->w);
    } else {
	if (t->iconic) zwlr_foreign_toplevel_handle_v1_unset_minimized(t->w);
	zwlr_foreign_toplevel_handle_v1_activate(t->w, seat);
    }
}

/* ---- the virtual desktops (ext-workspace) ---- */

typedef struct { struct ext_workspace_handle_v1 *w; int active; } Desktop;
#define MAXDESKTOPS 32
static Desktop desktops[MAXDESKTOPS];
static int nWs;

static void wsState(void *data, struct ext_workspace_handle_v1 *w, uint32_t state)
{
    int i;
    (void)data;
    for (i = 0; i < nWs; ++i)
	if (desktops[i].w == w)
	    desktops[i].active = (state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE) != 0;
}

static void wsRemoved(void *data, struct ext_workspace_handle_v1 *w)
{
    int i;
    (void)data;
    for (i = 0; i < nWs; ++i)
	if (desktops[i].w == w) {
	    memmove(&desktops[i], &desktops[i + 1], (size_t)(nWs - i - 1) * sizeof *desktops);
	    --nWs;
	    break;
	}
    ext_workspace_handle_v1_destroy(w);
}

static void wsText(void *data, struct ext_workspace_handle_v1 *w, const char *s)
{
    (void)data; (void)w; (void)s;	/* they are numbered in the order they come */
}
static void wsCoordinates(void *data, struct ext_workspace_handle_v1 *w, struct wl_array *c)
{
    (void)data; (void)w; (void)c;
}
static void wsCapabilities(void *data, struct ext_workspace_handle_v1 *w, uint32_t c)
{
    (void)data; (void)w; (void)c;
}
static const struct ext_workspace_handle_v1_listener wsListener = {
    .id = wsText, .name = wsText, .coordinates = wsCoordinates, .state = wsState,
    .capabilities = wsCapabilities, .removed = wsRemoved,
};

static void wgCapabilities(void *data, struct ext_workspace_group_handle_v1 *g, uint32_t c)
{
    (void)data; (void)g; (void)c;
}
static void wgOutput(void *data, struct ext_workspace_group_handle_v1 *g, struct wl_output *o)
{
    (void)data; (void)g; (void)o;
}
static void wgWorkspace(void *data, struct ext_workspace_group_handle_v1 *g,
			struct ext_workspace_handle_v1 *w)
{
    (void)data; (void)g; (void)w;
}
static void wgRemoved(void *data, struct ext_workspace_group_handle_v1 *g)
{
    (void)data;
    ext_workspace_group_handle_v1_destroy(g);
}
static const struct ext_workspace_group_handle_v1_listener wgListener = {
    .capabilities = wgCapabilities, .output_enter = wgOutput, .output_leave = wgOutput,
    .workspace_enter = wgWorkspace, .workspace_leave = wgWorkspace, .removed = wgRemoved,
};

static void wmGroup(void *data, struct ext_workspace_manager_v1 *m,
		    struct ext_workspace_group_handle_v1 *g)
{
    (void)data; (void)m;
    ext_workspace_group_handle_v1_add_listener(g, &wgListener, 0);
}
static void wmWorkspace(void *data, struct ext_workspace_manager_v1 *m,
			struct ext_workspace_handle_v1 *w)
{
    (void)data; (void)m;
    if (nWs >= MAXDESKTOPS) {
	ext_workspace_handle_v1_destroy(w);
	return;
    }
    desktops[nWs].w = w;
    desktops[nWs++].active = 0;
    ext_workspace_handle_v1_add_listener(w, &wsListener, 0);
}
static void wmDone(void *data, struct ext_workspace_manager_v1 *m)
{
    int i;
    (void)data; (void)m;
    nDesktops = nWs > 0 ? nWs : 1;
    for (i = curDesktop = 0; i < nWs; ++i) if (desktops[i].active) curDesktop = i;
    drawBar();
}
static void wmFinished(void *data, struct ext_workspace_manager_v1 *m)
{
    (void)data;
    ext_workspace_manager_v1_destroy(m);
    workspaceManager = 0;
}
static const struct ext_workspace_manager_v1_listener wmListener = {
    .workspace_group = wmGroup, .workspace = wmWorkspace, .done = wmDone,
    .finished = wmFinished,
};

static void switchDesktop(int d)
{
    if (d < 0 || d >= nWs || d == curDesktop || !workspaceManager) return;
    ext_workspace_handle_v1_activate(desktops[d].w);
    ext_workspace_manager_v1_commit(workspaceManager);
}

/* ------------------------------------------------------------------ */
/* Wi-Fi networks (NetworkManager, through nmcli)                     */

typedef struct { char ssid[64]; int signal, secure, inUse, known; } Ap;
#define MAXAPS 24
static Ap aps[MAXAPS];
static int nAps;
static int wifiRadio = -1;	/* -1: no nmcli, -2: NetworkManager not running, 0: off, 1: on */
static time_t wifiRefreshAt;	/* reload the open menu after a rescan */

/* split a line of "nmcli -t" output; ':' and '\' inside a field are escaped */
static int nmFields(char *line, char **f, int max)
{
    char *r = line, *w = line;
    int n = 0;

    f[n++] = w;
    for (; *r && *r != '\n'; ++r) {
	if (*r == '\\' && r[1]) *w++ = *++r;
	else if (*r == ':' && n < max) { *w++ = '\0'; f[n++] = w; }
	else *w++ = *r;
    }
    *w = '\0';
    return n;
}

/* the SSIDs of the saved Wi-Fi connections */
static StrList knownSsids;

static void loadKnownSsids(void)
{
    FILE *p;
    char line[512], cmd[4096], *f[2];
    size_t len;
    int n = 0;

    strListFree(&knownSsids);
    len = (size_t)snprintf(cmd, sizeof cmd, "nmcli -g 802-11-wireless.ssid con show");
    if (!(p = popen("nmcli -t -f UUID,TYPE con show 2>/dev/null", "r"))) return;
    while (fgets(line, sizeof line, p)) {
	if (nmFields(line, f, 2) < 2 || strcmp(f[1], "802-11-wireless")) continue;
	if (len + strlen(f[0]) + 24 < sizeof cmd) {	/* UUIDs need no quoting */
	    len += (size_t)snprintf(cmd + len, sizeof cmd - len, " uuid %s", f[0]);
	    ++n;
	}
    }
    pclose(p);
    if (!n) return;					/* no saved networks */
    strcat(cmd, " 2>/dev/null");
    if (!(p = popen(cmd, "r"))) return;
    while (fgets(line, sizeof line, p))
	if (nmFields(line, f, 1) && f[0][0]) strListAdd(&knownSsids, f[0]);
    pclose(p);
}

static int apCmp(const void *x, const void *y)
{
    const Ap *a = x, *b = y;
    if (a->inUse != b->inUse) return b->inUse - a->inUse;
    return b->signal - a->signal;
}

/* the networks NetworkManager last saw, one per name, the strongest */
static void loadAps(void)
{
    FILE *p;
    char line[512], *f[4];
    int i;

    nAps = 0;
    wifiRadio = -1;
    if (!inPath("nmcli")) return;
    if ((p = popen("nmcli -t radio wifi 2>/dev/null", "r"))) {
	/* nmcli without a running NetworkManager (iwd/ConnMan/dhcpcd setups that
	   still have the package) prints an error instead */
	if (fgets(line, sizeof line, p))
	    wifiRadio = !strncmp(line, "enabled", 7) ? 1 : !strncmp(line, "disabled", 8) ? 0 : -2;
	pclose(p);
    }
    if (wifiRadio != 1) return;
    p = popen("nmcli -t -f IN-USE,SIGNAL,SECURITY,SSID dev wifi list --rescan no"
	      " 2>/dev/null", "r");
    if (!p) return;
    while (fgets(line, sizeof line, p)) {
	Ap *a = 0;

	if (nmFields(line, f, 4) < 4 || !f[3][0]) continue;	/* hidden */
	for (i = 0; i < nAps && !a; ++i) if (!strcmp(aps[i].ssid, f[3])) a = &aps[i];
	if (!a) {
	    if (nAps >= MAXAPS) continue;
	    a = &aps[nAps++];
	    memset(a, 0, sizeof *a);
	    snprintf(a->ssid, sizeof a->ssid, "%s", f[3]);
	    a->signal = -1;
	}
	if (f[0][0] == '*') a->inUse = 1;
	if (atoi(f[1]) > a->signal) a->signal = atoi(f[1]);
	if (f[2][0] && strcmp(f[2], "--")) a->secure = 1;
    }
    pclose(p);
    loadKnownSsids();
    for (i = 0; i < nAps; ++i) aps[i].known = strListHas(&knownSsids, aps[i].ssid);
    qsort(aps, nAps, sizeof *aps, apCmp);
}

/*
 * Run a connecting command (nmcli, bluetoothctl) in the background. Input,
 * such as a password, goes in through a pipe (never on the command line,
 * where ps would show it). A helper process waits for the command and
 * sends back its exit status on connFd, which the main loop watches.
 */
enum { JOB_WIFI, JOB_WIFI_SECURE, JOB_BT };
static int connFd = -1;
static char connName[64];	/* the network or device, for the message */
static int connKind;

static void runJob(char *const argv[], const char *input, const char *name, int kind)
{
    int in[2], st[2];
    pid_t pid;

    if (connFd >= 0) { close(connFd); connFd = -1; }
    if (pipe2(in, O_CLOEXEC) < 0) return;
    if (pipe2(st, O_CLOEXEC) < 0) { close(in[0]); close(in[1]); return; }
    pid = fork();
    if (pid == 0) {
	struct sigaction sa;
	unsigned char r = 255;
	int status;
	pid_t c;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = SIG_DFL;
	sigaction(SIGCHLD, &sa, 0);
	sigaction(SIGPIPE, &sa, 0);
	sigaction(SIGHUP, &sa, 0);
	sigaction(SIGTERM, &sa, 0);
	setsid();
	close(in[1]);
	if ((c = fork()) == 0) {
	    dup2(in[0], 0);
	    execvp(argv[0], argv);
	    _exit(127);
	}
	close(in[0]);
	if (c > 0 && waitpid(c, &status, 0) == c && WIFEXITED(status))
	    r = (unsigned char)WEXITSTATUS(status);
	if (write(st[1], &r, 1) < 0) _exit(1);
	_exit(0);
    }
    close(in[0]);
    close(st[1]);
    if (pid < 0) {
	close(in[1]);
	close(st[0]);
	return;
    }
    if (input) {
	if (write(in[1], input, strlen(input)) < 0 || write(in[1], "\n", 1) < 0)
	    fprintf(stderr, PROGNAME ": %s: %s\n", argv[0], strerror(errno));
    }
    close(in[1]);
    connFd = st[0];
    snprintf(connName, sizeof connName, "%s", name);
    connKind = kind;
}

/* with a password, nmcli --ask reads it from standard input */
static void startConnect(const char *ssid, const char *password, int secure)
{
    char *argvAsk[] = { "nmcli", "--ask", "dev", "wifi", "connect", (char *)ssid, 0 };
    char *argvPlain[] = { "nmcli", "dev", "wifi", "connect", (char *)ssid, 0 };

    runJob(password ? argvAsk : argvPlain, password, ssid,
	   secure ? JOB_WIFI_SECURE : JOB_WIFI);
}


/* ------------------------------------------------------------------ */
/* Bluetooth devices (BlueZ, through bluetoothctl)                    */

typedef struct { char addr[18]; char name[64]; int connected; } BtDevice;
#define MAXBTDEVS 24
static BtDevice btDevs[MAXBTDEVS];
static int nBtDevs, haveBluetoothctl;

static int isBtAddr(const char *a)
{
    int i;
    for (i = 0; i < 17; ++i)
	if (i % 3 == 2 ? a[i] != ':' : !isxdigit((unsigned char)a[i])) return 0;
    return a[17] == '\0' || a[17] == ' ';
}

/* "Device AA:BB:CC:DD:EE:FF Name" lines; bluetoothctl waits forever
   without bluetoothd, hence the timeout */
static void btList(const char *which, int connected)
{
    FILE *p;
    char cmd[256], line[256];
    int i;

    /* "devices Paired|Connected" needs BlueZ 5.66 (2022); older ones
       (Debian 11, Ubuntu 22.04, RHEL 9.0-9.2) have paired-devices instead */
    snprintf(cmd, sizeof cmd, "timeout 3 bluetoothctl devices %s 2>/dev/null || "
	     "{ [ %s = Paired ] && timeout 3 bluetoothctl paired-devices 2>/dev/null; }", which, which);
    if (!(p = popen(cmd, "r"))) return;
    while (fgets(line, sizeof line, p)) {
	char *a = line + 7;
	BtDevice *d = 0;

	line[strcspn(line, "\r\n")] = '\0';
	if (strncmp(line, "Device ", 7) || !isBtAddr(a)) continue;
	a[17] = '\0';
	for (i = 0; i < nBtDevs && !d; ++i) if (!strcmp(btDevs[i].addr, a)) d = &btDevs[i];
	if (!d) {
	    if (connected || nBtDevs >= MAXBTDEVS) continue;	/* paired only */
	    d = &btDevs[nBtDevs++];
	    memset(d, 0, sizeof *d);
	    memcpy(d->addr, a, 18);
	    snprintf(d->name, sizeof d->name, "%.63s", a[18] ? a + 18 : a);
	}
	if (connected) d->connected = 1;
    }
    pclose(p);
}

static void loadBtDevices(void)
{
    nBtDevs = 0;
    haveBluetoothctl = inPath("bluetoothctl");
    if (!haveBluetoothctl || btState <= 0) return;
    btList("Paired", 0);
    btList("Connected", 1);
}

static void toggleBtDevice(const BtDevice *d)
{
    char *argv[] = { "bluetoothctl", d->connected ? "disconnect" : "connect",
		     (char *)d->addr, 0 };
    runJob(argv, 0, d->name, JOB_BT);
}


/* ------------------------------------------------------------------ */
/* menus                                                              */

enum { IT_APP, IT_SUB, IT_ACT, IT_SEP, IT_LABEL, IT_WIFI, IT_ENTRY, IT_BTDEV, IT_SINK,
       IT_CMD, IT_SLIDER, IT_PROFILE, IT_IME, IT_TRAY };
enum { M_ROOT, M_APPS, M_CAT, M_SESSION, M_CONTEXT, M_CONFIRM, M_WIFI,
       M_PASSWORD, M_NOTICE, M_BT, M_SOUND, M_BATTERY, M_IME, M_TRAY };
enum { A_LOCK, A_LOGOUT, A_SUSPEND, A_ASK_REBOOT, A_ASK_POWEROFF,
       A_REBOOT, A_POWEROFF, A_CANCEL, A_TOGGLE_FAV,
       A_WIFI_ON, A_WIFI_OFF, A_WIFI_DISCONNECT, A_WIFI_SETTINGS,
       A_PW_CONNECT, A_PW_SHOW, A_BT_ON, A_BT_OFF, A_BT_SETTINGS,
       A_MUTE, A_SOUND_SETTINGS, A_BAR_SETTINGS, A_IME_SETTINGS };

/* the Wi-Fi password dialog */
static char pwSsid[64], pwText[128];
static int pwShow, pwFailed;

typedef struct {
    int kind;
    char *label;
    int app;			/* IT_APP, A_TOGGLE_FAV: index into apps */
    int subType, subArg;	/* IT_SUB */
    int act;			/* IT_ACT */
    int ap;			/* IT_WIFI: index into aps, IT_BTDEV: into btDevs,
				   IT_SINK: into sinks, IT_CMD: into favs,
				   IT_PROFILE: into profiles, IT_IME: into imes,
				   IT_SLIDER: SL_BRIGHTNESS or SL_VOLUME,
				   IT_TRAY: the id of a TrayNode */
    int x, y, h;		/* inside the menu window */
} Item;

typedef struct {
    int type, arg;
    Item *items;
    int n, sel;
    int x, y, w, h, colW;
    cairo_surface_t *selGloss;	/* the selected row's colour */
    cairo_t *draw;		/* while flushMenus() draws it */
} Menu;

#define MAXMENUS 8
static Menu menus[MAXMENUS];
static int itemH, sepH = 7;
static int grabbed;

/* is the program of a command (past any "env VAR=value") installed? */
static int haveCommand(const char *cmd)
{
    char buf[512], *t, *save;

    if (!cmd || !*cmd) return 0;
    snprintf(buf, sizeof buf, "%s", cmd);
    for (t = strtok_r(buf, " \t", &save); t; t = strtok_r(0, " \t", &save))
	if (strcmp(t, "env") && !strchr(t, '=')) return inPath(t);
    return 0;
}

static void addItem(Menu *m, int kind, const char *label)
{
    Item *it;
    m->items = realloc(m->items, (m->n + 1) * sizeof *m->items);
    it = &m->items[m->n++];
    memset(it, 0, sizeof *it);
    it->kind = kind;
    it->label = strdup(label ? label : "");
    it->app = -1;
}

static void addAction(Menu *m, const char *label, int act)
{
    addItem(m, IT_ACT, label);
    m->items[m->n - 1].act = act;
}

static void addSub(Menu *m, const char *label, int type, int arg)
{
    addItem(m, IT_SUB, label);
    m->items[m->n - 1].subType = type;
    m->items[m->n - 1].subArg = arg;
}

static void addApp(Menu *m, int app)
{
    addItem(m, IT_APP, apps[app].name);
    m->items[m->n - 1].app = app;
}

static int findApp(const char *id)
{
    int i;
    for (i = 0; i < nApps; ++i) if (!strcmp(apps[i].id, id)) return i;
    return -1;
}

static int isFav(int app)
{
    return app >= 0 && strListHas(&favs, apps[app].id);
}

/* power-profiles-daemon's profiles, for the battery menu */
#define MAXPROFILES 4
#define SLIDER_W 150		/* a slider's track */
enum { SL_BRIGHTNESS, SL_VOLUME };	/* what a slider sets (its ap) */
static struct { char name[32]; int active; } profiles[MAXPROFILES];
static int nProfiles;
static int haveBusctl, havePowerprofilesctl;
static int brightnessPct(void);
static void setBrightnessPct(int pct);

static const char *profileLabel(const char *name)
{
    if (!strcmp(name, "power-saver")) return _("Power saver");
    if (!strcmp(name, "balanced")) return _("Balanced");
    if (!strcmp(name, "performance")) return _("Performance");
    return name;
}

/* powerprofilesctl list: "* balanced:" for the active one, then details */
static void loadProfiles(void)
{
    FILE *p;
    char line[256], *s, *c;

    nProfiles = 0;
    if (!havePowerprofilesctl) return;
    if (!(p = popen("LC_ALL=C powerprofilesctl list 2>/dev/null", "r"))) return;
    while (fgets(line, sizeof line, p)) {
	int active = line[0] == '*';
	s = line + (active ? 1 : 0);
	while (*s == ' ') ++s;
	if (s - line > 2 || !(c = strchr(s, ':')) || c[1] != '\n') continue;
	*c = '\0';
	if (nProfiles < MAXPROFILES) {
	    snprintf(profiles[nProfiles].name, sizeof profiles[0].name, "%s", s);
	    profiles[nProfiles++].active = active;
	}
    }
    pclose(p);
}

/* the menu of a tray icon, or a submenu of it */
static void buildTrayItems(Menu *m)
{
    const TrayNode *node = m->arg ? trayNode(m->arg) : trayMenu();
    int i, marks = 0;

    for (i = 0; node && i < node->nKids; ++i) marks |= node->kids[i].toggle;
    for (i = 0; node && i < node->nKids; ++i) {
	const TrayNode *k = &node->kids[i];
	char text[256];

	if (k->separator) {
	    addItem(m, IT_SEP, 0);
	    continue;
	}
	snprintf(text, sizeof text, "%s%s", !marks ? "" : k->toggle == 2 ? "✓ " : "　 ",
		 k->label ? k->label : "");
	if (!k->enabled) addItem(m, IT_LABEL, text);
	else if (k->submenu || k->nKids) addSub(m, text, M_TRAY, k->id);
	else {
	    addItem(m, IT_TRAY, text);
	    m->items[m->n - 1].ap = k->id;
	}
    }
}

static void buildItems(Menu *m)
{
    int i, n = 0;

    switch (m->type) {
    case M_TRAY:
	buildTrayItems(m);
	break;
    case M_ROOT:
	for (i = 0; i < favs.n; ++i) {
	    char name[256];
	    int a = findApp(favs.ids[i]);
	    if (a >= 0) { addApp(m, a); ++n; }
	    else if (favCommand(favs.ids[i], name, sizeof name)) {
		addItem(m, IT_CMD, name);
		m->items[m->n - 1].ap = i;
		++n;
	    }
	}
	if (!n) addItem(m, IT_LABEL, _("Favourites: right-click an app to add it"));
	addItem(m, IT_SEP, 0);
	addSub(m, _("Applications"), M_APPS, 0);
	addSub(m, _("Session"), M_SESSION, 0);
	if (inPath(SETTINGS_PROG)) {
	    addItem(m, IT_SEP, 0);
	    addAction(m, _("Bar settings…"), A_BAR_SETTINGS);
	}
	break;
    case M_APPS:
	for (i = 0; i < NCATS; ++i) {
	    int j, used = 0;
	    for (j = 0; j < nApps && !used; ++j) used = apps[j].cat == i;
	    if (used) addSub(m, _(cats[i].label), M_CAT, i);
	}
	if (!m->n) addItem(m, IT_LABEL, _("No applications found"));
	break;
    case M_CAT:
	for (i = 0; i < nApps; ++i) if (apps[i].cat == m->arg) addApp(m, i);
	break;
    case M_SESSION:
	if (haveCommand(cfg.lockCmd)) addAction(m, _("Lock"), A_LOCK);
	addAction(m, _("Log out"), A_LOGOUT);
	addAction(m, _("Suspend"), A_SUSPEND);
	addItem(m, IT_SEP, 0);
	addAction(m, _("Restart…"), A_ASK_REBOOT);
	addAction(m, _("Shut down…"), A_ASK_POWEROFF);
	break;
    case M_CONTEXT:
	addAction(m, isFav(m->arg) ? _("Remove from favourites") : _("Add to favourites"),
		  A_TOGGLE_FAV);
	m->items[0].app = m->arg;
	break;
    case M_CONFIRM:
	addItem(m, IT_LABEL, m->arg == A_REBOOT ? _("Restart now?")
					       : _("Shut down now?"));
	addAction(m, m->arg == A_REBOOT ? _("Restart") : _("Shut down"), m->arg);
	addAction(m, _("Cancel"), A_CANCEL);
	break;
    case M_WIFI:
	if (wifiRadio == -1) {
	    addItem(m, IT_LABEL, _("nmcli (NetworkManager) not found"));
	    break;
	}
	if (wifiRadio == -2) {
	    addItem(m, IT_LABEL, _("NetworkManager is not running"));
	} else if (wifiRadio == 0) {
	    addAction(m, _("Turn Wi-Fi on"), A_WIFI_ON);
	} else {
	    for (i = 0; i < nAps; ++i) {
		addItem(m, IT_WIFI, aps[i].ssid);
		m->items[m->n - 1].ap = i;
		if (aps[i].inUse) ++n;
	    }
	    if (!nAps) addItem(m, IT_LABEL, _("Searching…"));
	    addItem(m, IT_SEP, 0);
	    if (n) addAction(m, _("Disconnect"), A_WIFI_DISCONNECT);
	    addAction(m, _("Turn Wi-Fi off"), A_WIFI_OFF);
	}
	if (haveCommand(cfg.wifiSettingsCmd)) addAction(m, _("Network settings…"), A_WIFI_SETTINGS);
	break;
    case M_BT:
	if (!haveBluetoothctl) {
	    addItem(m, IT_LABEL, _("bluetoothctl (BlueZ) not found"));
	} else if (btState <= 0) {
	    addAction(m, _("Turn Bluetooth on"), A_BT_ON);
	} else {
	    for (i = 0; i < nBtDevs; ++i) {
		addItem(m, IT_BTDEV, btDevs[i].name);
		m->items[m->n - 1].ap = i;
	    }
	    if (!nBtDevs) addItem(m, IT_LABEL, _("No paired devices"));
	    addItem(m, IT_SEP, 0);
	    addAction(m, _("Turn Bluetooth off"), A_BT_OFF);
	}
	if (haveCommand(cfg.btSettingsCmd)) addAction(m, _("Bluetooth settings…"), A_BT_SETTINGS);
	break;
    case M_SOUND: {
	addItem(m, IT_SLIDER, _("Volume"));
	m->items[m->n - 1].ap = SL_VOLUME;
	addItem(m, IT_SEP, 0);
	for (i = 0; i < nSinks; ++i) {
	    addItem(m, IT_SINK, sinks[i].name);
	    m->items[m->n - 1].ap = i;
	}
	if (nSinks) addItem(m, IT_SEP, 0);
	addAction(m, volMuted ? _("Unmute") : _("Mute"), A_MUTE);
	if (haveCommand(cfg.soundSettingsCmd)) addAction(m, _("Sound settings…"), A_SOUND_SETTINGS);
	break;
    }
    case M_IME:
	for (i = 0; i < nImes; ++i) {
	    addItem(m, IT_IME, imes[i].label);
	    m->items[m->n - 1].ap = i;
	}
	if (imKind == IM_IBUS && haveCommand(cfg.imeSettingsCmd)) {
	    if (m->n) addItem(m, IT_SEP, 0);
	    addAction(m, _("Input method settings…"), A_IME_SETTINGS);
	}
	break;
    case M_BATTERY: {
	char buf[128];
	if (batPresent) {
	    snprintf(buf, sizeof buf, _("Battery %d%% %s"), batCap,
		     batCharging ? _("charging") : batFull ? _("plugged in") : _("on battery"));
	    addItem(m, IT_LABEL, buf);
	}
	if (brightnessPct() >= 0) {
	    if (m->n) addItem(m, IT_SEP, 0);
	    addItem(m, IT_SLIDER, _("Brightness"));
	    m->items[m->n - 1].ap = SL_BRIGHTNESS;
	}
	if (nProfiles) {
	    if (m->n) addItem(m, IT_SEP, 0);
	    addItem(m, IT_LABEL, _("Power mode"));
	    for (i = 0; i < nProfiles; ++i) {
		addItem(m, IT_PROFILE, profileLabel(profiles[i].name));
		m->items[m->n - 1].ap = i;
	    }
	}
	break;
    }
    case M_PASSWORD: {
	char buf[200];
	if (pwFailed) addItem(m, IT_LABEL, _("Wrong password, or the network did not answer."));
	snprintf(buf, sizeof buf, _("Password for “%s”"), pwSsid);
	addItem(m, IT_LABEL, buf);
	addItem(m, IT_ENTRY, "");
	addAction(m, pwShow ? _("Hide password") : _("Show password"), A_PW_SHOW);
	addItem(m, IT_SEP, 0);
	addAction(m, _("Connect"), A_PW_CONNECT);
	addAction(m, _("Cancel"), A_CANCEL);
	break;
    }
    case M_NOTICE: {
	char buf[200];
	snprintf(buf, sizeof buf, _("Could not connect to “%s”."), connName);
	addItem(m, IT_LABEL, buf);
	addAction(m, _("OK"), A_CANCEL);
	break;
    }
    }
}

static void freeItems(Menu *m)
{
    int i;
    for (i = 0; i < m->n; ++i) free(m->items[i].label);
    free(m->items);
    m->items = 0;
    m->n = 0;
}

static int selectable(const Item *it)
{
    return it->kind == IT_APP || it->kind == IT_CMD || it->kind == IT_SUB || it->kind == IT_ACT ||
	it->kind == IT_WIFI || it->kind == IT_BTDEV || it->kind == IT_SINK ||
	it->kind == IT_SLIDER || it->kind == IT_PROFILE || it->kind == IT_IME ||
	it->kind == IT_TRAY;
}

/*
 * Lay the items out in one column, or in several of equal height when
 * they do not fit on the screen (a big category).
 */
static void layoutMenu(Menu *m)
{
    int i, maxW = 0, total = 0, rows, cols, arrow = textWidth(menuFont, "▶");

    for (i = 0; i < m->n; ++i) {
	Item *it = &m->items[i];
	int w = textWidth(menuFont, it->label) + 24;
	if (it->kind == IT_SUB) w += arrow + 16;
	if (it->kind == IT_WIFI) w += textWidth(menuFont, "✓ ") + 40;
	if (it->kind == IT_BTDEV || it->kind == IT_SINK || it->kind == IT_PROFILE ||
	    it->kind == IT_IME)
	    w += textWidth(menuFont, "✓ ");
	if (it->kind == IT_SLIDER) w += SLIDER_W + textWidth(menuFont, "100%") + 24;
	if (it->kind == IT_ENTRY) w = 320;
	if (w > maxW) maxW = w;
	total += it->kind == IT_SEP ? sepH : itemH;
    }
    if (maxW < 140) maxW = 140;
    m->colW = maxW;

    if (total + 2 <= monH) {
	int y = 1;
	for (i = 0; i < m->n; ++i) {
	    m->items[i].x = 1;
	    m->items[i].y = y;
	    m->items[i].h = m->items[i].kind == IT_SEP ? sepH : itemH;
	    y += m->items[i].h;
	}
	m->w = maxW + 2;
	m->h = y + 1;
	return;
    }
    rows = (monH - 2) / itemH;
    if (rows < 1) rows = 1;
    cols = (m->n + rows - 1) / rows;
    for (i = 0; i < m->n; ++i) {
	m->items[i].x = 1 + (i / rows) * maxW;
	m->items[i].y = 1 + (i % rows) * itemH;
	m->items[i].h = itemH;
    }
    m->w = cols * maxW + 2;
    m->h = (m->n < rows ? m->n : rows) * itemH + 2;
}

/* a Wi-Fi row: a tick for the network in use, a padlock, four bars */
static void drawApItem(Menu *m, Item *it, Colour *fg, int by, int on)
{
    cairo_t *d = m->draw;
    const Ap *a = &aps[it->ap];
    int check = textWidth(menuFont, "✓ "), right = it->x + m->colW - 10;
    int bottom = it->y + it->h / 2 + 6, i, lit;

    if (a->inUse) drawLabel(d, menuFont, fg, it->x + 12, by, "✓", on && glossOn);
    drawLabel(d, menuFont, fg, it->x + 12 + check, by, it->label, on && glossOn);

    lit = a->signal >= 75 ? 4 : a->signal >= 50 ? 3 : a->signal >= 25 ? 2 : 1;
    for (i = 0; i < 4; ++i) {
	int h = 3 * (i + 1);
	fillRect(d, i < lit ? fg : &cMenuLine, right - 15 + i * 4, bottom - h, 3, h);
    }
    if (a->secure) {
	int x = right - 28, y = bottom - 6;
	fillRect(d, fg, x, y, 8, 6);			/* body */
	fillRect(d, fg, x + 1, y - 4, 1, 4);		/* shackle */
	fillRect(d, fg, x + 6, y - 4, 1, 4);
	fillRect(d, fg, x + 2, y - 5, 4, 1);
    }
}

/* a slider row: the label, a track from x0 to x1 with a knob, the % */
static void sliderTrack(Menu *m, Item *it, int *x0, int *x1)
{
    *x1 = it->x + m->colW - 12 - textWidth(menuFont, "100%") - 10;
    *x0 = *x1 - SLIDER_W;
}

/* in %, -1: none */
static int sliderPct(const Item *it)
{
    return it->ap == SL_VOLUME ? (sndTool ? volPct : -1) : brightnessPct();
}

static void drawSlider(Menu *m, Item *it, Colour *fg, int by, int on)
{
    cairo_t *d = m->draw;
    Colour *knob = it->ap == SL_VOLUME && volMuted ? &cMenuDim : fg;	/* grey: muted */
    int x0, x1, kx, mid = it->y + it->h / 2, pct = sliderPct(it);
    char num[16];

    if (pct < 0) pct = 0;
    sliderTrack(m, it, &x0, &x1);
    drawLabel(d, menuFont, fg, it->x + 12, by, it->label, on && glossOn);
    kx = x0 + (x1 - x0) * (pct > 100 ? 100 : pct) / 100;
    fillRect(d, &cMenuLine, x0, mid - 2, x1 - x0, 4);
    fillRect(d, knob, x0, mid - 2, kx - x0, 4);
    fillRect(d, knob, kx - 3, mid - 7, 7, 14);
    snprintf(num, sizeof num, "%d%%", pct);
    drawLabel(d, menuFont, fg, it->x + m->colW - 12 - textWidth(menuFont, num), by, num,
	      on && glossOn);
}

/* the password box: dots (or the text), the end that fits, a caret */
static void drawEntry(Menu *m, Item *it)
{
    cairo_t *d = m->draw;
    char shown[512], *p = shown;
    int x = it->x + 12, y = it->y + 3, w = m->colW - 24, h = it->h - 6, tw;
    size_t i, n = strlen(pwText);

    fillRect(d, &cEntryBg, x, y, w, h);
    drawBox(d, &cMenuDim, x, y, w, h);
    if (pwShow) {
	snprintf(shown, sizeof shown, "%s", pwText);
    } else {
	shown[0] = '\0';
	for (i = 0; i < n && strlen(shown) + 4 < sizeof shown; ++i) strcat(shown, "•");
    }
    /* drop characters from the front until the rest fits */
    while (*p && (tw = textWidth(menuFont, p)) > w - 12) {
	do ++p; while ((*p & 0xc0) == 0x80);
    }
    tw = *p ? textWidth(menuFont, p) : 0;
    drawLabel(d, menuFont, &cMenuFg, x + 5, it->y + baseline(menuFont, it->h), p, 0);
    fillRect(d, &cMenuFg, x + 6 + tw, y + 4, 1, h - 8);
}

/* a menu's picture at its place on the output; m->draw is set by flushMenus,
   with the origin at the menu's top left */
static void drawMenuBody(Menu *m)
{
    cairo_t *d = m->draw;
    int i, arrowW = textWidth(menuFont, "▶");

    fillRect(d, &cMenuBg, 0, 0, m->w, m->h);
    drawBox(d, &cMenuBorder, 0, 0, m->w, m->h);

    for (i = 0; i < m->n; ++i) {
	Item *it = &m->items[i];
	int by = it->y + baseline(menuFont, it->h);
	int on = i == m->sel && selectable(it);
	Colour *fg = on ? &cFg : it->kind == IT_LABEL ? &cMenuDim : &cMenuFg;

	if (it->kind == IT_SEP) {
	    fillRect(d, &cMenuLine, it->x + 6, it->y + it->h / 2, m->colW - 12, 1);
	    continue;
	}
	if (on)
	    copyArea(m->selGloss, d, 0, 0, m->colW, it->h, it->x, it->y);
	if (it->kind == IT_WIFI) {
	    drawApItem(m, it, fg, by, on);
	    continue;
	}
	if (it->kind == IT_ENTRY) {
	    drawEntry(m, it);
	    continue;
	}
	if (it->kind == IT_SLIDER) {
	    drawSlider(m, it, fg, by, on);
	    continue;
	}
	if (it->kind == IT_BTDEV || it->kind == IT_SINK || it->kind == IT_PROFILE ||
	    it->kind == IT_IME) {
	    int check = textWidth(menuFont, "✓ ");	/* a tick: connected, the default, */
	    if (it->kind == IT_BTDEV ? btDevs[it->ap].connected :	/* the one in use */
		it->kind == IT_SINK ? sinks[it->ap].isDefault :
		it->kind == IT_IME ? imes[it->ap].current : profiles[it->ap].active)
		drawLabel(d, menuFont, fg, it->x + 12, by, "✓", on && glossOn);
	    drawLabel(d, menuFont, fg, it->x + 12 + check, by, it->label, on && glossOn);
	    continue;
	}
	drawLabel(d, menuFont, fg, it->x + 12, by, it->label, on && glossOn);
	if (it->kind == IT_SUB)
	    drawLabel(d, menuFont, fg, it->x + m->colW - 10 - arrowW, by, "▶",
		      on && glossOn);
    }
}

/*
 * All the open menus, in one transparent layer surface over the whole
 * output. It takes the keys and every click while it is up, which is the
 * X11 bar's pointer and keyboard grab: a click off the menus closes them.
 * Drawn whole each time (a few menus of text); what changed since the last
 * picture is the area of the menus now and then.
 */
static int drawnX0, drawnY0, drawnX1, drawnY1;	/* the menus last shown */

static void flushMenus(void)
{
    Buf *b;
    cairo_t *cr;
    int i, x0 = INT_MAX, y0 = INT_MAX, x1 = INT_MIN, y1 = INT_MIN;

    if (!nMenus || !(cr = surfBegin(&menuSurf, &b))) return;
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_restore(cr);
    for (i = 0; i < nMenus; ++i) {
	Menu *m = &menus[i];
	cairo_save(cr);
	cairo_translate(cr, m->x, m->y);
	cairo_rectangle(cr, 0, 0, m->w, m->h);
	cairo_clip(cr);
	m->draw = cr;
	drawMenuBody(m);
	m->draw = 0;
	cairo_restore(cr);
	if (m->x < x0) x0 = m->x;
	if (m->y < y0) y0 = m->y;
	if (m->x + m->w > x1) x1 = m->x + m->w;
	if (m->y + m->h > y1) y1 = m->y + m->h;
    }
    if (drawnX1 > drawnX0) {		/* where menus were, to clear */
	if (drawnX0 < x0) x0 = drawnX0;
	if (drawnY0 < y0) y0 = drawnY0;
	if (drawnX1 > x1) x1 = drawnX1;
	if (drawnY1 > y1) y1 = drawnY1;
    }
    surfEnd(&menuSurf, b, cr, x0, y0, x1 - x0, y1 - y0);
    /* where the menus are now, to clear next time */
    drawnX0 = INT_MAX; drawnY0 = INT_MAX; drawnX1 = INT_MIN; drawnY1 = INT_MIN;
    for (i = 0; i < nMenus; ++i) {
	Menu *m = &menus[i];
	if (m->x < drawnX0) drawnX0 = m->x;
	if (m->y < drawnY0) drawnY0 = m->y;
	if (m->x + m->w > drawnX1) drawnX1 = m->x + m->w;
	if (m->y + m->h > drawnY1) drawnY1 = m->y + m->h;
    }
}

static void drawMenu(Menu *m)
{
    (void)m;
    flushMenus();
}

static void destroyMenu(Menu *m)
{
    if (m->selGloss) cairo_surface_destroy(m->selGloss);
    m->selGloss = 0;
    freeItems(m);
}

/* close menus[from] and everything opened from it */
static void closeMenus(int from)
{
    if (nMenus <= from) return;
    while (nMenus > from) destroyMenu(&menus[--nMenus]);
    if (nMenus == 0) {
	surfDestroy(&menuSurf);	/* the keys and the pointer go back */
	drawnX0 = drawnY0 = drawnX1 = drawnY1 = 0;
	grabbed = 0;
	if (menuOpen) { menuOpen = 0; drawBar(); }
    } else {
	flushMenus();
    }
}

/* the menus' surface: over everything, bars included, with all the keys */
static void grabInput(void)
{
    if (menuSurf.surface) return;
    surfCreate(&menuSurf, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
	       ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
	       ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT,
	       0, 0, -1, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE, 0,
	       EXENAME "-menu");
    wl_surface_commit(menuSurf.surface);
    grabbed = 1;
    hideTip();
}

static void placeMenu(Menu *m, int x, int y)
{
    if (x + m->w > barX + monW) x = barX + monW - m->w;
    if (y + m->h > barY + monH) y = barY + monH - m->h;
    if (x < barX) x = barX;
    if (y < barY) y = barY;
    m->x = x;
    m->y = y;
}

/*
 * Open a menu. parent/item is the item it hangs from (the submenu
 * opens beside it), or -1/-1 with an explicit position.
 */
static Menu *openMenu(int type, int arg, int parent, int item, int px, int py)
{
    Menu *m;

    if (nMenus >= MAXMENUS) return 0;
    m = &menus[nMenus];
    memset(m, 0, sizeof *m);
    m->type = type;
    m->arg = arg;
    m->sel = -1;
    buildItems(m);
    layoutMenu(m);

    if (parent >= 0) {
	Menu *p = &menus[parent];
	Item *it = &p->items[item];
	int x = p->x + it->x + p->colW;
	if (x + m->w > barX + monW) x = p->x + it->x - m->w;
	placeMenu(m, x, p->y + it->y - 1);
    } else {
	placeMenu(m, px, py);
    }

    m->selGloss = renderGloss(m->colW, itemH, glossBase);
    ++nMenus;
    grabInput();
    drawMenu(m);
    return m;
}

/* rebuild a menu in place (after the favourites changed) */
static void rebuildMenu(int idx)
{
    Menu *m = &menus[idx];

    freeItems(m);
    buildItems(m);
    layoutMenu(m);
    if (m->selGloss) cairo_surface_destroy(m->selGloss);
    m->selGloss = renderGloss(m->colW, itemH, glossBase);
    if (m->sel >= m->n) m->sel = -1;
    drawMenu(m);
}

static void openRootMenu(void)
{
    loadApps();
    loadFavs();
    menuOpen = 1;
    drawBar();
    openMenu(M_ROOT, 0, -1, -1, barX, barY + barH);
}

/* under the Wi-Fi icon, its right edge at x */
static void openWifiMenu(int x)
{
    Menu *m;

    loadAps();
    if (wifiRadio == 1) {
	spawn("nmcli dev wifi rescan");
	wifiRefreshAt = time(0) + 4;
    }
    if (!(m = openMenu(M_WIFI, 0, -1, -1, rootX(x), barY + barH))) return;
    placeMenu(m, rootX(x) - m->w, barY + barH);
    drawMenu(m);
}

/* under the Bluetooth icon, its right edge at x */
static void openBtMenu(int x)
{
    Menu *m;

    readBluetooth();
    loadBtDevices();
    if (!(m = openMenu(M_BT, 0, -1, -1, rootX(x), barY + barH))) return;
    placeMenu(m, rootX(x) - m->w, barY + barH);
    drawMenu(m);
}

/* under the speaker, its right edge at x */
static void openSoundMenu(int x)
{
    Menu *m;

    readVolume();
    loadSinks();
    if (!(m = openMenu(M_SOUND, 0, -1, -1, rootX(x), barY + barH))) return;
    placeMenu(m, rootX(x) - m->w, barY + barH);
    drawMenu(m);
}

/* under the input method, its right edge at x */
static void openImeMenu(int x)
{
    Menu *m;

    readIme();
    loadImes();
    if (!(m = openMenu(M_IME, 0, -1, -1, rootX(x), barY + barH))) return;
    placeMenu(m, rootX(x) - m->w, barY + barH);
    drawMenu(m);
}

/* under the battery, its right edge at x */
static void openBatteryMenu(int x)
{
    Menu *m;

    loadProfiles();
    if (!(m = openMenu(M_BATTERY, 0, -1, -1, rootX(x), barY + barH))) return;
    placeMenu(m, rootX(x) - m->w, barY + barH);
    drawMenu(m);
}

/* the program has sent its menu: under its icon, right edges together */
static void openTrayMenu(int icon)
{
    Menu *m;
    int i, x = 0;

    for (i = 0; i < nHits; ++i)
	if (hits[i].kind == H_TRAY && hits[i].arg == icon) x = hits[i].x1;
    if (!x || nMenus) return;		/* hidden, or something else is open by now */
    if (!(m = openMenu(M_TRAY, 0, -1, -1, rootX(x), barY + barH))) return;
    placeMenu(m, rootX(x) - m->w, barY + barH);
    drawMenu(m);
}

/* the rescan has had time to finish: show what it found */
static void refreshWifiMenu(void)
{
    if (!wifiRefreshAt || time(0) < wifiRefreshAt) return;
    wifiRefreshAt = 0;
    if (nMenus != 1 || menus[0].type != M_WIFI) return;
    loadAps();
    rebuildMenu(0);
}

/* a menu in the middle of the screen, with act selected */
static Menu *openDialog(int type, int arg, int act)
{
    Menu *m;
    int i;

    closeMenus(0);
    m = openMenu(type, arg, -1, -1, 0, 0);
    if (!m) return 0;
    m->x = barX + (monW - m->w) / 2;
    m->y = barY + (monH - m->h) / 3;
    drawMenu(m);
    for (i = 0; i < m->n; ++i)
	if (m->items[i].kind == IT_ACT && m->items[i].act == act) m->sel = i;
    drawMenu(m);
    return m;
}

static void openConfirm(int act)
{
    openDialog(M_CONFIRM, act, A_CANCEL);
}

static void openPassword(const char *ssid, int failed)
{
    snprintf(pwSsid, sizeof pwSsid, "%s", ssid);
    explicit_bzero(pwText, sizeof pwText);
    pwShow = 0;
    pwFailed = failed;
    openDialog(M_PASSWORD, 0, A_PW_CONNECT);
}

/* a network we have no password for asks for one */
static void connectAp(const Ap *a)
{
    if (a->secure && !a->known) openPassword(a->ssid, 0);
    else startConnect(a->ssid, 0, a->secure);
}

/* nmcli has finished */
static void connectDone(void)
{
    unsigned char r = 255;

    if (read(connFd, &r, 1) <= 0) r = 255;
    close(connFd);
    connFd = -1;
    readNet();
    readBluetooth();
    drawBar();
    if (r == 0 || nMenus) return;	/* connected, or busy with a menu */
    if (connKind == JOB_WIFI_SECURE) openPassword(connName, 1);
    else openDialog(M_NOTICE, 0, A_CANCEL);
}

static int itemAt(Menu *m, int x, int y)
{
    int i;
    for (i = 0; i < m->n; ++i) {
	Item *it = &m->items[i];
	if (x >= it->x && x < it->x + m->colW && y >= it->y && y < it->y + it->h)
	    return i;
    }
    return -1;
}

static void openSubmenu(int idx, int item)
{
    Item *it = &menus[idx].items[item];
    if (it->subType == M_TRAY) trayLoadNode(it->subArg);
    closeMenus(idx + 1);
    openMenu(it->subType, it->subArg, idx, item, 0, 0);
}

static void activate(int idx, int item)
{
    Item *it = &menus[idx].items[item];
    int app = it->app;

    switch (it->kind) {
    case IT_APP:
	closeMenus(0);
	if (app >= 0 && app < nApps) launchApp(&apps[app]);
	return;
    case IT_TRAY: {
	int id = it->ap;
	closeMenus(0);
	trayClicked(id);
	return;
    }
    case IT_CMD: {
	char name[256];
	const char *cmd = it->ap < favs.n ? favCommand(favs.ids[it->ap], name, sizeof name) : 0;
	closeMenus(0);			/* frees it */
	spawn(cmd);
	return;
    }
    case IT_WIFI:
	closeMenus(0);
	if (it->ap < nAps && !aps[it->ap].inUse) connectAp(&aps[it->ap]);
	return;
    case IT_BTDEV:
	closeMenus(0);
	if (it->ap < nBtDevs) toggleBtDevice(&btDevs[it->ap]);
	return;
    case IT_SINK:
	closeMenus(0);
	if (it->ap < nSinks && !sinks[it->ap].isDefault) setDefaultSink(&sinks[it->ap]);
	drawBar();
	return;
    case IT_IME:
	closeMenus(0);
	if (it->ap < nImes && !imes[it->ap].current) selectIme(&imes[it->ap]);
	drawBar();
	return;
    case IT_PROFILE:
	if (it->ap < nProfiles && !profiles[it->ap].active) {
	    char cmd[128];
	    snprintf(cmd, sizeof cmd, "powerprofilesctl set '%s'", profiles[it->ap].name);
	    spawn(cmd);
	}
	closeMenus(0);
	return;
    case IT_SLIDER:		/* moved with the pointer, the wheel or ← → */
	return;
    case IT_SUB:
	openSubmenu(idx, item);
	return;
    case IT_ACT:
	break;
    default:
	return;
    }

    switch (it->act) {
    case A_LOCK:     closeMenus(0); spawn(cfg.lockCmd); break;
    case A_LOGOUT:   closeMenus(0); spawn(cfg.logoutCmd); break;
    case A_SUSPEND:  closeMenus(0); spawn(cfg.suspendCmd); break;
    case A_REBOOT:   closeMenus(0); spawn(cfg.rebootCmd); break;
    case A_POWEROFF: closeMenus(0); spawn(cfg.poweroffCmd); break;
    case A_CANCEL:   closeMenus(0); explicit_bzero(pwText, sizeof pwText); break;
    case A_ASK_REBOOT:   openConfirm(A_REBOOT); break;
    case A_ASK_POWEROFF: openConfirm(A_POWEROFF); break;
    case A_WIFI_ON:  closeMenus(0); spawn("nmcli radio wifi on"); break;
    case A_WIFI_OFF: closeMenus(0); spawn("nmcli radio wifi off"); break;
    case A_WIFI_SETTINGS: closeMenus(0); spawn(cfg.wifiSettingsCmd); break;
    case A_BT_ON:
	closeMenus(0);
	if (btBlocked()) {
	    btUnblock();
	    spawn("sleep 1; timeout 5 bluetoothctl power on");	/* once it is back */
	} else {
	    spawn("timeout 5 bluetoothctl power on");
	}
	break;
    case A_BT_OFF: closeMenus(0); spawn("timeout 5 bluetoothctl power off"); break;
    case A_BT_SETTINGS: closeMenus(0); spawn(cfg.btSettingsCmd); break;
    case A_MUTE: closeMenus(0); toggleMute(0); drawBar(); break;
    case A_SOUND_SETTINGS: closeMenus(0); spawn(cfg.soundSettingsCmd); break;
    case A_IME_SETTINGS: closeMenus(0); spawn(cfg.imeSettingsCmd); break;
    case A_BAR_SETTINGS: closeMenus(0); spawn(SETTINGS_PROG); break;
    case A_PW_SHOW:
	pwShow = !pwShow;
	rebuildMenu(idx);
	break;
    case A_PW_CONNECT:
	if (!pwText[0]) break;
	closeMenus(0);
	startConnect(pwSsid, pwText, 1);
	explicit_bzero(pwText, sizeof pwText);
	break;
    case A_WIFI_DISCONNECT: {
	char cmd[96];
	closeMenus(0);
	if (!wifiIf[0]) break;
	snprintf(cmd, sizeof cmd, "nmcli dev disconnect '%s'", wifiIf);
	spawn(cmd);
	break;
    }
    case A_TOGGLE_FAV:
	if (app >= 0 && app < nApps) toggleFav(apps[app].id);
	closeMenus(idx);
	if (nMenus > 0 && menus[0].type == M_ROOT) {
	    closeMenus(1);	/* the root grows or shrinks; drop its children */
	    rebuildMenu(0);
	}
	break;
    }
}

static void moveSel(Menu *m, int dir)
{
    int i, s = m->sel;

    for (i = 0; i < m->n; ++i) {
	s = s < 0 ? (dir > 0 ? 0 : m->n - 1) : (s + dir + m->n) % m->n;
	if (selectable(&m->items[s])) { m->sel = s; break; }
    }
    drawMenu(m);
}

/* typing into the password box; returns 1 if the key was used */
static int entryKey(xkb_keysym_t k, const char *text, int ctrl, Menu *m)
{
    int len = (int)strlen(pwText), n = (int)strlen(text);

    if (k == XKB_KEY_BackSpace) {
	while (len > 0 && ((unsigned char)pwText[len - 1] & 0xc0) == 0x80) pwText[--len] = '\0';
	if (len) pwText[len - 1] = '\0';	/* the whole character */
    } else if (ctrl && (k == XKB_KEY_u || k == XKB_KEY_U)) {
	explicit_bzero(pwText, sizeof pwText);
    } else if (n > 0 && !ctrl && (unsigned char)text[0] >= 0x20 && text[0] != 0x7f) {
	if (len + n < (int)sizeof pwText) memcpy(pwText + len, text, (size_t)n + 1);
    } else {
	return 0;
    }
    drawMenu(m);
    return 1;
}

/* the brightness and volume sliders: set from a pointer position, or step
   by the wheel and ← → */
static Menu *dragMenu;
static int dragItem = -1;

static void sliderPut(Menu *m, Item *it, int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (it->ap == SL_VOLUME) {
	if (pct == volPct) return;
	setVolumePct(pct, pct > volPct);
	drawBar();
    } else {
	setBrightnessPct(pct);
    }
    drawMenu(m);
}

static void sliderSet(Menu *m, int i, int xRoot)
{
    int x0, x1;

    sliderTrack(m, &m->items[i], &x0, &x1);
    sliderPut(m, &m->items[i], ((xRoot - m->x) - x0) * 100 / (x1 - x0));
}

static void sliderStep(Menu *m, int i, int dir)
{
    Item *it = &m->items[i];
    int step = it->ap == SL_VOLUME ? cfg.volumeStep : cfg.brightnessStep,
	pct = sliderPct(it);

    if (pct < 0) return;
    if (it->ap == SL_VOLUME && pct > 100) pct = 100;
    sliderPut(m, it, pct + dir * (step > 0 ? step : 5));
}

static void menuKey(xkb_keysym_t k, const char *text, int ctrl)
{
    int idx = nMenus - 1;
    Menu *m = &menus[idx];

    if (m->type == M_PASSWORD && k != XKB_KEY_Escape && k != XKB_KEY_Return &&
	k != XKB_KEY_KP_Enter && k != XKB_KEY_Up && k != XKB_KEY_Down &&
	entryKey(k, text, ctrl, m))
	return;
    switch (k) {
    case XKB_KEY_Escape:
	closeMenus(0);
	explicit_bzero(pwText, sizeof pwText);
	break;
    case XKB_KEY_Up:   case XKB_KEY_KP_Up:   moveSel(m, -1); break;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: moveSel(m, +1); break;
    case XKB_KEY_Left: case XKB_KEY_KP_Left:
	if (m->sel >= 0 && m->items[m->sel].kind == IT_SLIDER) sliderStep(m, m->sel, -1);
	else if (nMenus > 1) closeMenus(idx);
	break;
    case XKB_KEY_Right: case XKB_KEY_KP_Right:
	if (m->sel >= 0 && m->items[m->sel].kind == IT_SLIDER) {
	    sliderStep(m, m->sel, 1);
	    break;
	}
	/* fall through */
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: case XKB_KEY_space:
	if (m->sel < 0) break;
	if (m->items[m->sel].kind == IT_SUB) {
	    openSubmenu(idx, m->sel);
	    if (nMenus > idx + 1) moveSel(&menus[nMenus - 1], +1);
	} else if (k != XKB_KEY_Right && k != XKB_KEY_KP_Right) {
	    activate(idx, m->sel);
	}
	break;
    }
}

static void menuMotion(Menu *m, int x, int y)
{
    int idx = (int)(m - menus), i = itemAt(m, x, y);

    if (i >= 0 && !selectable(&m->items[i])) i = -1;
    if (i == m->sel) return;
    if (i < 0) {
	/* keep the item a submenu hangs from lit while the pointer
	   moves over to the submenu */
	if (nMenus > idx + 1) return;
	m->sel = -1;
	drawMenu(m);
	return;
    }
    m->sel = i;
    drawMenu(m);
    if (m->items[i].kind == IT_SUB) openSubmenu(idx, i);
    else closeMenus(idx + 1);
}

/* the pointer over the menus' surface, at x, y on the output: what the X11
   bar's menuEvent() did with the events of its grab */
static Menu *menuAt(int x, int y)
{
    int i;

    for (i = nMenus - 1; i >= 0; --i) {
	Menu *m = &menus[i];
	if (x >= m->x && x < m->x + m->w && y >= m->y && y < m->y + m->h) return m;
    }
    return 0;
}

static void menuPointerMotion(int x, int y)
{
    Menu *m;

    if (dragMenu) sliderSet(dragMenu, dragItem, x);
    else if ((m = menuAt(x, y))) menuMotion(m, x - m->x, y - m->y);
}

static void menuPointerButton(int x, int y, uint32_t button, int pressed)
{
    Menu *m = menuAt(x, y);
    int i;

    if (pressed) {
	if (!m) {
	    closeMenus(0);			/* clicked outside */
	    return;
	}
	i = itemAt(m, x - m->x, y - m->y);
	if (i >= 0 && m->items[i].kind == IT_SLIDER && button == BTN_LEFT) {
	    dragMenu = m;
	    dragItem = i;
	    sliderSet(m, i, x);
	}
	return;
    }
    if (dragMenu) {
	dragMenu = 0;
	return;
    }
    if (m) {
	int idx = (int)(m - menus);
	i = itemAt(m, x - m->x, y - m->y);
	if (i < 0 || !selectable(&m->items[i])) return;
	if (button == BTN_LEFT) {
	    activate(idx, i);
	} else if (button == BTN_RIGHT && m->items[i].kind == IT_APP) {
	    closeMenus(idx + 1);
	    m->sel = i;
	    drawMenu(m);
	    openMenu(M_CONTEXT, m->items[i].app, -1, -1, x + 2, y + 2);
	}
    }
}

/* dir: +1 up (Button4), -1 down */
static void menuPointerWheel(int x, int y, int dir)
{
    Menu *m = menuAt(x, y);
    int i;

    if (!m) return;
    i = itemAt(m, x - m->x, y - m->y);
    if (i >= 0 && m->items[i].kind == IT_SLIDER) sliderStep(m, i, dir);
}

/* ------------------------------------------------------------------ */
/* power: brightness keys, and what follows the power source          */

static int lastAc = -1;
static const char *onlyOutput;	/* --output: we are the copy on that monitor */

/* the optional commands: a feature whose command is missing turns itself off */
static void checkCommands(void)
{
    haveBusctl = inPath("busctl") ? 1 : inPath("dbus-send") ? 2 : 0;	/* 2: elogind systems */
    havePowerprofilesctl = inPath("powerprofilesctl");
    sndTool = inPath("wpctl") ? SND_WPCTL : inPath("pactl") ? SND_PACTL : SND_NONE;
    if (sndTool == SND_PACTL) {		/* get-sink-volume etc. came with PulseAudio 15 (2021) */
	FILE *p = popen("pactl --version 2>/dev/null", "r");
	char line[128];
	int major = 99;
	if (p) {
	    if (fgets(line, sizeof line, p) && !strncmp(line, "pactl ", 6)) major = atoi(line + 6);
	    pclose(p);
	}
	if (major < 15) {
	    sndTool = SND_NONE;
	    fprintf(stderr, PROGNAME ": pactl %d is too old (needs 15), no volume control\n", major);
	}
    }
    haveFcitx = inPath("fcitx5-remote");
    haveIbus = inPath("ibus");
    if (!sndTool)
	fprintf(stderr, PROGNAME ": neither wpctl (PipeWire) nor pactl (PulseAudio) "
		"found, no volume control\n");
    if (cfg.brightnessStep > 0 && !haveBusctl)
	fprintf(stderr, PROGNAME ": neither busctl (systemd) nor dbus-send found, "
		"leaving the brightness keys alone\n");
    /* Terminal=true entries: the configured terminal, $TERMINAL, or the first one found */
    if (!inPath(cfg.terminal)) {
	const char *t = getenv("TERMINAL"), *known[] = {
	    "x-terminal-emulator", "xfce4-terminal", "gnome-terminal", "konsole", "mate-terminal",
	    "lxterminal", "qterminal", "alacritty", "kitty", "tilix", "urxvt", "xterm", 0 };
	int i;
	if (cfg.terminal[0])
	    fprintf(stderr, PROGNAME ": terminal \"%s\" not found\n", cfg.terminal);
	if (!(t && *t && inPath(t)))
	    for (i = 0, t = ""; known[i]; ++i)
		if (inPath(known[i])) { t = known[i]; break; }
	SET(terminal, t);
    }
    if ((cfg.profileAc[0] || cfg.profileBattery[0]) && !havePowerprofilesctl)
	fprintf(stderr, PROGNAME ": powerprofilesctl (power-profiles-daemon) "
		"not found, not switching power profiles\n");
}

/*
 * The backlights to set: the names in backlight, else every one of the best
 * type (like logind: raw > platform > firmware), so a machine with two
 * panels (two raw backlights) dims both together. 0: none.
 */
#define MAXBACKLIGHTS 4
/* the tests have a directory of their own */
static const char *backlights(void)
{
    const char *d = getenv("WM2TJ_BACKLIGHTS");
    return d && *d ? d : "/sys/class/backlight";
}

static int findBacklights(char names[][64])
{
    DIR *d;
    struct dirent *e;
    int n = 0, best = -1;

    if (cfg.backlight[0]) {
	char buf[sizeof cfg.backlight], *t, *save;
	snprintf(buf, sizeof buf, "%s", cfg.backlight);
	for (t = strtok_r(buf, " \t,", &save); t && n < MAXBACKLIGHTS;
	     t = strtok_r(0, " \t,", &save))
	    snprintf(names[n++], 64, "%.63s", t);
	return n;
    }
    if (!(d = opendir(backlights()))) return 0;
    while ((e = readdir(d))) {
	char path[512], buf[32];
	int rank;
	if (e->d_name[0] == '.') continue;
	snprintf(path, sizeof path, "%s/%s/type", backlights(), e->d_name);
	if (readFile(path, buf, sizeof buf) <= 0) rank = 0;
	else rank = !strcmp(buf, "raw") ? 3 : !strcmp(buf, "platform") ? 2 : 1;
	if (rank > best) { best = rank; n = 0; }
	if (rank == best && n < MAXBACKLIGHTS) snprintf(names[n++], 64, "%.63s", e->d_name);
    }
    closedir(d);
    return n;
}

/*
 * Writing /sys needs root, so ask logind to do it for this session
 * (org.freedesktop.login1.Session.SetBrightness). Key repeat and the
 * slider come faster than sysfs catches up, so for a second keep
 * counting from the last value sent. Levels are in 1/1000 of the maximum,
 * the same for every backlight.
 */
static long brTarget = -1;
static struct timeval brSent;
static long brMax = 1000;	/* how many steps that backlight has */

/* the brightest backlight's level, -1: none that can be set */
static long readBrightness(void)
{
    char names[MAXBACKLIGHTS][64], path[512], buf[32];
    struct timeval now;
    int i, n;
    long level = -1;

    if (!haveBusctl || !(n = findBacklights(names))) return -1;
    for (i = 0; i < n; ++i) {
	long cur, max;
	snprintf(path, sizeof path, "%s/%s/max_brightness", backlights(), names[i]);
	if (readFile(path, buf, sizeof buf) <= 0 || (max = atol(buf)) <= 0) continue;
	snprintf(path, sizeof path, "%s/%s/brightness", backlights(), names[i]);
	if (readFile(path, buf, sizeof buf) <= 0) continue;
	cur = atol(buf);
	if (cur * 1000 / max > level) { level = cur * 1000 / max; brMax = max; }
    }
    if (level < 0) return -1;
    gettimeofday(&now, 0);
    if (brTarget >= 0 && (now.tv_sec - brSent.tv_sec) * 1000 +
	(now.tv_usec - brSent.tv_usec) / 1000 < 1000)
	level = brTarget;
    return level;
}

static void setBrightness(long level)
{
    char names[MAXBACKLIGHTS][64], path[512], buf[32], cmd[512];
    int i, n = findBacklights(names);

    if (level > 1000) level = 1000;
    if (level < 10) level = 10;			/* never black */
    if (level == brTarget) return;
    for (i = 0; i < n; ++i) {
	long max, v;
	snprintf(path, sizeof path, "%s/%s/max_brightness", backlights(), names[i]);
	if (readFile(path, buf, sizeof buf) <= 0 || (max = atol(buf)) <= 0) continue;
	v = (max * level + 500) / 1000;
	if (v < 1) v = 1;
	if (haveBusctl == 2)
	    snprintf(cmd, sizeof cmd, "dbus-send --system --dest=org.freedesktop.login1 "
		     "/org/freedesktop/login1/session/auto org.freedesktop.login1.Session.SetBrightness "
		     "string:backlight string:'%s' uint32:%ld", names[i], v);
	else
	    snprintf(cmd, sizeof cmd, "busctl call org.freedesktop.login1 "
		     "/org/freedesktop/login1/session/auto org.freedesktop.login1.Session "
		     "SetBrightness ssu backlight '%s' %ld", names[i], v);
	spawn(cmd);
    }
    brTarget = level;
    gettimeofday(&brSent, 0);
}

static void stepBrightness(int dir)
{
    long level = readBrightness(), step = cfg.brightnessStep * 10;

    if (level < 0) return;
    setBrightness(level + dir * step);
}

/* in %, -1: no backlight that can be set */
static int brightnessPct(void)
{
    long level = readBrightness();

    return level < 0 ? -1 : (int)((level + 5) / 10);
}

static void setBrightnessPct(int pct)
{
    if (readBrightness() >= 0) setBrightness(pct * 10L);
}

/* ---- the light sensor ---- */

/*
 * Once a second: the light in the room gives a brightness, going up with its
 * logarithm as the eye does, and the screen moves there little by little.
 * When the brightness is not what we left it at, somebody has set it by hand
 * (the keys, the slider, any other program): the difference is their taste,
 * kept from then on and over the next login.
 */
static double lightAvg = -1;	/* log10(1 + lux), smoothed */
static long lightTaste;		/* added to the curve, in 1/1000 of full */
static long lightSet = -1;	/* the level we left it at */
static int lightMoving;

static long lightCurve(double light)
{
    double l = 80 + 920 * light / 4;	/* dark 8%, 50 lux 47%, 400 lux 68% */
    return l > 1000 ? 1000 : (long)l;
}

static void lightTasteFile(int save)
{
    char dir[400], path[512], buf[32];
    const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    FILE *f;

    if (cache && *cache) snprintf(dir, sizeof dir, "%.380s/" PROGNAME, cache);
    else snprintf(dir, sizeof dir, "%.370s/.cache/" PROGNAME, home ? home : "");
    snprintf(path, sizeof path, "%s/brightness-taste", dir);
    if (!save) {
	if (readFile(path, buf, sizeof buf) > 0) lightTaste = atol(buf);
    } else {
	mkdir(dir, 0700);
	if (!(f = fopen(path, "w"))) return;
	fprintf(f, "%ld\n", lightTaste);
	fclose(f);
    }
    if (lightTaste > 900) lightTaste = 900;
    if (lightTaste < -900) lightTaste = -900;
}

/* lux, or -1 without a sensor */
static double readLight(void)
{
    static char path[512];
    static int looked;
    char buf[64], raw[512];
    double v;

    if (cfg.lightSensor[0]) snprintf(path, sizeof path, "%s", cfg.lightSensor);
    else if (!looked) {
	static const char *const names[] = { "in_illuminance_input", "in_illuminance_raw",
					     "in_illuminance0_input", "in_illuminance0_raw" };
	int d, k;
	looked = 1;
	for (d = 0; d < 32 && !path[0]; ++d)
	    for (k = 0; k < 4 && !path[0]; ++k) {
		snprintf(raw, sizeof raw, "/sys/bus/iio/devices/iio:device%d/%s", d, names[k]);
		if (!access(raw, R_OK)) snprintf(path, sizeof path, "%s", raw);
	    }
    }
    if (!path[0] || readFile(path, buf, sizeof buf) <= 0) return -1;
    v = atof(buf);
    if ((int)strlen(path) > 4 && !strcmp(path + strlen(path) - 4, "_raw")) {
	snprintf(raw, sizeof raw, "%.*s_scale", (int)strlen(path) - 4, path);
	if (readFile(raw, buf, sizeof buf) > 0) v *= atof(buf);
    }
    return v < 0 ? -1 : v;
}

static void followLight(void)
{
    static int started;
    double lux;
    long level, want, step, grain;

    if (!cfg.autoBrightness || onlyOutput || (lux = readLight()) < 0 ||
	(level = readBrightness()) < 0) return;
    if (!started) {
	started = 1;
	lightTasteFile(0);
    }
    grain = 1000 / brMax + 1;		/* one step of the backlight */
    lux = log10(1 + lux);
    lightAvg = lightAvg < 0 ? lux : lightAvg + (lux - lightAvg) * 0.25;
    if (lightSet >= 0 && labs(level - lightSet) > 15 + grain) {
	lightTaste = level - lightCurve(lightAvg);
	lightTasteFile(1);
	lightMoving = 0;
    }
    want = lightCurve(lightAvg) + lightTaste;
    if (want > 1000) want = 1000;
    if (want < 20) want = 20;
    if (labs(want - level) > 60) lightMoving = 1;	/* not for every cloud */
    if (labs(want - level) <= grain) lightMoving = 0;
    if (lightMoving) {
	step = (want - level) / 4;
	if (labs(step) < 10 + grain)		/* the last bit in one go */
	    step = labs(want - level) < 10 + grain ? want - level :
		want > level ? 10 + grain : -10 - grain;
	level += step;
	setBrightness(level);
    }
    lightSet = level;
}

/* the screen-off time. The compositor says when nobody has touched anything
   for so long (a film playing keeps it from saying so), and when somebody
   does again. */
static struct ext_idle_notification_v1 *idleOff;
static void screensPower(int on);

static void idleIdled(void *data, struct ext_idle_notification_v1 *n)
{
    (void)data; (void)n;
    screensPower(0);
}
static void idleResumed(void *data, struct ext_idle_notification_v1 *n)
{
    (void)data; (void)n;
    screensPower(1);
}
static const struct ext_idle_notification_v1_listener idleListener = { idleIdled, idleResumed };

static void setScreenOff(int minutes)
{
    if (idleOff) ext_idle_notification_v1_destroy(idleOff);
    idleOff = 0;
    if (minutes <= 0 || minutes > 24 * 60 || !idleNotifier || !powerManager || !seat) return;
    idleOff = ext_idle_notifier_v1_get_idle_notification(idleNotifier,
							 (uint32_t)minutes * 60000, seat);
    ext_idle_notification_v1_add_listener(idleOff, &idleListener, 0);
}

static void followPowerSource(void)
{
    const char *profile;
    char cmd[128];

    if (acOnline < 0 || acOnline == lastAc || onlyOutput) return;
    lastAc = acOnline;
    profile = acOnline ? cfg.profileAc : cfg.profileBattery;
    if (profile[0] && havePowerprofilesctl) {
	snprintf(cmd, sizeof cmd, "powerprofilesctl set '%s'", profile);
	spawn(cmd);
    }
    setScreenOff(acOnline ? cfg.screenOffAc : cfg.screenOffBattery);
}


/* ------------------------------------------------------------------ */
/* the volume and brightness keys, from wm2tj-wl                      */

/*
 * A Wayland client cannot grab keys, so wm2tj-wl hands these over: it sends
 * "key XF86AudioRaiseVolume" and the like to this datagram socket, and lets
 * the key go to the program in front when nobody listens. One bar per
 * display: a second one finds the socket answering and leaves.
 */
static int keyFd = -1;
static char keyPath[sizeof(((struct sockaddr_un *)0)->sun_path)];

static int keysStart(void)
{
    const char *dir = getenv("XDG_RUNTIME_DIR"), *disp = getenv("WAYLAND_DISPLAY");
    struct sockaddr_un a;
    int probe;

    if (!dir || !*dir) return 1;		/* no keys, but a bar */
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path, sizeof a.sun_path, "%s/" PROGNAME ".%s.keys", dir,
	     disp && *disp ? disp : "wayland-0");
    snprintf(keyPath, sizeof keyPath, "%s", a.sun_path);
    probe = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (probe >= 0 && connect(probe, (struct sockaddr *)&a, sizeof a) == 0) {
	close(probe);
	keyPath[0] = '\0';
	return 0;				/* another bar has it */
    }
    if (probe >= 0) close(probe);
    unlink(a.sun_path);
    keyFd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (keyFd >= 0 && bind(keyFd, (struct sockaddr *)&a, sizeof a) < 0) {
	fprintf(stderr, EXENAME ": %s: %s\n", a.sun_path, strerror(errno));
	close(keyFd);
	keyFd = -1;
	keyPath[0] = '\0';
    }
    return 1;
}

static void keysRead(void)
{
    char buf[128];
    ssize_t n;

    while ((n = recv(keyFd, buf, sizeof buf - 1, 0)) > 0) {
	char *k = buf + 4;
	buf[n] = '\0';
	buf[strcspn(buf, "\r\n")] = '\0';
	if (strncmp(buf, "key ", 4)) continue;
	if (!strcmp(k, "XF86MonBrightnessUp") || !strcmp(k, "XF86MonBrightnessDown")) {
	    if (cfg.brightnessStep > 0 && haveBusctl)
		stepBrightness(!strcmp(k, "XF86MonBrightnessUp") ? 1 : -1);
	} else if (!strcmp(k, "XF86AudioRaiseVolume") || !strcmp(k, "XF86AudioLowerVolume")) {
	    if (cfg.volumeStep <= 0 || !sndTool) continue;
	    changeVolume(k[9] == 'R' ? 1 : -1);
	    flashTip(H_VOL, 0);
	    drawBar();
	} else if (!strcmp(k, "XF86AudioMute") || !strcmp(k, "XF86AudioMicMute")) {
	    int mic = k[9] == 'M' && k[10] == 'i';
	    if (cfg.volumeStep <= 0 || !sndTool) continue;
	    toggleMute(mic);
	    flashTip(H_VOL, mic);
	    drawBar();
	}
    }
}


/* ------------------------------------------------------------------ */
/* main                                                               */

static void onSignal(int sig)
{
    if (sig == SIGHUP) gotHup = 1;
    else if (sig == SIGUSR1) gotUsr = 1;
    else gotTerm = 1;
}

/* for the tests: what is where on the bar and in the menus */
static void dump(const char *path)
{
    static const char *const kinds[] = { "none", "menu", "desktop", "cpu", "mem", "net", "bt",
					 "bat", "clock", "task", "ime", "vol", "tray" };
    FILE *f = fopen(path, "w");
    int i, k;

    if (!f) return;
    for (i = 0; i < nHits; ++i) {
	int a = hits[i].arg;
	fprintf(f, "hit kind=%s arg=%d x=%d current=%d name=%s\n", kinds[hits[i].kind], a,
		(hits[i].x0 + hits[i].x1) / 2, hits[i].kind == H_DESKTOP && a == curDesktop,
		hits[i].kind == H_TASK ? tasks[a].title : hits[i].kind == H_TRAY ? trayId(a) : "");
    }
    for (k = 0; k < nMenus; ++k)
	for (i = 0; i < menus[k].n; ++i) {
	    Item *it = &menus[k].items[i];
	    fprintf(f, "row menu=%d kind=%d x=%d y=%d label=%s\n", k, it->kind,
		    menus[k].x + it->x + menus[k].colW / 2, menus[k].y + it->y + it->h / 2,
		    it->label);
	}
    fprintf(f, "end\n");
    fclose(f);
}

static void setupColours(void)
{
    double c[3];

    glossOn = strcmp(cfg.gloss, "none") != 0 && parseColour(cfg.gloss, c);
    if (glossOn) {
	memcpy(glossBase, c, sizeof glossBase);
	/* the active window's button: the same gloss on its own colour, so
	   that it does not run into the tab at the left end */
	glossShade = 1;
	if (!strcasecmp(cfg.glossShade, "none")) {
	    glossShade = 0;
	} else if (strcasecmp(cfg.glossShade, "auto") && parseColour(cfg.glossShade, c)) {
	    glossShade = 2;
	    memcpy(glossShadeTo, c, sizeof glossShadeTo);
	}
	memcpy(taskBase, glossBase, sizeof taskBase);
	taskShade = glossShade;
	if (strcmp(cfg.taskGloss, "theme") && parseColour(cfg.taskGloss, c)) {
	    memcpy(taskBase, c, sizeof taskBase);
	    taskShade = 1;
	}
    } else if (!foregroundGiven && !strcmp(cfg.foreground, "white")) {
	SET(foreground, "black");	/* the plain grey wm2 tab, colour not set */
    }

    allocColor(&cFg, cfg.foreground, 0xffff);
    allocColor(&cShadow, "#00001f", 0x9999);	/* wm2 tab: 0,0,0.12 at 60% */
    allocColor(&cHover, "white", 0x2000);
    allocColor(&cDeskCur, "white", 0x4800);
    allocColor(&cDeskLine, "#5a5f68", 0xffff);
    allocColor(&cButton, cfg.buttonBackground, 0xffff);
    allocColor(&cButtonOn, glossOn ? cfg.gloss : "gray60", 0xffff);
    allocColor(&cBarBg, cfg.barBackground, 0xffff);
    allocColor(&cText, cfg.textColour, 0xffff);
    allocColor(&cDim, "#a8adb5", 0xffff);
    allocColor(&cWell, "#16181c", 0xffff);
    allocColor(&cWellLine, "#4a4f58", 0xffff);
    allocColor(&cMeter, glossOn ? cfg.gloss : "#2a7de1", 0xffff);
    allocColor(&cHot, "#f0603c", 0xffff);
    allocColor(&cOff, "#4a4f58", 0xffff);
    allocColor(&cBatFill, "#d8dce2", 0xffff);
    allocColor(&cTask, "#2a2d33", 0xffff);
    allocColor(&cTaskHover, "#3a3e46", 0xffff);
    allocColor(&cWarn, "#ffd24a", 0xffff);
    allocColor(&cMenuBg, "#f4f5f7", 0xffff);
    allocColor(&cMenuFg, "#1a1a1a", 0xffff);
    allocColor(&cMenuDim, "#7a7f88", 0xffff);
    allocColor(&cMenuLine, "#c4c8d0", 0xffff);
    allocColor(&cEntryBg, "white", 0xffff);
    allocColor(&cBorder, cfg.borders, 0xffff);
    allocColor(&cMenuBorder, textureKind() == 4 ? "#8a4a8e" : "black", 0xffff);
    allocColor(&cFlatBg, cfg.background, 0xffff);
    /* the active window's button and the menu selection on a flat tab:
       the tab colour, but for gold titanium the purple of its middle (the
       gold stood out too much); its menus get a purple frame too */
    allocColor(&cTaskFlat, textureKind() == 4 ? "#8a4a8e" : cfg.background, 0xffff);
}

static void tick(int slow)
{
    followLight();
    readCpu();
    readMem();
    if (slow) {
	readNet(); readBluetooth(); readBattery(); followPowerSource();
	readVolume();
    }
    if (slow || imName[0]) readIme();	/* none: look less often */
    if (flashKind != H_NONE && time(0) >= flashUntil) flashKind = H_NONE;
    refreshWifiMenu();
}

/* ---- the pointer on the bar ---- */

static void barHover(int x)
{
    Hit *h = hitAt(x);
    int k = h ? h->kind : H_NONE, a = h ? h->arg : -1;

    if (k != hoverKind || a != hoverArg) {
	hoverKind = k; hoverArg = a;
	drawBar();
    }
}

static void barLeave(void)
{
    if (hoverKind != H_NONE) {
	hoverKind = H_NONE; hoverArg = -1;
	drawBar();
    }
}

/* a left click on a tray icon: with an xdg-activation token, so that the
   program may bring its window forward */
static void tokenDone(void *data, struct xdg_activation_token_v1 *t, const char *token)
{
    int i = trayBySerial((unsigned)(uintptr_t)data), k;

    xdg_activation_token_v1_destroy(t);
    for (k = 0; i >= 0 && k < nHits; ++k)
	if (hits[k].kind == H_TRAY && hits[k].arg == i)
	    trayActivate(i, rootX(hits[k].x0), barY + barH, token);
}
static const struct xdg_activation_token_v1_listener tokenListener = { tokenDone };

static uint32_t pressSerial;

static void pressTray(int i, int x, uint32_t button)
{
    if (button == BTN_RIGHT) trayAskMenu(i, rootX(x), barY + barH);
    else if (button == BTN_MIDDLE) traySecondary(i, rootX(x), barY + barH);
    else if (button == BTN_LEFT && activation) {
	struct xdg_activation_token_v1 *t = xdg_activation_v1_get_activation_token(activation);
	xdg_activation_token_v1_add_listener(t, &tokenListener,
					     (void *)(uintptr_t)traySerial(i));
	xdg_activation_token_v1_set_serial(t, pressSerial, seat);
	xdg_activation_token_v1_set_surface(t, barSurf.surface);
	xdg_activation_token_v1_commit(t);
    } else if (button == BTN_LEFT) trayActivate(i, rootX(x), barY + barH, 0);
}

static void barPress(int x, uint32_t button)
{
    Hit *h = hitAt(x);

    if (h && h->kind == H_TRAY) {
	if (h->arg < trayCount()) pressTray(h->arg, x, button);
	return;
    }
    if (button != BTN_LEFT || !h) return;
    if (h->kind == H_MENU) openRootMenu();
    else if (h->kind == H_DESKTOP) switchDesktop(h->arg);
    else if (h->kind == H_TASK) clickTask(h->arg);
    else if (h->kind == H_NET) openWifiMenu(h->x1);
    else if (h->kind == H_BT) openBtMenu(h->x1);
    else if (h->kind == H_VOL) openSoundMenu(h->x1);
    else if (h->kind == H_BAT) openBatteryMenu(h->x1);
    else if (h->kind == H_CLOCK) openClock();
    else if (h->kind == H_IME && imKind == IM_FCITX5) { toggleIme(); drawBar(); }
    else if (h->kind == H_IME) openImeMenu(h->x1);
}

/* dir: +1 up (Button4), -1 down */
static void barWheel(int x, int dir)
{
    Hit *h = hitAt(x);

    if (h && h->kind == H_DESKTOP) switchDesktop(curDesktop - dir);
    else if (h && h->kind == H_TRAY && h->arg < trayCount()) trayScroll(h->arg, -dir * 120);
    else if (h && h->kind == H_VOL) {
	changeVolume(dir);
	drawBar();
    }
}

/* ---- Wayland input ---- */

static struct wl_surface *ptrSurface;
static double ptrX, ptrY;
static double wheelAcc;		/* a touchpad scrolls in small amounts: 15 make a step */
static int wheelSteps, wheelDiscrete;

static void ptrEnter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
		     wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)p;
    ptrSurface = s;
    ptrX = wl_fixed_to_double(x);
    ptrY = wl_fixed_to_double(y);
    if (cursorShape)
	wp_cursor_shape_device_v1_set_shape(cursorShape, serial,
					    WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
    if (s == barSurf.surface && !nMenus) barHover((int)ptrX);
    else if (s == menuSurf.surface) menuPointerMotion((int)ptrX, (int)ptrY);
}

static void ptrLeave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
    (void)data; (void)p; (void)serial;
    if (s == barSurf.surface) barLeave();
    ptrSurface = 0;
}

static void ptrMotion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)p; (void)time;
    ptrX = wl_fixed_to_double(x);
    ptrY = wl_fixed_to_double(y);
    if (!ptrSurface) return;
    if (ptrSurface == menuSurf.surface) menuPointerMotion((int)ptrX, (int)ptrY);
    else if (ptrSurface == barSurf.surface && !nMenus) barHover((int)ptrX);
}

static void ptrButton(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
		      uint32_t button, uint32_t state)
{
    int pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;

    (void)data; (void)p; (void)time;
    pressSerial = serial;
    if (!ptrSurface) return;
    if (ptrSurface == menuSurf.surface) {
	menuPointerButton((int)ptrX, (int)ptrY, button, pressed);
    } else if (ptrSurface == barSurf.surface && pressed) {
	if (nMenus) closeMenus(0);	/* (the menus' surface is over the bar, but in case) */
	else barPress((int)ptrX, button);
    }
}

static void wheel(int dir)
{
    if (ptrSurface == menuSurf.surface) menuPointerWheel((int)ptrX, (int)ptrY, dir);
    else if (ptrSurface == barSurf.surface && !nMenus) barWheel((int)ptrX, dir);
}

static void ptrAxis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t v)
{
    (void)data; (void)p; (void)time;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL || wheelDiscrete) return;
    wheelAcc += wl_fixed_to_double(v);
    while (wheelAcc >= 15) { ++wheelSteps; wheelAcc -= 15; }
    while (wheelAcc <= -15) { --wheelSteps; wheelAcc += 15; }
}

static void ptrFrame(void *data, struct wl_pointer *p)
{
    (void)data; (void)p;
    /* down the page (a positive value) is Button5, a step down */
    while (wheelSteps > 0) { --wheelSteps; wheel(-1); }
    while (wheelSteps < 0) { ++wheelSteps; wheel(1); }
    wheelDiscrete = 0;
}

static void ptrAxisSource(void *data, struct wl_pointer *p, uint32_t source)
{
    (void)data; (void)p; (void)source;
}

static void ptrAxisStop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis)
{
    (void)data; (void)p; (void)time;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) wheelAcc = 0;
}

/* a mouse wheel's clicks: one step each */
static void ptrAxisDiscrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t d)
{
    (void)data; (void)p;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    wheelSteps += d;
    wheelDiscrete = 1;
}

static const struct wl_pointer_listener ptrListener = {	/* version 5 */
    .enter = ptrEnter, .leave = ptrLeave, .motion = ptrMotion, .button = ptrButton,
    .axis = ptrAxis, .frame = ptrFrame, .axis_source = ptrAxisSource,
    .axis_stop = ptrAxisStop, .axis_discrete = ptrAxisDiscrete,
};

static void kbKeymap(void *data, struct wl_keyboard *k, uint32_t format, int32_t fd, uint32_t size)
{
    char *map;

    (void)data; (void)k;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    map = mmap(0, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    if (xkbState) xkb_state_unref(xkbState);
    if (xkbMap) xkb_keymap_unref(xkbMap);
    xkbMap = xkb_keymap_new_from_string(xkbCtx, map, XKB_KEYMAP_FORMAT_TEXT_V1,
					XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    xkbState = xkbMap ? xkb_state_new(xkbMap) : 0;
}

static void kbEnter(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s,
		    struct wl_array *keys)
{
    (void)data; (void)k; (void)serial; (void)s; (void)keys;
}

static void kbLeave(void *data, struct wl_keyboard *k, uint32_t serial, struct wl_surface *s)
{
    (void)data; (void)k; (void)serial; (void)s;
}

static void kbKey(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time,
		  uint32_t key, uint32_t state)
{
    char text[16] = "";
    xkb_keysym_t sym;
    int ctrl;

    (void)data; (void)k; (void)serial; (void)time;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !xkbState || !nMenus) return;
    sym = xkb_state_key_get_one_sym(xkbState, key + 8);
    xkb_state_key_get_utf8(xkbState, key + 8, text, sizeof text);
    ctrl = xkb_state_mod_name_is_active(xkbState, XKB_MOD_NAME_CTRL,
					XKB_STATE_MODS_EFFECTIVE) > 0;
    menuKey(sym, text, ctrl);
    explicit_bzero(text, sizeof text);	/* it may be a password */
}

static void kbModifiers(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
			uint32_t latched, uint32_t locked, uint32_t group)
{
    (void)data; (void)k; (void)serial;
    if (xkbState) xkb_state_update_mask(xkbState, depressed, latched, locked, 0, 0, group);
}

static void kbRepeat(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
    (void)data; (void)k; (void)rate; (void)delay;
}

static const struct wl_keyboard_listener kbListener = {
    kbKeymap, kbEnter, kbLeave, kbKey, kbModifiers, kbRepeat,
};

static void seatCaps(void *data, struct wl_seat *s, uint32_t caps)
{
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
	pointer = wl_seat_get_pointer(s);
	wl_pointer_add_listener(pointer, &ptrListener, 0);
	if (cursorShapeManager)
	    cursorShape = wp_cursor_shape_manager_v1_get_pointer(cursorShapeManager, pointer);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer) {
	if (cursorShape) wp_cursor_shape_device_v1_destroy(cursorShape);
	cursorShape = 0;
	wl_pointer_release(pointer);
	pointer = 0;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
	keyboard = wl_seat_get_keyboard(s);
	wl_keyboard_add_listener(keyboard, &kbListener, 0);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && keyboard) {
	wl_keyboard_release(keyboard);
	keyboard = 0;
    }
}

static void seatName(void *data, struct wl_seat *s, const char *name)
{
    (void)data; (void)s; (void)name;
}

static const struct wl_seat_listener seatListener = { seatCaps, seatName };

/* ---- the monitors ---- */

typedef struct {
    uint32_t reg;		/* its name in the registry */
    struct wl_output *o;
    char name[64];		/* eDP-1 */
    int w, h, scale, turned, ready;
    pid_t copy;			/* the bar we started there */
} Out;
#define MAXOUTS 16
static Out outs[MAXOUTS];
static int nOuts;

static Out *outOf(struct wl_output *o)
{
    int i;
    for (i = 0; i < nOuts; ++i) if (outs[i].o == o) return &outs[i];
    return 0;
}

static void screensPower(int on)
{
    int i;
    for (i = 0; powerManager && i < nOuts; ++i) {
	struct zwlr_output_power_v1 *p =
	    zwlr_output_power_manager_v1_get_output_power(powerManager, outs[i].o);
	zwlr_output_power_v1_set_mode(p, on ? ZWLR_OUTPUT_POWER_V1_MODE_ON :
				      ZWLR_OUTPUT_POWER_V1_MODE_OFF);
	zwlr_output_power_v1_destroy(p);
    }
}

/* "primary" is the built-in screen of a laptop, else the first one: Wayland
   has no such notion */
static Out *primaryOut(void)
{
    int i;
    for (i = 0; i < nOuts; ++i)
	if (outs[i].ready && (!strncmp(outs[i].name, "eDP", 3) ||
			      !strncmp(outs[i].name, "LVDS", 4) ||
			      !strncmp(outs[i].name, "DSI", 3))) return &outs[i];
    for (i = 0; i < nOuts; ++i) if (outs[i].ready) return &outs[i];
    return 0;
}

/* does the monitors setting name this one? */
static int outWanted(const Out *o)
{
    char list[sizeof cfg.monitors], *tok, *save;

    if (!o->ready) return 0;
    if (onlyOutput) return !strcmp(o->name, onlyOutput);
    snprintf(list, sizeof list, "%s", cfg.monitors);
    for (tok = strtok_r(list, " \t,", &save); tok; tok = strtok_r(0, " \t,", &save))
	if (!strcmp(tok, "all") || !strcmp(tok, o->name) ||
	    (!strcmp(tok, "primary") && o == primaryOut())) return 1;
    return 0;
}

static Out *chooseOut(void)
{
    Out *p = primaryOut();
    int i;

    if (p && outWanted(p)) return p;
    for (i = 0; i < nOuts; ++i) if (outWanted(&outs[i])) return &outs[i];
    return onlyOutput ? 0 : p;		/* none of those named is there */
}

static void useSize(const Out *o)
{
    outW = o->turned ? o->h : o->w;
    outH = o->turned ? o->w : o->h;
    outScale = o->scale;
    outputSize();
}

static void startCopy(Out *o)
{
    pid_t parent = getpid();

    o->copy = fork();
    if (o->copy == 0) {
	prctl(PR_SET_PDEATHSIG, SIGTERM);
	if (getppid() != parent) _exit(0);
	execl("/proc/self/exe", EXENAME, "--output", o->name, (char *)0);
	_exit(127);
    }
    if (o->copy < 0) o->copy = 0;
}

/* a monitor came, went or changed: a bar on each that should have one */
static void outputsChanged(void)
{
    int i;
    Out *o;

    if (!barFont) return;		/* main() is not that far yet */
    if (!output && (o = chooseOut())) {
	output = o->o;
	barW = 0;
	useSize(o);
	createBar();
    }
    for (i = 0; !onlyOutput && output && i < nOuts; ++i)
	if (outs[i].o != output && !outs[i].copy && outWanted(&outs[i])) startCopy(&outs[i]);
}

/* the compositor closed the bar: its monitor is off or unplugged */
static void outputGone(void)
{
    closeMenus(0);
    hideTip();
    surfDestroy(&barSurf);
    if (onlyOutput) gotTerm = 1;
}

static void outGeometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t pw,
			int32_t ph, int32_t subpixel, const char *make, const char *model,
			int32_t transform)
{
    Out *t = outOf(o);
    (void)data; (void)x; (void)y; (void)pw; (void)ph; (void)subpixel;
    (void)make; (void)model;
    if (t) t->turned = transform & 1;		/* by 90 or 270 degrees */
}

static void outMode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h,
		    int32_t refresh)
{
    Out *t = outOf(o);
    (void)data; (void)refresh;
    if (t && (flags & WL_OUTPUT_MODE_CURRENT)) { t->w = w; t->h = h; }
}

static void outDone(void *data, struct wl_output *o)
{
    Out *t = outOf(o);
    (void)data;
    if (!t) return;
    t->ready = 1;
    if (o == output) {
	useSize(t);
	if (barSurf.configured) drawBar();	/* a new scale: draw again at it */
    }
    outputsChanged();
}

static void outScaleEv(void *data, struct wl_output *o, int32_t factor)
{
    Out *t = outOf(o);
    (void)data;
    if (t) t->scale = factor > 0 ? factor : 1;
}

static void outName(void *data, struct wl_output *o, const char *name)
{
    Out *t = outOf(o);
    (void)data;
    if (t) snprintf(t->name, sizeof t->name, "%s", name);
}

static void outDescription(void *data, struct wl_output *o, const char *text)
{
    (void)data; (void)o; (void)text;
}

static const struct wl_output_listener outListener = {	/* version 4 */
    .geometry = outGeometry, .mode = outMode, .done = outDone, .scale = outScaleEv,
    .name = outName, .description = outDescription,
};

static void regGlobal(void *data, struct wl_registry *r, uint32_t name, const char *iface,
		      uint32_t ver)
{
    (void)data;
    if (!strcmp(iface, wl_compositor_interface.name)) {
	compositor = wl_registry_bind(r, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
	shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
	seat = wl_registry_bind(r, name, &wl_seat_interface, ver < 5 ? ver : 5);
	wl_seat_add_listener(seat, &seatListener, 0);
    } else if (!strcmp(iface, wl_output_interface.name) && nOuts < MAXOUTS) {
	/* all of them: the running programs are told by output */
	Out *o = &outs[nOuts++];
	memset(o, 0, sizeof *o);
	o->reg = name;
	o->scale = 1;
	o->o = wl_registry_bind(r, name, &wl_output_interface, ver < 4 ? ver : 4);
	wl_output_add_listener(o->o, &outListener, 0);
    } else if (!strcmp(iface, ext_workspace_manager_v1_interface.name)) {
	workspaceManager = wl_registry_bind(r, name, &ext_workspace_manager_v1_interface, 1);
	ext_workspace_manager_v1_add_listener(workspaceManager, &wmListener, 0);
    } else if (!strcmp(iface, ext_idle_notifier_v1_interface.name)) {
	idleNotifier = wl_registry_bind(r, name, &ext_idle_notifier_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_output_power_manager_v1_interface.name)) {
	powerManager = wl_registry_bind(r, name, &zwlr_output_power_manager_v1_interface, 1);
    } else if (!strcmp(iface, xdg_activation_v1_interface.name)) {
	activation = wl_registry_bind(r, name, &xdg_activation_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
	layerShell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
	toplevelManager = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface,
					   ver < 3 ? ver : 3);
	zwlr_foreign_toplevel_manager_v1_add_listener(toplevelManager, &tlmListener, 0);
    } else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name)) {
	cursorShapeManager = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
    }
}

static void regRemove(void *data, struct wl_registry *r, uint32_t name)
{
    int i;
    (void)data; (void)r;
    for (i = 0; i < nOuts; ++i)
	if (outs[i].reg == name) {
	    struct wl_output *o = outs[i].o;
	    memmove(&outs[i], &outs[i + 1], (size_t)(nOuts - i - 1) * sizeof *outs);
	    --nOuts;
	    if (o == output) {
		outputGone();
		output = 0;
		outputsChanged();	/* over to another, if there is one */
	    }
	    wl_output_destroy(o);
	    return;
	}
}

static const struct wl_registry_listener regListener = { regGlobal, regRemove };

/* The settings program and wm2-menu-gen are installed next to the bar; a
   session started by the login manager may not have that directory
   (~/.local/bin) in its PATH, and the menu would leave their entries out. */
static void ownDirInPath(void)
{
    const char *path = getenv("PATH");
    char dir[PATH_MAX], *slash, *buf;
    ssize_t n = readlink("/proc/self/exe", dir, sizeof dir - 1);
    size_t len;

    if (n <= 0) return;
    dir[n] = '\0';
    if (!(slash = strrchr(dir, '/')) || slash == dir) return;
    *slash = '\0';
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    len = strlen(path) + strlen(dir) + 3;
    if (!(buf = malloc(len))) return;
    snprintf(buf, len, ":%s:", path);
    slash = strstr(buf, dir);			/* there already? (after a reload it is) */
    while (slash && !(slash[-1] == ':' && slash[strlen(dir)] == ':'))
	slash = strstr(slash + 1, dir);
    if (!slash) {
	snprintf(buf, len, "%s:%s", path, dir);
	setenv("PATH", buf, 1);
    }
    free(buf);
}

int main(int argc, char **argv)
{
    struct sigaction sa;
    struct wl_registry *registry;
    int count = 0, i;
    time_t lastTick = 0;

    if (argc == 3 && !strcmp(argv[1], "--output")) {
	onlyOutput = argv[2];
    } else if (argc > 1) {
	if (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v")) {
	    printf(EXENAME " " VERSION "\n");
	    return 0;
	}
	fprintf(stderr, "usage: " EXENAME " [--version | --output NAME]\n"
		"  config: ~/.config/" PROGNAME "/config (reload: kill -HUP)\n");
	return 2;
    }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = onSignal;
    if (getenv("WM2TJ_BAR_DUMP")) sigaction(SIGUSR1, &sa, 0);	/* the tests are quick to ask */
    ownDirInPath();

    /* a locale that is not generated: stay UTF-8 at least */
    if (!setlocale(LC_ALL, "")) {
	fprintf(stderr, EXENAME ": locale \"%s\" not available, using C.UTF-8\n",
		getenv("LANG") ? getenv("LANG") : "");
	if (!setlocale(LC_ALL, "C.UTF-8")) setlocale(LC_ALL, "C");
    }
    bindtextdomain(PROGNAME, LOCALEDIR);
    bind_textdomain_codeset(PROGNAME, "UTF-8");
    textdomain(PROGNAME);
    setLocaleKeys();

    if (!(display = wl_display_connect(0))) {
	fprintf(stderr, EXENAME ": cannot connect to the Wayland display\n");
	return 1;
    }
    xkbCtx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &regListener, 0);
    wl_display_roundtrip(display);
    if (!compositor || !shm || !layerShell) {
	fprintf(stderr, EXENAME ": the compositor has no wlr-layer-shell; "
		"this bar is for wm2tj-wl and other wlroots compositors\n");
	return 1;
    }
    if (!toplevelManager)
	fprintf(stderr, EXENAME ": no wlr-foreign-toplevel-management: "
		"the running applications are not shown\n");
    wl_display_roundtrip(display);		/* the outputs' names and sizes, the seat */

    if (!onlyOutput && !keysStart()) {
	fprintf(stderr, EXENAME ": already running on this display\n");
	return 1;
    }

    loadConfig();
    setupColours();
    barFont = openFont(cfg.font, "sans bold 10");
    menuFont = openFont(cfg.menuFont, "sans 11");

    barH = cfg.height;
    if (barH <= 0) {
	int fontH = barFont->ascent + barFont->descent;
	int tw = cfg.tabWidth > fontH + 4 ? cfg.tabWidth : fontH + 4;
	barH = tw + 2;		/* the wm2 tab is tab_width + 2 across */
    }
    itemH = menuFont->ascent + menuFont->descent + 10;

    if (!cfg.tabLabel[0]) gethostname(cfg.tabLabel, sizeof cfg.tabLabel - 1);
    if (cfg.tabLabel[0] == ' ' && !cfg.tabLabel[1]) cfg.tabLabel[0] = '\0';
    if (cfg.tabLength <= 0)	/* the button, the label, a little room */
	cfg.tabLength = notchHi() + 8 +
	    (cfg.tabLabel[0] ? textWidth(barFont, cfg.tabLabel) + 10 : 0);

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = onSignal;
    sigaction(SIGHUP, &sa, 0);
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, 0);		/* nmcli may exit before reading */
    sa.sa_flags = SA_NOCLDWAIT;
    sigaction(SIGCHLD, &sa, 0);

    checkCommands();
    if (cfg.tray && !onlyOutput && !trayStart(drawBar, openTrayMenu))
	fprintf(stderr, EXENAME ": no session bus: no tray\n");
    tick(1);
    outputsChanged();

    while (!gotTerm && !gotHup) {
	struct pollfd fds[4];
	struct timeval now;
	int n = 0, conn = -1, keys = -1, bus = -1, r, wait, t;

	while (wl_display_prepare_read(display) != 0)
	    if (wl_display_dispatch_pending(display) < 0) goto gone;
	if (wl_display_flush(display) < 0 && errno != EAGAIN) {
	    wl_display_cancel_read(display);
	    break;
	}
	fds[n].fd = wl_display_get_fd(display);
	fds[n++].events = POLLIN;
	if (connFd >= 0) { conn = n; fds[n].fd = connFd; fds[n++].events = POLLIN; }
	if (keyFd >= 0) { keys = n; fds[n].fd = keyFd; fds[n++].events = POLLIN; }
	if (trayFd() >= 0) {
	    bus = n;
	    fds[n].fd = trayFd();
	    fds[n++].events = (short)trayEvents();
	}
	/* wake on the next second, for the clock */
	gettimeofday(&now, 0);
	wait = (int)((1000000 - now.tv_usec) / 1000) + 1;
	if ((t = trayTimeout()) >= 0 && t < wait) wait = t;
	r = poll(fds, (nfds_t)n, wait);
	if (r > 0 && (fds[0].revents & POLLIN)) {
	    if (wl_display_read_events(display) < 0) break;
	} else {
	    wl_display_cancel_read(display);
	}
	if (r > 0 && (fds[0].revents & (POLLERR | POLLHUP))) break;
	if (wl_display_dispatch_pending(display) < 0) break;
	if (r > 0 && conn >= 0 && (fds[conn].revents & POLLIN)) connectDone();
	if (r > 0 && keys >= 0 && (fds[keys].revents & POLLIN)) keysRead();
	if (bus >= 0) trayDispatch();
	if (gotUsr) { gotUsr = 0; dump(getenv("WM2TJ_BAR_DUMP")); }

	gettimeofday(&now, 0);
	if (now.tv_sec != lastTick) {
	    lastTick = now.tv_sec;
	    tick(++count % 5 == 0);
	    drawBar();
	}
    }
gone:
    trayStop();
    for (i = 0; i < nOuts; ++i) if (outs[i].copy > 0) kill(outs[i].copy, SIGTERM);
    closeMenus(0);
    hideTip();
    surfDestroy(&barSurf);
    if (keyPath[0]) unlink(keyPath);
    wl_display_flush(display);
    wl_display_disconnect(display);
    if (gotHup && !gotTerm) {
	/* reload: start again with the new configuration */
	execvp(argv[0], argv);	/* the binary may have been replaced */
	execv("/proc/self/exe", argv);
	return 1;
    }
    return 0;
}
