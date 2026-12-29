/*
 * tray.c — the system tray of wm2tj-bar-wl
 *
 * The StatusNotifierItem protocol: programs put an object on the session bus
 * and tell org.kde.StatusNotifierWatcher about it.  Nobody else is that
 * watcher under wm2tj-wl, so the bar is, and shows what registers.  Menus
 * come from the programs as data (com.canonical.dbusmenu) and are drawn by
 * the bar like its own.
 *
 * What a program sends is not trusted: sizes, counts and depths are limited.
 *
 * Copyright (c) 2026 tetsu. MIT licence, see ../../bar/COPYING.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <librsvg/rsvg.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <systemd/sd-bus.h>
#include <time.h>

#include "tray.h"

#define WATCHER   "org.kde.StatusNotifierWatcher"
#define WATCHPATH "/StatusNotifierWatcher"
#define ITEM      "org.kde.StatusNotifierItem"
#define MENU      "com.canonical.dbusmenu"
#define MAXITEMS  32
#define MAXPIX    512		/* pixels across */
#define MAXROWS   300		/* of one menu, submenus included */
#define MAXDEPTH  6

typedef struct {
    char *bus, *path, *reg;	/* reg: as listed by the watcher */
    char *owner;		/* its unique name: signals come from there */
    unsigned serial;		/* which item a late answer is for */
    char *id, *title, *tip, *status, *icon, *attIcon, *themePath, *menu;
    int isMenu, ready;
    cairo_surface_t *pix, *attPix;	/* the largest it sent */
    cairo_surface_t *img;	/* drawn last, at imgSize */
    int imgSize;
    sd_bus_slot *signals;
} Item;

static sd_bus *bus;
static Item items[MAXITEMS];
static int nItems;
static unsigned lastSerial;
static void (*onChange)(void), (*onMenu)(int);

static TrayNode menuRoot;
static unsigned menuItem;	/* the serial of the icon it belongs to */
static char *menuBus, *menuPath;
static int nRows;

static void setS(char **dst, const char *s)
{
    char *n = s && *s ? strndup(s, 1024) : 0;
    free(*dst);
    *dst = n;
}

static Item *bySerial(unsigned serial)
{
    int i;
    for (i = 0; i < nItems; ++i) if (items[i].serial == serial) return &items[i];
    return 0;
}

static void dropImage(Item *t)
{
    if (t->img) cairo_surface_destroy(t->img);
    t->img = 0;
}

/* ---- reading an item ---- */

/* a(iiay): keep the largest picture. ARGB32 in network byte order. */
static cairo_surface_t *readPixmaps(sd_bus_message *m)
{
    cairo_surface_t *best = 0;
    int bestW = 0;

    if (sd_bus_message_enter_container(m, 'a', "(iiay)") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'r', "iiay") > 0) {
	int32_t w = 0, h = 0;
	const void *data = 0;
	size_t n = 0;

	if (sd_bus_message_read(m, "ii", &w, &h) < 0 ||
	    sd_bus_message_read_array(m, 'y', &data, &n) < 0) break;
	if (w > bestW && w <= MAXPIX && h > 0 && h <= MAXPIX && n >= (size_t)w * h * 4) {
	    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	    unsigned char *px = cairo_image_surface_get_data(s);
	    int stride = cairo_image_surface_get_stride(s), x, y;
	    const unsigned char *p = data;

	    if (!px) { cairo_surface_destroy(s); break; }
	    for (y = 0; y < h; ++y) {
		uint32_t *row = (uint32_t *)(void *)(px + y * stride);
		for (x = 0; x < w; ++x, p += 4) {
		    uint32_t a = p[0];		/* cairo wants it premultiplied */
		    row[x] = a << 24 | (p[1] * a / 255) << 16 | (p[2] * a / 255) << 8 |
			(p[3] * a / 255);
		}
	    }
	    cairo_surface_mark_dirty(s);
	    if (best) cairo_surface_destroy(best);
	    best = s;
	    bestW = w;
	}
	sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return best;
}

static void readTip(sd_bus_message *m, Item *t)	/* (sa(iiay)ss) */
{
    const char *icon, *title = 0;
    cairo_surface_t *s;

    if (sd_bus_message_enter_container(m, 'r', "sa(iiay)ss") < 0) return;
    if (sd_bus_message_read(m, "s", &icon) >= 0) {
	if ((s = readPixmaps(m))) cairo_surface_destroy(s);
	if (sd_bus_message_read(m, "s", &title) >= 0) setS(&t->tip, title);
	sd_bus_message_skip(m, "s");
    }
    sd_bus_message_exit_container(m);
}

/* one a{sv} entry's value; anything of another type than expected is skipped */
static void readProperty(sd_bus_message *m, Item *t, const char *key)
{
    static const struct { const char *key; size_t at; } strings[] = {
	{ "Id", offsetof(Item, id) }, { "Title", offsetof(Item, title) },
	{ "Status", offsetof(Item, status) }, { "IconName", offsetof(Item, icon) },
	{ "AttentionIconName", offsetof(Item, attIcon) },
	{ "IconThemePath", offsetof(Item, themePath) }, { "Menu", offsetof(Item, menu) },
    };
    const char *type = 0, *s;
    char kind;
    size_t i;
    int b;

    if (sd_bus_message_peek_type(m, &kind, &type) <= 0 || kind != 'v' || !type) {
	sd_bus_message_skip(m, "v");
	return;
    }
    for (i = 0; i < sizeof strings / sizeof *strings; ++i)
	if (!strcmp(key, strings[i].key) && (!strcmp(type, "s") || !strcmp(type, "o"))) {
	    if (sd_bus_message_read(m, "v", type, &s) >= 0)
		setS((char **)(void *)((char *)t + strings[i].at), s);
	    return;
	}
    if (!strcmp(key, "ItemIsMenu") && !strcmp(type, "b")) {
	if (sd_bus_message_read(m, "v", "b", &b) >= 0) t->isMenu = b;
    } else if ((!strcmp(key, "IconPixmap") || !strcmp(key, "AttentionIconPixmap")) &&
	       !strcmp(type, "a(iiay)")) {
	cairo_surface_t **p = *key == 'I' ? &t->pix : &t->attPix;
	sd_bus_message_enter_container(m, 'v', type);
	if (*p) cairo_surface_destroy(*p);
	*p = readPixmaps(m);
	sd_bus_message_exit_container(m);
    } else if (!strcmp(key, "ToolTip") && !strcmp(type, "(sa(iiay)ss)")) {
	sd_bus_message_enter_container(m, 'v', type);
	readTip(m, t);
	sd_bus_message_exit_container(m);
    } else {
	sd_bus_message_skip(m, "v");
    }
}

static int gotProperties(sd_bus_message *m, void *data, sd_bus_error *e)
{
    Item *t = bySerial((unsigned)(uintptr_t)data);
    const char *key;

    (void)e;
    if (!t || sd_bus_message_is_method_error(m, 0)) return 0;
    setS(&t->owner, sd_bus_message_get_sender(m));
    if (sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
	if (sd_bus_message_read(m, "s", &key) < 0) break;
	readProperty(m, t, key);
	if (sd_bus_message_exit_container(m) < 0) break;
    }
    t->ready = 1;
    dropImage(t);
    onChange();
    return 0;
}

static void refresh(Item *t)
{
    sd_bus_call_method_async(bus, 0, t->bus, t->path, "org.freedesktop.DBus.Properties",
			     "GetAll", gotProperties, (void *)(uintptr_t)t->serial, "s", ITEM);
}

/* NewIcon, NewStatus and so on, or PropertiesChanged: ask for all of it */
static int itemSignal(sd_bus_message *m, void *data, sd_bus_error *e)
{
    Item *t = bySerial((unsigned)(uintptr_t)data);
    (void)m; (void)e;
    if (t) refresh(t);
    return 0;
}

/* ---- the watcher ---- */

static void freeItem(Item *t)
{
    sd_bus_slot_unref(t->signals);
    free(t->bus); free(t->path); free(t->reg); free(t->owner);
    free(t->id); free(t->title); free(t->tip); free(t->status);
    free(t->icon); free(t->attIcon); free(t->themePath); free(t->menu);
    if (t->pix) cairo_surface_destroy(t->pix);
    if (t->attPix) cairo_surface_destroy(t->attPix);
    dropImage(t);
}

static void removeItem(int i)
{
    char *reg = items[i].reg;

    items[i].reg = 0;
    freeItem(&items[i]);
    memmove(&items[i], &items[i + 1], (size_t)(nItems - i - 1) * sizeof *items);
    --nItems;
    sd_bus_emit_signal(bus, WATCHPATH, WATCHER, "StatusNotifierItemUnregistered", "s", reg);
    free(reg);
    onChange();
}

static int registerItem(sd_bus_message *m, void *data, sd_bus_error *e)
{
    const char *arg, *name, *path = "/StatusNotifierItem";
    char match[768];
    Item *t;
    int i;

    (void)data;
    if (sd_bus_message_read(m, "s", &arg) < 0) return -EINVAL;
    name = arg;
    if (*arg == '/') {			/* Ayatana: a path, the sender is meant */
	path = arg;
	name = sd_bus_message_get_sender(m);
    }
    if (!name || !sd_bus_service_name_is_valid(name) || !sd_bus_object_path_is_valid(path))
	return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "not a bus name or path");
    for (i = 0; i < nItems; ++i)
	if (!strcmp(items[i].bus, name) && !strcmp(items[i].path, path)) {
	    refresh(&items[i]);
	    return sd_bus_reply_method_return(m, "");
	}
    if (nItems >= MAXITEMS)
	return sd_bus_error_set(e, SD_BUS_ERROR_LIMITS_EXCEEDED, "the tray is full");

    t = &items[nItems++];
    memset(t, 0, sizeof *t);
    t->serial = ++lastSerial;
    t->bus = strdup(name);
    t->path = strdup(path);
    setS(&t->owner, sd_bus_message_get_sender(m));
    if (asprintf(&t->reg, "%s%s", name, path) < 0) t->reg = strdup(name);
    snprintf(match, sizeof match, "type='signal',sender='%s',path='%s'", name, path);
    sd_bus_add_match_async(bus, &t->signals, match, itemSignal, 0,
			   (void *)(uintptr_t)t->serial);
    refresh(t);
    sd_bus_emit_signal(bus, WATCHPATH, WATCHER, "StatusNotifierItemRegistered", "s", t->reg);
    return sd_bus_reply_method_return(m, "");
}

static int registerHost(sd_bus_message *m, void *data, sd_bus_error *e)
{
    (void)data; (void)e;
    return sd_bus_reply_method_return(m, "");
}

static int propItems(sd_bus *b, const char *path, const char *iface, const char *prop,
		     sd_bus_message *reply, void *data, sd_bus_error *e)
{
    int i;
    (void)b; (void)path; (void)iface; (void)prop; (void)data; (void)e;
    sd_bus_message_open_container(reply, 'a', "s");
    for (i = 0; i < nItems; ++i) sd_bus_message_append(reply, "s", items[i].reg);
    return sd_bus_message_close_container(reply);
}

static int propHost(sd_bus *b, const char *path, const char *iface, const char *prop,
		    sd_bus_message *reply, void *data, sd_bus_error *e)
{
    (void)b; (void)path; (void)iface; (void)prop; (void)data; (void)e;
    return sd_bus_message_append(reply, "b", 1);
}

static int propVersion(sd_bus *b, const char *path, const char *iface, const char *prop,
		       sd_bus_message *reply, void *data, sd_bus_error *e)
{
    (void)b; (void)path; (void)iface; (void)prop; (void)data; (void)e;
    return sd_bus_message_append(reply, "i", 0);
}

static const sd_bus_vtable watcherTable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("RegisterStatusNotifierItem", "s", "", registerItem, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RegisterStatusNotifierHost", "s", "", registerHost, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_PROPERTY("RegisteredStatusNotifierItems", "as", propItems, 0, 0),
    SD_BUS_PROPERTY("IsStatusNotifierHostRegistered", "b", propHost, 0, 0),
    SD_BUS_PROPERTY("ProtocolVersion", "i", propVersion, 0, 0),
    SD_BUS_SIGNAL("StatusNotifierItemRegistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierItemUnregistered", "s", 0),
    SD_BUS_SIGNAL("StatusNotifierHostRegistered", "", 0),
    SD_BUS_VTABLE_END
};

/* a program left the bus: its icons go */
static int nameChanged(sd_bus_message *m, void *data, sd_bus_error *e)
{
    const char *name, *was, *now;
    int i;

    (void)data; (void)e;
    if (sd_bus_message_read(m, "sss", &name, &was, &now) < 0 || *now) return 0;
    for (i = nItems - 1; i >= 0; --i)
	if (!strcmp(items[i].bus, name) || (items[i].owner && !strcmp(items[i].owner, name)))
	    removeItem(i);
    return 0;
}

static int nameAnswer(sd_bus_message *m, void *data, sd_bus_error *e)
{
    uint32_t r = 0;
    (void)data; (void)e;
    if (!sd_bus_message_is_method_error(m, 0) && sd_bus_message_read(m, "u", &r) >= 0 && r == 2)
	fprintf(stderr, "wm2tj-bar-wl: another system tray is running, waiting for it to go\n");
    if (r == 1)
	sd_bus_emit_signal(bus, WATCHPATH, WATCHER, "StatusNotifierHostRegistered", "");
    return 0;
}

int trayStart(void (*changed)(void), void (*menuReady)(int))
{
    onChange = changed;
    onMenu = menuReady;
    if (sd_bus_open_user(&bus) < 0) {
	bus = 0;
	return 0;
    }
    if (sd_bus_add_object_vtable(bus, 0, WATCHPATH, WATCHER, watcherTable, 0) < 0 ||
	sd_bus_match_signal_async(bus, 0, "org.freedesktop.DBus", "/org/freedesktop/DBus",
				  "org.freedesktop.DBus", "NameOwnerChanged",
				  nameChanged, 0, 0) < 0 ||
	/* in the queue: if another tray has the name, we follow it */
	sd_bus_request_name_async(bus, 0, WATCHER, SD_BUS_NAME_QUEUE, nameAnswer, 0) < 0) {
	trayStop();
	return 0;
    }
    return 1;
}

static void freeKids(TrayNode *n)
{
    int i;
    for (i = 0; i < n->nKids; ++i) {
	freeKids(&n->kids[i]);
	free(n->kids[i].label);
    }
    free(n->kids);
    n->kids = 0;
    n->nKids = 0;
}

void trayStop(void)
{
    if (!bus) return;
    while (nItems) freeItem(&items[--nItems]);
    freeKids(&menuRoot);
    /* the programs see the watcher go, and register again with the next */
    sd_bus_flush_close_unref(bus);
    bus = 0;
}

int trayFd(void)     { return bus ? sd_bus_get_fd(bus) : -1; }

int trayEvents(void)
{
    int e = bus ? sd_bus_get_events(bus) : 0;
    return e < 0 ? 0 : e;
}

int trayTimeout(void)
{
    uint64_t at;
    struct timespec ts;
    int64_t left;

    if (!bus || sd_bus_get_timeout(bus, &at) <= 0 || at == UINT64_MAX) return -1;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    left = (int64_t)at / 1000 - (ts.tv_sec * 1000LL + ts.tv_nsec / 1000000);
    return left < 0 ? 0 : left > 1000 ? 1000 : (int)left;
}

void trayDispatch(void)
{
    int r;
    if (!bus) return;
    while ((r = sd_bus_process(bus, 0)) > 0) ;
    if (r < 0) {			/* the bus has gone: no tray any more */
	trayStop();
	onChange();
    }
}

/* ---- pictures ---- */

/* the icon theme of GTK's settings, once; then the usual ones */
static const char *themeName(void)
{
    static char name[128];
    static int done;
    static const char *const files[] = { "gtk-4.0/settings.ini", "gtk-3.0/settings.ini" };
    const char *base = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char path[PATH_MAX], line[256];
    size_t i;

    if (done) return name;
    done = 1;
    for (i = 0; i < 2 && !name[0]; ++i) {
	FILE *f;
	if (base && *base) snprintf(path, sizeof path, "%s/%s", base, files[i]);
	else snprintf(path, sizeof path, "%s/.config/%s", home ? home : "", files[i]);
	if (!(f = fopen(path, "r"))) continue;
	while (fgets(line, sizeof line, f))
	    if (sscanf(line, " gtk-icon-theme-name = %127[^\n]", name) == 1) break;
	fclose(f);
    }
    if (strchr(name, '/')) name[0] = '\0';
    return name;
}

typedef struct { const char *name; int want, score; char path[PATH_MAX]; } Search;

/* look for name.svg / name.png under dir. The size is a number somewhere in
   the path (48x48, 22, scalable); the nearest one that is not smaller wins. */
static void searchDir(Search *s, const char *dir, int size, int depth)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    size_t n = strlen(s->name);

    if (!d) return;
    while ((e = readdir(d))) {
	char path[PATH_MAX];
	const char *ext;
	int score;

	if (e->d_name[0] == '.' ||
	    snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
	if (!strncmp(e->d_name, s->name, n) && *(ext = e->d_name + n) == '.' &&
	    (!strcmp(ext, ".svg") || !strcmp(ext, ".png"))) {
	    score = !strcmp(ext, ".svg") ? 900 : size >= s->want ? 1000 - (size - s->want) :
		size ? 500 - (s->want - size) : 400;
	    if (score > s->score) {
		s->score = score;
		snprintf(s->path, sizeof s->path, "%s", path);
	    }
	} else if (depth > 0 && !strchr(e->d_name, '.') &&
		   (e->d_type == DT_DIR || e->d_type == DT_LNK || e->d_type == DT_UNKNOWN)) {
	    int k = atoi(e->d_name);
	    if (strchr(e->d_name, '@')) continue;	/* 24x24@2x and the like */
	    searchDir(s, path, k > 0 ? k : size, depth - 1);
	}
    }
    closedir(d);
}

static int findIcon(const char *name, const char *themePath, int size, char *out, size_t n)
{
    const char *themes[] = { themeName(), "hicolor", "Adwaita", "breeze", "Papirus",
			     "AdwaitaLegacy", "gnome" };
    const char *home = getenv("HOME"), *dirs = getenv("XDG_DATA_DIRS");
    char bases[8][PATH_MAX];
    int nBases = 0, i;
    size_t k;
    Search s = { .name = name, .want = size };

    if (*name == '/') {
	snprintf(out, n, "%s", name);
	return 1;
    }
    if (strchr(name, '/')) return 0;
    if (themePath) searchDir(&s, themePath, 0, 4);
    if (home) snprintf(bases[nBases++], PATH_MAX, "%s/.local/share", home);
    if (!dirs || !*dirs) dirs = "/usr/local/share:/usr/share";
    while (*dirs && nBases < 8) {
	size_t len = strcspn(dirs, ":");
	if (len) snprintf(bases[nBases++], PATH_MAX, "%.*s", (int)len, dirs);
	dirs += len + (dirs[len] == ':');
    }
    for (k = 0; k < sizeof themes / sizeof *themes && !s.score; ++k)
	for (i = 0; i < nBases && *themes[k]; ++i) {
	    char dir[PATH_MAX + 160];
	    if (snprintf(dir, sizeof dir, "%s/icons/%s", bases[i], themes[k]) < (int)sizeof dir)
		searchDir(&s, dir, 0, 3);
	}
    for (i = 0; i < nBases && !s.score; ++i) {
	char dir[PATH_MAX + 16];
	if (snprintf(dir, sizeof dir, "%s/pixmaps", bases[i]) < (int)sizeof dir)
	    searchDir(&s, dir, 0, 0);
    }
    if (!s.score) return 0;
    snprintf(out, n, "%s", s.path);
    return 1;
}

static cairo_surface_t *loadFile(const char *path, int size)
{
    size_t n = strlen(path);
    cairo_surface_t *s = 0;

    if (n > 4 && !strcasecmp(path + n - 4, ".svg")) {
	RsvgHandle *h = rsvg_handle_new_from_file(path, 0);
	RsvgRectangle box = { 0, 0, size, size };
	cairo_t *cr;
	if (!h) return 0;
	s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
	cr = cairo_create(s);
	rsvg_handle_render_document(h, cr, &box, 0);
	cairo_destroy(cr);
	g_object_unref(h);
	return s;
    }
    s = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
	cairo_surface_destroy(s);
	return 0;
    }
    return s;
}

cairo_surface_t *trayImage(int i, int size, const double *rgb)
{
    Item *t = &items[i];
    int attention = t->status && !strcmp(t->status, "NeedsAttention");
    const char *name = attention && t->attIcon ? t->attIcon : t->icon;
    cairo_surface_t *pix = attention && t->attPix ? t->attPix : t->pix;
    cairo_surface_t *src = 0;
    char path[PATH_MAX];
    cairo_t *cr;
    size_t n;

    if (t->img && t->imgSize == size) return t->img;
    dropImage(t);
    t->imgSize = size;
    t->img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    if (name && findIcon(name, t->themePath, size, path, sizeof path))
	src = loadFile(path, size);
    if (!src && pix) src = cairo_surface_reference(pix);
    if (!src && findIcon("application-x-executable", 0, size, path, sizeof path))
	src = loadFile(path, size);		/* something to click on, at least */
    if (!src) return t->img;

    cr = cairo_create(t->img);
    {
	double w = cairo_image_surface_get_width(src), h = cairo_image_surface_get_height(src);
	double k = size / (w > h ? w : h);
	cairo_translate(cr, (size - w * k) / 2, (size - h * k) / 2);
	cairo_scale(cr, k, k);
    }
    n = name ? strlen(name) : 0;
    if (n > 9 && !strcmp(name + n - 9, "-symbolic")) {
	/* made to be drawn in the colour of the text around it */
	cairo_set_source_rgb(cr, rgb[0], rgb[1], rgb[2]);
	cairo_mask_surface(cr, src, 0, 0);
    } else {
	cairo_set_source_surface(cr, src, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    return t->img;
}

int trayCount(void) { return nItems; }
unsigned traySerial(int i) { return items[i].serial; }
int trayBySerial(unsigned serial)
{
    Item *t = bySerial(serial);
    return t ? (int)(t - items) : -1;
}
const char *trayId(int i) { return items[i].id ? items[i].id : ""; }
const char *trayTip(int i)
{
    Item *t = &items[i];
    return t->tip ? t->tip : t->title ? t->title : t->id ? t->id : "";
}
int trayShown(int i)
{
    return items[i].ready && !(items[i].status && !strcmp(items[i].status, "Passive"));
}

/* ---- clicks ---- */

static int hasMenu(const Item *t)
{
    return t->menu && *t->menu == '/' && t->menu[1] && strcmp(t->menu, "/NO_DBUSMENU");
}

typedef struct { unsigned serial; int x, y; } Click;

/* "Activate" is not known to programs that are all menu */
static int activated(sd_bus_message *m, void *data, sd_bus_error *e)
{
    Click *c = data;
    int i;

    (void)e;
    if (sd_bus_message_is_method_error(m, SD_BUS_ERROR_UNKNOWN_METHOD) ||
	sd_bus_message_is_method_error(m, SD_BUS_ERROR_NOT_SUPPORTED))
	for (i = 0; i < nItems; ++i)
	    if (items[i].serial == c->serial && hasMenu(&items[i])) trayAskMenu(i, c->x, c->y);
    free(c);
    return 0;
}

void trayActivate(int i, int x, int y, const char *token)
{
    Item *t = &items[i];
    Click *c;

    if (t->isMenu && hasMenu(t)) {
	trayAskMenu(i, x, y);
	return;
    }
    if (token)
	sd_bus_call_method_async(bus, 0, t->bus, t->path, ITEM, "ProvideXdgActivationToken",
				 0, 0, "s", token);
    if (!(c = malloc(sizeof *c))) return;
    c->serial = t->serial;
    c->x = x;
    c->y = y;
    if (sd_bus_call_method_async(bus, 0, t->bus, t->path, ITEM, "Activate",
				 activated, c, "ii", x, y) < 0) free(c);
}

void traySecondary(int i, int x, int y)
{
    sd_bus_call_method_async(bus, 0, items[i].bus, items[i].path, ITEM, "SecondaryActivate",
			     0, 0, "ii", x, y);
}

void trayScroll(int i, int delta)
{
    sd_bus_call_method_async(bus, 0, items[i].bus, items[i].path, ITEM, "Scroll",
			     0, 0, "is", delta, "vertical");
}

/* ---- menus ---- */

/* "_Quit" is Quit with a mnemonic, "a__b" is a_b */
static char *plainLabel(const char *s)
{
    char *out = strndup(s, 200), *w, *r;
    size_t n;

    if (!out) return 0;
    for (w = r = out; *r; ++r) {
	if (*r == '_' && !*++r) break;
	*w++ = *r == '\n' || *r == '\t' ? ' ' : *r;
    }
    *w = '\0';
    n = strlen(out);			/* not in the middle of a character */
    while (n && ((unsigned char)out[n - 1] & 0xc0) == 0x80 && strlen(s) > 200) out[--n] = '\0';
    if (n && strlen(s) > 200 && ((unsigned char)out[n - 1] & 0x80)) out[n - 1] = '\0';
    return out;
}

/* (ia{sv}av) into n; returns 0 if the row is not to be shown, -1 on nonsense */
static int readNode(sd_bus_message *m, TrayNode *n, int depth)
{
    int visible = 1, radio = 0, state = 0, r;

    memset(n, 0, sizeof *n);
    n->enabled = 1;
    if (sd_bus_message_enter_container(m, 'r', "ia{sv}av") <= 0 ||
	sd_bus_message_read(m, "i", &n->id) < 0 ||
	sd_bus_message_enter_container(m, 'a', "{sv}") < 0) return -1;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
	const char *key, *type = 0, *s;
	char kind;
	int v;

	if (sd_bus_message_read(m, "s", &key) < 0 ||
	    sd_bus_message_peek_type(m, &kind, &type) <= 0) return -1;
	if (type && !strcmp(type, "s") && sd_bus_message_read(m, "v", "s", &s) >= 0) {
	    if (!strcmp(key, "label")) { free(n->label); n->label = plainLabel(s); }
	    else if (!strcmp(key, "type")) n->separator = !strcmp(s, "separator");
	    else if (!strcmp(key, "toggle-type")) radio = *s != '\0';
	    else if (!strcmp(key, "children-display")) n->submenu = !strcmp(s, "submenu");
	} else if (type && (!strcmp(type, "b") || !strcmp(type, "i")) &&
		   sd_bus_message_read(m, "v", type, &v) >= 0) {
	    if (!strcmp(key, "enabled")) n->enabled = v;
	    else if (!strcmp(key, "visible")) visible = v;
	    else if (!strcmp(key, "toggle-state")) state = v;
	} else {
	    sd_bus_message_skip(m, "v");
	}
	if (sd_bus_message_exit_container(m) < 0) return -1;
    }
    if (radio) n->toggle = state == 1 ? 2 : 1;
    if (sd_bus_message_exit_container(m) < 0 ||
	sd_bus_message_enter_container(m, 'a', "v") < 0) return -1;
    while ((r = sd_bus_message_at_end(m, 0)) == 0) {
	TrayNode kid, *more;
	int show;

	if (depth >= MAXDEPTH || nRows >= MAXROWS) {
	    if (sd_bus_message_skip(m, "v") < 0) return -1;
	    continue;
	}
	if (sd_bus_message_enter_container(m, 'v', "(ia{sv}av)") <= 0) return -1;
	show = readNode(m, &kid, depth + 1);
	if (show > 0 && (more = realloc(n->kids, (size_t)(n->nKids + 1) * sizeof *more))) {
	    n->kids = more;
	    n->kids[n->nKids++] = kid;
	    ++nRows;
	} else {
	    freeKids(&kid);
	    free(kid.label);
	    if (show < 0) return -1;
	}
	if (sd_bus_message_exit_container(m) < 0) return -1;
    }
    if (r < 0 || sd_bus_message_exit_container(m) < 0 ||
	sd_bus_message_exit_container(m) < 0) return -1;
    return visible;
}

static TrayNode *findNode(TrayNode *n, int id)
{
    int i;
    TrayNode *f;
    if (n->id == id) return n;
    for (i = 0; i < n->nKids; ++i) if ((f = findNode(&n->kids[i], id))) return f;
    return 0;
}

const TrayNode *trayMenu(void)     { return &menuRoot; }
const TrayNode *trayNode(int id)   { return findNode(&menuRoot, id); }

static int gotLayout(sd_bus_message *m, void *data, sd_bus_error *e)
{
    unsigned serial = (unsigned)(uintptr_t)data;
    uint32_t revision;
    TrayNode n;
    int i;

    (void)e;
    if (serial != menuItem || sd_bus_message_is_method_error(m, 0) ||
	sd_bus_message_read(m, "u", &revision) < 0) return 0;
    nRows = 0;
    if (readNode(m, &n, 0) < 0) {
	freeKids(&n);
	free(n.label);
	return 0;
    }
    freeKids(&menuRoot);
    free(n.label);
    n.label = 0;
    menuRoot = n;
    for (i = 0; i < nItems; ++i)
	if (items[i].serial == serial && menuRoot.nKids) onMenu(i);
    return 0;
}

/* the program has had its chance to bring the menu up to date */
static int aboutToShow(sd_bus_message *m, void *data, sd_bus_error *e)
{
    (void)m; (void)e;
    if ((unsigned)(uintptr_t)data == menuItem)
	sd_bus_call_method_async(bus, 0, menuBus, menuPath, MENU, "GetLayout",
				 gotLayout, data, "iias", 0, -1, 0);
    return 0;
}

void trayAskMenu(int i, int x, int y)
{
    Item *t = &items[i];

    if (!hasMenu(t)) {			/* it draws one itself, or has none */
	sd_bus_call_method_async(bus, 0, t->bus, t->path, ITEM, "ContextMenu",
				 0, 0, "ii", x, y);
	return;
    }
    menuItem = t->serial;
    setS(&menuBus, t->bus);
    setS(&menuPath, t->menu);
    sd_bus_call_method_async(bus, 0, menuBus, menuPath, MENU, "AboutToShow",
			     aboutToShow, (void *)(uintptr_t)t->serial, "i", 0);
}

/* the one place that waits, and not for long: the submenu opens now */
void trayLoadNode(int id)
{
    TrayNode *at = findNode(&menuRoot, id), n;
    sd_bus_message *m = 0, *reply = 0;
    uint32_t revision;

    if (!at || at->nKids || !bus || !menuBus) return;
    if (sd_bus_message_new_method_call(bus, &m, menuBus, menuPath, MENU, "AboutToShow") >= 0) {
	sd_bus_message_append(m, "i", id);
	sd_bus_call(bus, m, 300000, 0, 0);
    }
    sd_bus_message_unref(m);
    m = 0;
    if (sd_bus_message_new_method_call(bus, &m, menuBus, menuPath, MENU, "GetLayout") >= 0) {
	sd_bus_message_append(m, "iias", id, -1, 0);
	if (sd_bus_call(bus, m, 300000, 0, &reply) >= 0 &&
	    sd_bus_message_read(reply, "u", &revision) >= 0) {
	    if (readNode(reply, &n, 1) >= 0) {
		at->kids = n.kids;
		at->nKids = n.nKids;
	    } else {
		freeKids(&n);
	    }
	    free(n.label);
	}
    }
    sd_bus_message_unref(reply);
    sd_bus_message_unref(m);
}

void trayClicked(int id)
{
    struct timespec ts;

    if (!bus || !menuBus) return;
    clock_gettime(CLOCK_REALTIME, &ts);
    sd_bus_call_method_async(bus, 0, menuBus, menuPath, MENU, "Event", 0, 0,
			     "isvu", id, "clicked", "s", "", (uint32_t)ts.tv_sec);
}
