/*
 * The menu on the background's right button: a search row, the terminal,
 * the programs and folders from ~/.wm2rc, and the windows that are hidden.
 * Folders open beside their row (WindowManager::cascadeMenu in wm/Buttons.C),
 * or with "submenu_style replace" in the menu's place, under a "<- name" row
 * that leads back (WindowManager::menu; no search row then, as there).
 *
 * Under X11 the menu is a set of override-redirect windows with a pointer
 * grab.  Here it is a few buffers on the overlay layer, and while it is up
 * the pointer and the keys simply do not reach the clients.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <xkbcommon/xkbcommon.h>

#include "draw.h"
#include "wm2tj-wl.h"

#define MENU_DEPTH 8            /* folder levels */
#define MENU_BORDER 3           /* outer frame */
#define CASCADE_DELAY 150       /* ms before a hovered folder opens */
#define SEARCH_MAX 20           /* results shown */
#define QUERY_MAX 120           /* bytes of UTF-8 */

enum row_kind {
	K_NEW, K_LEAF, K_SUBMENU, K_HIDDEN, K_CLIENT, K_EXIT, K_SEARCH, K_BACK,
};

struct row {
	enum row_kind kind;
	char *label;
	const struct menu_entry *entry;     /* program and folder rows */
	struct view *view;                  /* window rows */
};

struct level {
	struct row *rows;
	int n;
	int x, y, w, h;                     /* outer position, inner size */
	int min_w;                          /* root: keep the unfiltered width */
	int sel;                            /* highlighted row, or -1 */
	int open;                           /* row whose folder is the next level */
	struct wlr_scene_buffer *buffer;
};

struct menu {
	struct server *server;
	struct level lv[MENU_DEPTH];
	int depth;
	bool search, allow_exit;
	bool replace;                       /* submenu_style replace: one level only */
	const struct menu_entry *folder[MENU_DEPTH];    /* ... and the way to it */
	int folders;
	int ax, ay;                         /* where the menu was asked for */
	char query[QUERY_MAX + 1];
	char preedit[QUERY_MAX + 1];
	struct wlr_box mon;                 /* the menu stays on this monitor */
	int pend_k, pend_row;               /* folder change waiting for the delay */
	struct wl_event_source *timer;
};

static struct {
	PangoFontDescription *font;
	int ascent, eh;                     /* row height */
	float fg[4], bg[4], frame[4], hl[4], hl_text[4], dim[4];
} look;

/* ---- search keys --------------------------------------------------------
 * lowercase letters and digits only, kana as romaji, and spellings folded
 * together (shi/si, chi/ti, tsu/tu, j/zy, f/h, doubled letters) so either
 * way of typing matches */

/* katakana U+30A1..U+30F6 (hiragana is the same 0x60 lower); "" = small kana */
static const char *const kana_romaji[] = {
	"", "a", "", "i", "", "u", "", "e", "", "o",
	"ka", "ga", "ki", "gi", "ku", "gu", "ke", "ge", "ko", "go",
	"sa", "za", "si", "zi", "su", "zu", "se", "ze", "so", "zo",
	"ta", "da", "ti", "di", "", "tu", "du", "te", "de", "to", "do",
	"na", "ni", "nu", "ne", "no",
	"ha", "ba", "pa", "hi", "bi", "pi", "hu", "bu", "pu",
	"he", "be", "pe", "ho", "bo", "po",
	"ma", "mi", "mu", "me", "mo",
	"", "ya", "", "yu", "", "yo",
	"ra", "ri", "ru", "re", "ro",
	"", "wa", "i", "e", "o", "n", "bu", "ka", "ke",
};

static bool is_vowel(char c) {
	return c == 'a' || c == 'i' || c == 'u' || c == 'e' || c == 'o';
}

static void append_kana(char *out, int *len, int sz, unsigned int cp) {
	if (cp >= 0x3041 && cp <= 0x3096) {
		cp += 0x60;                     /* hiragana */
	}
	const char *r = kana_romaji[cp - 0x30A1];
	char small = 0;
	switch (cp) {
	case 0x30A1: small = 'a'; break;
	case 0x30A3: small = 'i'; break;
	case 0x30A5: small = 'u'; break;
	case 0x30A7: small = 'e'; break;
	case 0x30A9: small = 'o'; break;
	case 0x30EE: small = 'a'; break;
	}
	if (cp == 0x30E3 || cp == 0x30E5 || cp == 0x30E7) {
		/* kya: drop the i and go on with ya/yu/yo */
		if (*len >= 2 && out[*len - 1] == 'i' && !is_vowel(out[*len - 2])) {
			--*len;
		}
		r = cp == 0x30E3 ? "ya" : cp == 0x30E5 ? "yu" : "yo";
	} else if (small) {
		/* fa, ti: swap the vowel; "u" + small i becomes wi */
		if (*len >= 1 && is_vowel(out[*len - 1])) {
			if (out[*len - 1] == 'u' && (*len < 2 || is_vowel(out[*len - 2]))) {
				out[*len - 1] = 'w';
			} else {
				--*len;
			}
		}
		if (*len < sz - 1) {
			out[(*len)++] = small;
		}
		return;
	}
	while (*r && *len < sz - 1) {
		out[(*len)++] = *r++;           /* small tsu and the long mark add nothing */
	}
}

static void fold_key(char *s, int sz) {
	static const char *const from[] = { "shi", "chi", "tsu", "ji", "sh", "ch", "j", "f" };
	static const char *const to[]   = { "si",  "ti",  "tu",  "zi", "sy", "ty", "zy", "h" };
	char *buf = malloc(sz);
	for (size_t r = 0; r < sizeof(from) / sizeof(from[0]); ++r) {
		int n = 0, fl = strlen(from[r]), tl = strlen(to[r]);
		for (char *p = s; *p; ) {
			if (!strncmp(p, from[r], fl) && n + tl < sz) {
				memcpy(buf + n, to[r], tl);
				n += tl;
				p += fl;
			} else if (n < sz - 1) {
				buf[n++] = *p++;
			} else {
				break;
			}
		}
		buf[n] = 0;
		strcpy(s, buf);
	}
	free(buf);
	int n = 0;
	for (char *p = s; *p; ++p) {
		if (n == 0 || s[n - 1] != *p) {
			s[n++] = *p;
		}
	}
	s[n] = 0;
}

static void search_key(const char *text, char *out, int sz) {
	int len = 0;
	const unsigned char *p = (const unsigned char *)text;
	while (*p && len < sz - 4) {
		if (*p < 0x80) {
			if (isalnum(*p)) {
				out[len++] = tolower(*p);
			}
			++p;
			continue;
		}
		if ((*p & 0xf0) == 0xe0 && p[1] && p[2]) {
			unsigned int cp = ((p[0] & 0x0f) << 12) | ((p[1] & 0x3f) << 6) |
				(p[2] & 0x3f);
			p += 3;
			if ((cp >= 0x3041 && cp <= 0x3096) || (cp >= 0x30A1 && cp <= 0x30F6)) {
				append_kana(out, &len, sz, cp);
			}
			continue;
		}
		++p;                            /* kanji and the rest have no reading here */
	}
	out[len] = 0;
	fold_key(out, sz);
}

/* ASCII lowercased, the rest (kanji, kana) left as it is */
static void lower_copy(const char *s, char *out, int sz) {
	int n = 0;
	while (*s && n < sz - 1) {
		out[n++] = tolower((unsigned char)*s++);
	}
	out[n] = 0;
}

/* q: the folded key of the query, raw: the query as typed, lowercased;
 * tried on the label, then on the program name from the command */
static bool search_match(const char *label, const char *command,
		const char *q, const char *raw) {
	char key[512];
	lower_copy(label, key, sizeof(key));
	if (*raw && strstr(key, raw)) {
		return true;
	}
	search_key(label, key, 256);
	if (*q && strstr(key, q)) {
		return true;
	}
	if (!command) {
		return false;
	}
	const char *s = command, *e;
	while (*s == ' ') {
		++s;
	}
	for (e = s; *e && *e != ' '; ++e) {
		if (*e == '/') {
			s = e + 1;
		}
	}
	int n = e - s < 255 ? e - s : 255;
	char word[256];
	memcpy(word, s, n);
	word[n] = 0;
	search_key(word, key, 256);
	return *q && strstr(key, q) != NULL;
}

/* ---- rows -------------------------------------------------------------- */

static void add_row(struct level *l, enum row_kind kind, const char *label,
		const struct menu_entry *entry, struct view *view) {
	l->rows = realloc(l->rows, (l->n + 1) * sizeof(*l->rows));
	struct row *row = &l->rows[l->n++];
	row->kind = kind;
	row->entry = entry;
	row->view = view;
	if (kind == K_SUBMENU) {
		/* a prefix already marks it as a folder, so no trailing ">" */
		size_t sz = strlen(config.submenu_prefix) + strlen(label) + 8;
		row->label = malloc(sz);
		snprintf(row->label, sz, *config.submenu_prefix ? "%s%s" : "%s%s  >",
			config.submenu_prefix, label);
	} else {
		row->label = strdup(label ? label : "");
	}
}

static void free_rows(struct level *l) {
	for (int i = 0; i < l->n; ++i) {
		free(l->rows[i].label);
	}
	free(l->rows);
	l->rows = NULL;
	l->n = 0;
	l->sel = l->open = -1;
}

static void fill_level(struct level *l, const struct menu_entry *items, int count) {
	free_rows(l);
	l->min_w = 0;
	for (int i = 0; i < count; ++i) {
		add_row(l, items[i].child_count > 0 ? K_SUBMENU : K_LEAF,
			items[i].label, &items[i], NULL);
	}
}

static void search_entries(struct level *l, const struct menu_entry *items,
		int count, const char *q, const char *raw) {
	for (int i = 0; i < count && l->n < SEARCH_MAX + 1; ++i) {
		const struct menu_entry *m = &items[i];
		if (m->child_count > 0) {
			search_entries(l, m->children, m->child_count, q, raw);
			continue;
		}
		if (!search_match(m->label, m->command, q, raw)) {
			continue;
		}
		bool dup = false;               /* the same program is often in two folders */
		for (int j = 0; j < l->n && !dup; ++j) {
			dup = l->rows[j].kind == K_LEAF && l->rows[j].entry &&
				!strcmp(l->rows[j].entry->label, m->label) &&
				!strcmp(l->rows[j].entry->command, m->command);
		}
		if (!dup) {
			add_row(l, K_LEAF, m->label, m, NULL);
		}
	}
}

/* submenu_style replace: a folder's rows, the way back first */
static void build_folder(struct menu *menu) {
	const struct menu_entry *folder = menu->folder[menu->folders - 1];
	struct level *r = &menu->lv[0];
	fill_level(r, folder->children, folder->child_count);
	size_t sz = strlen(folder->label) + 4;
	char *back = malloc(sz);
	snprintf(back, sz, "<- %s", folder->label);
	add_row(r, K_BACK, back, NULL, NULL);
	free(back);
	struct row row = r->rows[r->n - 1];
	memmove(r->rows + 1, r->rows, (r->n - 1) * sizeof(row));
	r->rows[0] = row;
}

static const char *window_label(struct view *view) {
	const char *title = view_title(view);
	return title && *title ? title : "incognito";
}

/* the root level: search row, the terminal, the menu from ~/.wm2rc, windows,
 * Exit; or, with a query, the programs and windows that match it */
static void build_root(struct menu *menu) {
	struct server *server = menu->server;
	struct level *r = &menu->lv[0];
	free_rows(r);
	if (menu->search) {
		add_row(r, K_SEARCH, menu->query, NULL, NULL);
	}

	char q[QUERY_MAX * 2 + 8] = "", raw[QUERY_MAX + 1] = "";
	bool filter = *menu->query;
	if (filter) {
		search_key(menu->query, q, sizeof(q));
		lower_copy(menu->query, raw, sizeof(raw));
		search_entries(r, config.menu, config.menu_count, q, raw);
	} else {
		/* "new_label none" hides the built-in terminal row */
		if (*config.new_label && strcmp(config.new_label, "none")) {
			add_row(r, K_NEW, config.new_label, NULL, NULL);
		}
		for (int i = 0; i < config.menu_count; ++i) {
			const struct menu_entry *m = &config.menu[i];
			add_row(r, m->child_count > 0 ? K_SUBMENU : K_LEAF, m->label, m, NULL);
		}
	}

	struct view *view;
	wl_list_for_each(view, &server->hidden, link) {
		if ((!filter || search_match(window_label(view), NULL, q, raw)) &&
				(!filter || r->n < SEARCH_MAX + 1)) {
			add_row(r, K_HIDDEN, window_label(view), NULL, view);
		}
	}
	if (config.everything_on_root) {
		wl_list_for_each(view, &server->views, link) {
			if ((!filter || search_match(window_label(view), NULL, q, raw)) &&
					(!filter || r->n < SEARCH_MAX + 1)) {
				add_row(r, K_CLIENT, window_label(view), NULL, view);
			}
		}
	}
	if (!filter && menu->allow_exit) {
		add_row(r, K_EXIT, "[Exit wm2tj]", NULL, NULL);
	}
}

/* ---- drawing ----------------------------------------------------------- */

static void colour(const char *name, const char *fallback, float rgba[4]) {
	if (!color_parse(name, rgba)) {
		color_parse(fallback, rgba);
	}
}

static float luminance(const float c[4]) {
	return (c[0] * 3 + c[1] * 6 + c[2]) / 10;
}

void menu_init(void) {
	if (look.font) {
		pango_font_description_free(look.font);     /* SIGHUP: again */
	}
	look.font = font_from_xft_name(config.menu_font);
	look.eh = font_height(look.font, &look.ascent) + 4;

	colour(config.menu_foreground, "black", look.fg);
	colour(config.menu_background, "gray80", look.bg);
	color_parse("gray45", look.dim);

	/* menu_borders auto: the outer frame follows the tab colour (the
	 * left_line), falling back to the window borders */
	if (!strcmp(config.menu_borders, "auto")) {
		if (!deco_edge_colour(look.frame)) {
			deco_border_colour(look.frame);
		}
	} else if (!color_parse(config.menu_borders, look.frame)) {
		deco_border_colour(look.frame);
	}

	/* the highlight is the frame colour, with white text if that's dark.
	 * A frame too close to the menu background would not show, so the row
	 * is inverted instead: the menu's foreground behind, its background
	 * for the text. */
	const float *f = look.frame, *b = look.bg;
	float diff = fabsf(f[0] - b[0]) + fabsf(f[1] - b[1]) + fabsf(f[2] - b[2]);
	if (diff < 0.375f && fabsf(luminance(f) - luminance(b)) < 0.1875f) {
		memcpy(look.hl, look.fg, sizeof(look.hl));
		memcpy(look.hl_text, look.bg, sizeof(look.hl_text));
	} else {
		memcpy(look.hl, look.frame, sizeof(look.hl));
		if (luminance(f) < 0.5f) {
			color_parse("white", look.hl_text);
		} else {
			memcpy(look.hl_text, look.fg, sizeof(look.hl_text));
		}
	}
}

static PangoLayout *text_layout(cairo_t *cr, const char *text) {
	PangoLayout *layout = cr ? pango_cairo_create_layout(cr) :
		pango_layout_new(draw_pango_context());
	pango_layout_set_font_description(layout, look.font);
	pango_layout_set_single_paragraph_mode(layout, TRUE);
	pango_layout_set_text(layout, text, -1);
	return layout;
}

static int text_width(const char *text) {
	PangoLayout *layout = text_layout(NULL, text);
	int w, h;
	pango_layout_get_pixel_size(layout, &w, &h);
	g_object_unref(layout);
	return w;
}

/* x: left edge, base: baseline */
static void draw_text(cairo_t *cr, const char *text, int x, int base,
		const float c[4]) {
	PangoLayout *layout = text_layout(cr, text);
	cairo_set_source_rgb(cr, c[0], c[1], c[2]);
	cairo_move_to(cr, x, base - pango_layout_get_baseline(layout) / (double)PANGO_SCALE);
	pango_cairo_show_layout(cr, layout);
	g_object_unref(layout);
}

static void fill(cairo_t *cr, const float c[4], int x, int y, int w, int h) {
	cairo_set_source_rgb(cr, c[0], c[1], c[2]);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
}

/* XDrawRectangle: a 1px outline, w + 1 by h + 1 pixels */
static void outline(cairo_t *cr, const float c[4], int x, int y, int w, int h) {
	cairo_set_source_rgb(cr, c[0], c[1], c[2]);
	cairo_set_line_width(cr, 1);
	cairo_rectangle(cr, x + 0.5, y + 0.5, w, h);
	cairo_stroke(cr);
}

static void size_level(struct level *l) {
	l->w = 10;
	for (int i = 0; i < l->n; ++i) {
		const char *s = l->rows[i].kind == K_SEARCH ? config.search_label :
			l->rows[i].label;
		int w = text_width(s);
		if (w > l->w) {
			l->w = w;
		}
	}
	l->w += 32;
	if (l->w < l->min_w) {
		l->w = l->min_w;
	}
	l->h = look.eh * l->n + 13;
}

static void render_level(struct menu *menu, int k) {
	struct level *l = &menu->lv[k];
	int bw = MENU_BORDER, eh = look.eh;
	struct pix_buffer *buffer = pix_buffer_create_scaled(l->w + 2 * bw, l->h + 2 * bw);
	cairo_t *cr = cairo_create(buffer->surface);
	cairo_scale(cr, deco_scale(), deco_scale());
	cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);

	fill(cr, look.frame, 0, 0, l->w + 2 * bw, l->h + 2 * bw);
	cairo_translate(cr, bw, bw);
	fill(cr, look.bg, 0, 0, l->w, l->h);
	outline(cr, look.fg, 2, 7, l->w - 5, l->h - 10);

	for (int i = 0; i < l->n; ++i) {
		const struct row *row = &l->rows[i];
		int y = i * eh + 9, base = y + look.ascent + 1;
		if (row->kind == K_SEARCH) {
			fill(cr, look.bg, 4, y, l->w - 8, eh);
			outline(cr, look.fg, 5, y + 1, l->w - 11, eh - 3);
			if (*row->label || *menu->preedit) {
				int tw = *row->label ? text_width(row->label) : 0;
				draw_text(cr, row->label, 8, base, look.fg);
				if (*menu->preedit) {
					/* still in the input method's hands: underlined */
					int pw = text_width(menu->preedit);
					draw_text(cr, menu->preedit, 8 + tw, base, look.fg);
					fill(cr, look.fg, 8 + tw, y + eh - 4, pw, 1);
					tw += pw;
				}
				fill(cr, look.fg, 9 + tw, y + 4, 1, eh - 8);
			} else {
				draw_text(cr, config.search_label, 8, base, look.dim);
			}
			continue;
		}
		bool on = i == l->sel;
		fill(cr, on ? look.hl : look.bg, 4, y, l->w - 8, eh);
		draw_text(cr, row->label, 8, base, on ? look.hl_text : look.fg);
	}
	cairo_destroy(cr);
	cairo_surface_flush(buffer->surface);

	if (!l->buffer) {
		l->buffer = wlr_scene_buffer_create(menu->server->layer_overlay, NULL);
	}
	wlr_scene_buffer_set_buffer(l->buffer, &buffer->base);
	wlr_scene_buffer_set_dest_size(l->buffer, l->w + 2 * bw, l->h + 2 * bw);
	wlr_buffer_drop(&buffer->base);
	wlr_scene_node_set_position(&l->buffer->node, l->x, l->y);
	wlr_scene_node_raise_to_top(&l->buffer->node);
}

static void highlight(struct menu *menu, int k, int row) {
	struct level *l = &menu->lv[k];
	if (row >= 0 && l->rows[row].kind == K_SEARCH) {
		row = -1;
	}
	if (l->sel == row) {
		return;
	}
	l->sel = row;
	render_level(menu, k);
}

/* ---- opening and closing levels ---------------------------------------- */

static void close_level(struct menu *menu, int k) {
	struct level *l = &menu->lv[k];
	if (l->buffer) {
		wlr_scene_node_destroy(&l->buffer->node);
		l->buffer = NULL;
	}
	free_rows(l);
}

static void requery(struct menu *menu);

/* the root level centred on the point the menu was asked for, and kept on
 * screen by moving the pointer along with it */
static void place_root(struct menu *menu) {
	const struct wlr_box *mon = &menu->mon;
	struct level *r = &menu->lv[0];
	int bw = MENU_BORDER;
	size_level(r);
	r->x = menu->ax - r->w / 2 - bw;
	r->y = menu->ay - 2 - bw;
	int ox = r->x, oy = r->y;
	if (r->x + r->w + 2 * bw > mon->x + mon->width) r->x = mon->x + mon->width - r->w - 2 * bw;
	if (r->y + r->h + 2 * bw > mon->y + mon->height) r->y = mon->y + mon->height - r->h - 2 * bw;
	if (r->x < mon->x) r->x = mon->x;
	if (r->y < mon->y) r->y = mon->y;
	if (r->x != ox || r->y != oy) {
		menu->ax += r->x - ox;
		menu->ay += r->y - oy;
		wlr_cursor_warp(menu->server->cursor, NULL, menu->ax, menu->ay);
	}
}

/* submenu_style replace: into a folder, or back out of it (folder NULL) */
static void replace_level(struct menu *menu, const struct menu_entry *folder,
		bool from_key) {
	if (folder ? menu->folders == MENU_DEPTH : menu->folders == 0) {
		return;
	}
	if (folder) {
		menu->folder[menu->folders++] = folder;
	} else {
		--menu->folders;
	}
	if (menu->folders > 0) {
		build_folder(menu);
	} else {
		build_root(menu);
	}
	place_root(menu);
	struct level *r = &menu->lv[0];
	if (from_key) {
		/* past the way back, onto the folder's first row */
		r->sel = r->n > 1 && r->rows[0].kind == K_BACK ? 1 : 0;
	}
	render_level(menu, 0);
}

static void cancel_pending(struct menu *menu) {
	menu->pend_k = -1;
	wl_event_source_timer_update(menu->timer, 0);
}

/* close the levels past k, then open row's folder at k + 1 */
static void go_to_row(struct menu *menu, int k, int row, bool open, bool from_key) {
	int bw = MENU_BORDER;
	const struct wlr_box *mon = &menu->mon;

	while (menu->depth > k + 1) {
		close_level(menu, --menu->depth);
	}
	struct level *p = &menu->lv[k];
	p->open = -1;
	if (open && row >= 0 && p->rows[row].kind == K_SUBMENU &&
			menu->depth < MENU_DEPTH) {
		const struct menu_entry *folder = p->rows[row].entry;
		struct level *c = &menu->lv[menu->depth];
		fill_level(c, folder->children, folder->child_count);
		size_level(c);

		/* beside the folder's row, or on the left if it won't fit */
		c->x = p->x + p->w + 2 * bw;
		if (c->x + c->w + 2 * bw > mon->x + mon->width) {
			c->x = p->x - c->w - 2 * bw;
		}
		if (c->x < mon->x) {
			c->x = mon->x;
		}
		c->y = p->y + row * look.eh;
		if (c->y + c->h + 2 * bw > mon->y + mon->height) {
			c->y = mon->y + mon->height - c->h - 2 * bw;
		}
		if (c->y < mon->y) {
			c->y = mon->y;
		}
		p->open = row;
		++menu->depth;
		/* from the keyboard, land on the first row of the new folder */
		c->sel = from_key ? 0 : -1;
		render_level(menu, menu->depth - 1);
	}
	highlight(menu, k, row);
}

static int cascade_timer(void *data) {
	struct menu *menu = data;
	if (menu->pend_k >= 0) {
		int k = menu->pend_k, row = menu->pend_row;
		menu->pend_k = -1;
		go_to_row(menu, k, row, true, false);
	}
	return 0;
}

void menu_close(struct server *server) {
	struct menu *menu = server->menu;
	if (!menu) {
		return;
	}
	ime_menu(server, false);
	server->menu = NULL;
	for (int k = menu->depth - 1; k >= 0; --k) {
		close_level(menu, k);
	}
	wl_event_source_remove(menu->timer);
	free(menu);
	server_refocus(server);
	server_pointer_refresh(server);
}

void menu_open(struct server *server) {
	if (server->menu) {
		return;
	}
	/* wm2-menu-gen rewrote ~/.wm2rc: take the new menu (no restart) */
	config_reload_menu();

	struct menu *menu = calloc(1, sizeof(*menu));
	menu->server = server;
	menu->pend_k = -1;
	for (int k = 0; k < MENU_DEPTH; ++k) {
		menu->lv[k].sel = menu->lv[k].open = -1;
	}
	int px = server->cursor->x, py = server->cursor->y;
	struct output *output = output_at_cursor(server);
	if (!output) {
		free(menu);
		return;
	}
	wlr_output_layout_get_box(server->output_layout, output->wlr_output, &menu->mon);
	const struct wlr_box *mon = &menu->mon;
	/* Exit shows only for a click in the very corner, as in wm2 */
	menu->allow_exit = px > mon->x + mon->width - 4 && py > mon->y + mon->height - 4;
	menu->replace = !strcmp(config.submenu_style, "replace");
	menu->search = !menu->replace && *config.search_label &&
		strcmp(config.search_label, "none");

	build_root(menu);
	struct level *r = &menu->lv[0];
	if (r->n == 0) {
		free_rows(r);
		free(menu);
		return;
	}

	menu->ax = px;
	menu->ay = py;
	place_root(menu);
	if (!menu->replace) {
		r->min_w = r->w;
	}

	menu->depth = 1;
	menu->timer = wl_event_loop_add_timer(
		wl_display_get_event_loop(server->wl_display), cascade_timer, menu);
	server->menu = menu;
	render_level(menu, 0);

	/* the clients see neither the pointer nor the keys until it closes */
	wlr_seat_pointer_clear_focus(server->seat);
	wlr_seat_keyboard_notify_clear_focus(server->seat);
	wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "default");
	if (menu->search) {
		ime_menu(server, true);
	}
}

/* ---- the input method in the search row -------------------------------- */

bool menu_wants_text(struct server *server) {
	return server->menu && server->menu->search;
}

void menu_text(struct server *server, const char *text) {
	struct menu *menu = server->menu;
	size_t qn = strlen(menu->query), len = strlen(text);
	*menu->preedit = 0;
	if (len > 0 && qn + len <= QUERY_MAX) {
		strcpy(menu->query + qn, text);
	}
	cancel_pending(menu);
	requery(menu);
}

void menu_preedit(struct server *server, const char *text) {
	struct menu *menu = server->menu;
	if (!strcmp(menu->preedit, text)) {
		return;
	}
	snprintf(menu->preedit, sizeof(menu->preedit), "%s", text);
	render_level(menu, 0);
}

bool menu_cursor_box(struct server *server, struct wlr_box *box) {
	struct menu *menu = server->menu;
	if (!menu || !menu->search) {
		return false;
	}
	struct level *r = &menu->lv[0];
	/* under the start of what is being converted */
	box->x = r->x + MENU_BORDER + 8 + (*menu->query ? text_width(menu->query) : 0);
	box->y = r->y + MENU_BORDER + 9;
	box->width = 1;
	box->height = look.eh;
	return true;
}

/* ---- input ------------------------------------------------------------- */

/* which level and row the pointer is on; k = -1 off the menus */
static void locate(struct menu *menu, int *k, int *row) {
	struct server *server = menu->server;
	int px = server->cursor->x, py = server->cursor->y, bw = MENU_BORDER;
	*row = -1;
	for (*k = menu->depth - 1; *k >= 0; --*k) {
		struct level *l = &menu->lv[*k];
		int lx = px - l->x - bw, ly = py - l->y - bw;
		if (lx >= 0 && lx < l->w && ly >= 0 && ly < l->h) {
			*row = ly >= 9 ? (ly - 9) / look.eh : -1;
			if (*row >= l->n || (*row >= 0 && l->rows[*row].kind == K_SEARCH)) {
				*row = -1;
			}
			return;
		}
	}
}

void menu_motion(struct server *server) {
	struct menu *menu = server->menu;
	int k, row;
	locate(menu, &k, &row);

	if (k < 0) {
		/* off the menus: drop the highlight unless it leads somewhere */
		cancel_pending(menu);
		highlight(menu, menu->depth - 1, menu->lv[menu->depth - 1].open);
		return;
	}
	/* reached a level past the pending change: keep what's open */
	if (menu->pend_k >= 0 && k > menu->pend_k) {
		cancel_pending(menu);
	}
	for (int i = 0; i < menu->depth; ++i) {
		if (i != k) {
			highlight(menu, i, menu->lv[i].open);
		}
	}
	if (row < 0) {
		return;
	}
	struct level *l = &menu->lv[k];
	highlight(menu, k, row);
	if (row == l->open) {
		cancel_pending(menu);
	} else if (!menu->replace &&
			(l->open >= 0 || l->rows[row].kind == K_SUBMENU)) {
		if (menu->pend_k != k || menu->pend_row != row) {
			menu->pend_k = k;
			menu->pend_row = row;
			wl_event_source_timer_update(menu->timer, CASCADE_DELAY);
		}
	} else {
		cancel_pending(menu);
	}
}

static void pick(struct menu *menu, int k, int row) {
	struct server *server = menu->server;
	struct row chosen = menu->lv[k].rows[row];
	char *command = chosen.entry && chosen.entry->command ?
		strdup(chosen.entry->command) : NULL;
	menu_close(server);

	switch (chosen.kind) {
	case K_NEW:
		spawn_terminal();
		break;
	case K_LEAF:
		spawn(command);
		break;
	case K_HIDDEN:
		view_unhide(chosen.view);
		break;
	case K_CLIENT:
		if (!view_shown(chosen.view)) {
			view_bring_forward(chosen.view);        /* on another desktop */
			break;
		}
		view_raise(chosen.view);
		if (config.click_to_focus) {
			focus_view(chosen.view);
		}
		break;
	case K_EXIT:
		wl_display_terminate(server->wl_display);
		break;
	default:
		break;
	}
	free(command);
}

/* submenu_style replace: a folder or the way back; false for other rows */
static bool replace_pick(struct menu *menu, int row, bool from_key) {
	const struct row *r = &menu->lv[0].rows[row];
	if (r->kind != K_SUBMENU && r->kind != K_BACK) {
		return false;
	}
	replace_level(menu, r->kind == K_SUBMENU ? r->entry : NULL, from_key);
	return true;
}

void menu_press(struct server *server) {
	struct menu *menu = server->menu;
	int k, row;
	locate(menu, &k, &row);
	if (k < 0) {
		menu_close(server);             /* outside: dismiss */
	} else if (row >= 0 && menu->replace && replace_pick(menu, row, false)) {
		return;
	} else if (row >= 0 && menu->lv[k].rows[row].kind == K_SUBMENU) {
		cancel_pending(menu);
		if (row != menu->lv[k].open) {
			go_to_row(menu, k, row, true, false);
		}
	} else if (row >= 0) {
		pick(menu, k, row);
	}
}

/* back to the root alone, rebuilt for the new query */
static void requery(struct menu *menu) {
	int bw = MENU_BORDER;
	const struct wlr_box *mon = &menu->mon;
	while (menu->depth > 1) {
		close_level(menu, --menu->depth);
	}
	struct level *r = &menu->lv[0];
	build_root(menu);
	size_level(r);
	if (*menu->query && r->n > 1) {
		r->sel = 1;                     /* Return takes the first hit */
	}
	if (r->y + r->h + 2 * bw > mon->y + mon->height) r->y = mon->y + mon->height - r->h - 2 * bw;
	if (r->y < mon->y) r->y = mon->y;
	render_level(menu, 0);
}

void menu_key(struct server *server, uint32_t sym, const char *utf8) {
	struct menu *menu = server->menu;
	struct level *d = &menu->lv[menu->depth - 1];
	int qn = strlen(menu->query);
	int len = strlen(utf8);
	cancel_pending(menu);

	if (sym == XKB_KEY_Escape) {
		if (qn) {
			menu->query[0] = 0;
			requery(menu);
		} else {
			menu_close(server);
		}
	} else if (sym == XKB_KEY_BackSpace) {
		if (qn) {
			/* a whole character, which may be several bytes */
			while (qn > 1 && (menu->query[qn - 1] & 0xc0) == 0x80) {
				--qn;
			}
			menu->query[qn - 1] = 0;
			requery(menu);
		}
	} else if (sym == XKB_KEY_Up || sym == XKB_KEY_Down) {
		/* step over the search row and wrap round */
		int s = d->sel, step = sym == XKB_KEY_Up ? -1 : 1;
		for (int tries = 0; tries < d->n; ++tries) {
			s = s < 0 ? (step > 0 ? 0 : d->n - 1) : (s + step + d->n) % d->n;
			if (d->rows[s].kind != K_SEARCH) {
				break;
			}
		}
		if (menu->depth > 1 || d->open < 0) {
			highlight(menu, menu->depth - 1, s);
		}
	} else if (sym == XKB_KEY_Right || sym == XKB_KEY_Return ||
			sym == XKB_KEY_KP_Enter) {
		if (d->sel >= 0 && menu->replace &&
				(d->rows[d->sel].kind != K_BACK || sym != XKB_KEY_Right) &&
				replace_pick(menu, d->sel, true)) {
			return;
		}
		if (d->sel >= 0 && d->rows[d->sel].kind == K_SUBMENU) {
			go_to_row(menu, menu->depth - 1, d->sel, true, true);
		} else if (d->sel >= 0 && sym != XKB_KEY_Right) {
			pick(menu, menu->depth - 1, d->sel);
		}
	} else if (sym == XKB_KEY_Left) {
		/* out of the folder, back on its row */
		if (menu->replace) {
			replace_level(menu, NULL, true);
		} else if (menu->depth > 1) {
			int k = menu->depth - 2;
			go_to_row(menu, k, menu->lv[k].open, false, true);
		}
	} else if (menu->search && len > 0 && (unsigned char)utf8[0] >= ' ' &&
			utf8[0] != 0x7f && qn + len <= QUERY_MAX) {
		strcpy(menu->query + qn, utf8);
		requery(menu);
	}
}

/* a window on the menu went away under it */
void menu_view_gone(struct server *server, struct view *view) {
	struct menu *menu = server->menu;
	if (!menu) {
		return;
	}
	for (int k = 0; k < menu->depth; ++k) {
		for (int i = 0; i < menu->lv[k].n; ++i) {
			if (menu->lv[k].rows[i].view == view) {
				menu_close(server);
				return;
			}
		}
	}
}

/* for the tests: where the rows are */
void menu_dump(struct server *server, FILE *f) {
	struct menu *menu = server->menu;
	if (!menu) {
		return;
	}
	static const char *const kinds[] = {
		"new", "leaf", "submenu", "hidden", "client", "exit", "search", "back",
	};
	for (int k = 0; k < menu->depth; ++k) {
		struct level *l = &menu->lv[k];
		fprintf(f, "menu level=%d x=%d y=%d w=%d h=%d sel=%d open=%d rows=%d\n",
			k, l->x, l->y, l->w, l->h, l->sel, l->open, l->n);
		for (int i = 0; i < l->n; ++i) {
			/* the middle of the row, in layout coordinates */
			fprintf(f, "row level=%d n=%d cx=%d cy=%d kind=%s label=%s\n", k, i,
				l->x + MENU_BORDER + l->w / 2,
				l->y + MENU_BORDER + 9 + i * look.eh + look.eh / 2,
				kinds[l->rows[i].kind], l->rows[i].label);
		}
	}
}
