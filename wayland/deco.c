/*
 * The wm2tj frame: a tab down the left side with the title turned sideways,
 * a thin strip along the top and a frame that only the active window shows.
 *
 * The shapes are the ones wm/Border.C gives the X shape extension, worked
 * out again here as plain coordinates.  The tab is drawn into a buffer; the
 * straight parts are scene rectangles, so resizing does not redraw anything
 * but the tab.
 *
 * Coordinates below are "frame coordinates": the origin is the top left of
 * the frame, the client sits at (x_indent, y_indent).
 */
#include <cairo.h>
#include <drm_fourcc.h>
#include <fontconfig/fontconfig.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wlr/interfaces/wlr_buffer.h>

#include "draw.h"
#include "wm2tj-wl.h"

#define TT 2                /* TAB_TOP_HEIGHT */
#define TRANSIENT_FRAME 4   /* TRANSIENT_FRAME_WIDTH */

enum {
	R_FRAME_TOP, R_FRAME_LEFT, R_CORNER,            /* frame background */
	R_CORNER_TOP, R_CORNER_RIGHT,                   /* outline of those */
	R_LEFT_OUTLINE, R_LEFT_BOTTOM,
	R_BORDER_TOP, R_BORDER_BOTTOM,                  /* line round the client */
	R_BORDER_LEFT, R_BORDER_RIGHT,
	R_STRIP_OUTLINE, R_STRIP,                       /* strip along the top */
	R_EDGE,                                         /* line down the left */
	R_COUNT,
};

static struct {
	PangoContext *pango;
	PangoFontDescription *font;
	int font_height;
	int tab_width;                  /* m_tabWidth: the tab is this + 2 wide */
	int frame;                      /* FRAME_WIDTH */

	float fg[4], bg[4], frame_bg[4], button_bg[4], border[4];
	bool no_border;
	bool gloss;
	double gloss_base[3];
	int gloss_shade;                /* tab_gloss_shade: 0 none, 1 auto, 2 a colour */
	double gloss_shade_to[3];
	float strip[4];
	bool edge_on;
	float edge[4];
	int texture;                    /* tab_texture (TEX_*), on a flat tab */
	double stone[3], vein[3];       /* tab_background, tab_texture_colour */
} look;

enum { TEX_NONE, TEX_MARBLE, TEX_TITANIUM, TEX_TITANIUM_GOLD, TEX_GLITTER };

/* ---- a wlr_buffer over a cairo image surface --------------------------- */

static void pix_buffer_destroy(struct wlr_buffer *wlr_buffer) {
	struct pix_buffer *buffer = wl_container_of(wlr_buffer, buffer, base);
	wlr_buffer_finish(wlr_buffer);
	cairo_surface_destroy(buffer->surface);
	free(buffer);
}

static bool pix_buffer_begin_data_ptr_access(struct wlr_buffer *wlr_buffer,
		uint32_t flags, void **data, uint32_t *format, size_t *stride) {
	struct pix_buffer *buffer = wl_container_of(wlr_buffer, buffer, base);
	if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) {
		return false;
	}
	*data = cairo_image_surface_get_data(buffer->surface);
	*stride = cairo_image_surface_get_stride(buffer->surface);
	*format = DRM_FORMAT_ARGB8888;
	return true;
}

static void pix_buffer_end_data_ptr_access(struct wlr_buffer *wlr_buffer) {
}

static const struct wlr_buffer_impl pix_buffer_impl = {
	.destroy = pix_buffer_destroy,
	.begin_data_ptr_access = pix_buffer_begin_data_ptr_access,
	.end_data_ptr_access = pix_buffer_end_data_ptr_access,
};

struct pix_buffer *pix_buffer_create(int width, int height) {
	struct pix_buffer *buffer = calloc(1, sizeof(*buffer));
	buffer->surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
		width, height);
	wlr_buffer_init(&buffer->base, &pix_buffer_impl, width, height);
	return buffer;
}

uint32_t pix_pack(const float c[4]) {
	return 0xff000000u |
		((uint32_t)(c[0] * 255 + 0.5f) << 16) |
		((uint32_t)(c[1] * 255 + 0.5f) << 8) |
		(uint32_t)(c[2] * 255 + 0.5f);
}

static double draw_scale = 1;

bool deco_set_scale(double scale) {
	bool changed = scale != draw_scale;
	draw_scale = scale;
	return changed;
}

double deco_scale(void) {
	return draw_scale;
}

/* a buffer for w x h on the layout, drawn as fine as the monitors are */
struct pix_buffer *pix_buffer_create_scaled(int w, int h) {
	return pix_buffer_create((int)ceil(w * draw_scale), (int)ceil(h * draw_scale));
}

/* ---- look -------------------------------------------------------------- */

static void mix(double *c, double tr, double tg, double tb, double t) {
	c[0] += (tr - c[0]) * t;
	c[1] += (tg - c[1]) * t;
	c[2] += (tb - c[2]) * t;
}

/* Border::glossColour */
static void gloss_colour(double *c, double x, double y, int w, int h) {
	c[0] = look.gloss_base[0];
	c[1] = look.gloss_base[1];
	c[2] = look.gloss_base[2];

	/* across: deep on the left, light on the right, with a narrow
	 * specular streak near the right edge */
	double s = x / (w > 1 ? w - 1 : 1);
	if (s > 1) s = 1;
	if (look.gloss_shade == 2) {
		mix(c, look.gloss_shade_to[0], look.gloss_shade_to[1],
			look.gloss_shade_to[2], 0.50 * pow(1 - s, 1.4));
	} else if (look.gloss_shade) {
		mix(c, 0, 0.02, 0.15, 0.50 * pow(1 - s, 1.4));
	}
	mix(c, 1, 1, 1, 0.45 * s * s);
	double g = (s - 0.72) / 0.10;
	mix(c, 1, 1, 1, 0.45 * exp(-g * g));

	/* along: a little brighter at the top, a little deeper at the bottom */
	double t = y / (h > 1 ? h - 1 : 1);
	if (t < 0.3) {
		mix(c, 1, 1, 1, 0.25 * (1 - t / 0.3));
	}
	if (look.gloss_shade == 2) {
		mix(c, look.gloss_shade_to[0], look.gloss_shade_to[1],
			look.gloss_shade_to[2], 0.20 * t);
	} else if (look.gloss_shade) {
		mix(c, 0, 0, 0.1, 0.20 * t);
	}
}

static void colour(const char *name, const char *fallback, float rgba[4]) {
	if (!color_parse(name, rgba)) {
		color_parse(fallback, rgba);
	}
}

static bool is_none(const char *s) {
	return !s || !*s || !strcasecmp(s, "none");
}

PangoContext *draw_pango_context(void) {
	static PangoContext *context;
	if (!context) {
		context = pango_font_map_create_context(pango_cairo_font_map_get_default());
	}
	return context;
}

PangoFontDescription *font_from_xft_name(const char *name) {
	double pixels = 13;
	PangoFontDescription *desc = NULL;

	/* let fontconfig pick the face as Xft would, then hand that to Pango:
	 * the name alone would lose "style=Bold" */
	FcPattern *pattern = FcNameParse((const FcChar8 *)name);
	if (pattern) {
		double v;
		if (FcPatternGetDouble(pattern, FC_PIXEL_SIZE, 0, &v) == FcResultMatch) {
			pixels = v;
		} else if (FcPatternGetDouble(pattern, FC_SIZE, 0, &v) == FcResultMatch) {
			pixels = v * 96.0 / 72.0;
		}
		FcConfigSubstitute(NULL, pattern, FcMatchPattern);
		FcDefaultSubstitute(pattern);
		FcResult result;
		FcPattern *match = FcFontMatch(NULL, pattern, &result);
		if (match) {
			desc = pango_fc_font_description_from_pattern(match, FALSE);
			FcPatternDestroy(match);
		}
		FcPatternDestroy(pattern);
	}
	if (!desc) {
		desc = pango_font_description_from_string("sans bold");
	}
	pango_font_description_set_absolute_size(desc, pixels * PANGO_SCALE);
	return desc;
}

int font_height(PangoFontDescription *font, int *ascent) {
	PangoFontMetrics *metrics =
		pango_context_get_metrics(draw_pango_context(), font, NULL);
	int up = PANGO_PIXELS_CEIL(pango_font_metrics_get_ascent(metrics));
	int down = PANGO_PIXELS_CEIL(pango_font_metrics_get_descent(metrics));
	pango_font_metrics_unref(metrics);
	if (ascent) {
		*ascent = up;
	}
	return up + down;
}

/* ---- tab_texture: the patterns of wm/Border.C -------------------------- */

/* Marble: white stone with grey veins, from value noise */
static double marble_hash(int ix, int iy, int seed) {
	unsigned int n = (unsigned int)ix * 374761393u + (unsigned int)iy * 668265263u +
		(unsigned int)seed * 1442695041u;
	n = (n ^ (n >> 13)) * 1274126177u;
	return ((n ^ (n >> 16)) & 0xffff) / 65535.0;
}

static double marble_noise(double x, double y, int seed) {
	int ix = (int)floor(x), iy = (int)floor(y);
	double fx = x - ix, fy = y - iy;
	double sx = fx * fx * (3 - 2 * fx), sy = fy * fy * (3 - 2 * fy);
	double a = marble_hash(ix, iy, seed), b = marble_hash(ix + 1, iy, seed);
	double c = marble_hash(ix, iy + 1, seed), d = marble_hash(ix + 1, iy + 1, seed);
	double top = a + (b - a) * sx, bottom = c + (d - c) * sx;
	return top + (bottom - top) * sy;
}

static double marble_fbm(double x, double y, int seed) {
	double s = 0, a = 0.5, f = 1;
	for (int i = 0; i < 5; ++i) {
		s += a * marble_noise(x * f, y * f, seed + i);
		f *= 2;
		a *= 0.5;
	}
	return s;
}

static void marble_colour(double *c, double x, double y) {
	double u = x / 22, v = y / 22;
	double w = sin(u * 0.6 + v + 1.6 * marble_fbm(u, v, 7) * 2 * M_PI);
	double k = pow(1 - fabs(w), 9);                         /* the main veins */
	double w2 = sin((u * 0.3 - v * 0.7) * 0.6 +
		1.6 * marble_fbm(u + 3, v + 5, 11) * 2 * M_PI);
	double k2 = 0.5 * pow(1 - fabs(w2), 14.4);              /* fainter ones across */
	double cloud = (marble_fbm(u * 0.5, v * 0.5, 23) - 0.5) * 0.10;
	double m = k > k2 ? k : k2;
	if (m > 1) m = 1;
	for (int i = 0; i < 3; ++i) {
		double s = look.stone[i] * (1 + cloud);
		if (s > 1) s = 1;
		c[i] = s * (1 - m) + look.vein[i] * m;
	}
}

/* heat-tinted titanium, shaded across the tab like brushed metal:
 * titanium runs blue to purple and back along the tab, titanium_gold
 * gold through purple to blue */
static const double titanium_blue[][3] = {
	{ 0x2f / 255.0, 0x4f / 255.0, 0xae / 255.0 },
	{ 0x5a / 255.0, 0x3c / 255.0, 0x9a / 255.0 },
	{ 0x8a / 255.0, 0x3a / 255.0, 0x8a / 255.0 },
	{ 0x3a / 255.0, 0x5a / 255.0, 0xb8 / 255.0 },
	{ 0x2c / 255.0, 0x7a / 255.0, 0xc0 / 255.0 },
};
static const double titanium_gold[][3] = {
	{ 0xdc / 255.0, 0xb2 / 255.0, 0x4c / 255.0 },
	{ 0x8a / 255.0, 0x4a / 255.0, 0x8e / 255.0 },
	{ 0x2f / 255.0, 0x5b / 255.0, 0xb8 / 255.0 },
};

static void clamped_mix(double *c, double r, double g, double b, double t) {
	mix(c, r, g, b, t < 0 ? 0 : t > 1 ? 1 : t);
}

/* s: across the tab (0 deep left .. 1), t: along it */
static void titanium_colour(double *c, double s, double t) {
	bool gold = look.texture == TEX_TITANIUM_GOLD;
	const double (*stops)[3] = gold ? titanium_gold : titanium_blue;
	int n = gold ? 2 : 4;
	if (t < 0) t = 0; else if (t > 1) t = 1;
	int i = (int)(t * n);
	if (i >= n) i = n - 1;
	double f = t * n - i;
	f = f * f * (3 - 2 * f);
	for (int k = 0; k < 3; ++k) {
		c[k] = stops[i][k] + (stops[i + 1][k] - stops[i][k]) * f;
	}
	clamped_mix(c, 0, 0, 0, 0.45 * pow(1 - s, 1.6));       /* the deep left side */
	double g = (s - 0.70) / 0.11;
	clamped_mix(c, 1, 1, 1, 0.55 * exp(-g * g));            /* the streak */
	clamped_mix(c, 1, 1, 1, 0.20 * s * s);
}

/* glitter: small flakes of grey in tab_background, a few catching the
 * light; each pixel takes the flake whose jittered centre is nearest */
#define GLITTER_SIZE 4.2
static void glitter_colour(double *c, double x, double y) {
	double u = x / GLITTER_SIZE, v = y / GLITTER_SIZE;
	int ix = (int)floor(u), iy = (int)floor(v), bx = ix, by = iy;
	double best = 9;
	for (int dy = -1; dy <= 1; ++dy) {
		for (int dx = -1; dx <= 1; ++dx) {
			int cx = ix + dx, cy = iy + dy;
			double px = cx + marble_hash(cx, cy, 1) - u;
			double py = cy + marble_hash(cx, cy, 2) - v;
			double d = px * px + py * py;
			if (d < best) {
				best = d;
				bx = cx;
				by = cy;
			}
		}
	}
	double g = 0.55 + 0.40 * marble_hash(bx, by, 3);
	if (marble_hash(bx, by, 4) > 0.88) g = 1;
	for (int k = 0; k < 3; ++k) {
		c[k] = g * look.stone[k];
	}
}

/* Border::tabColour: the tab's pixel at x, y of w x h; ox, oy move the
 * stone patterns so that no two windows look the same */
static void tab_colour(double *c, double x, double y, int w, int h, int ox, int oy) {
	switch (look.texture) {
	case TEX_MARBLE:
		marble_colour(c, x + ox, y + oy);
		break;
	case TEX_TITANIUM:
	case TEX_TITANIUM_GOLD:
		titanium_colour(c, x < w - 1 ? x / (w - 1) : 1,
			y / (h > 1 ? h - 1 : 1));
		break;
	case TEX_GLITTER:
		glitter_colour(c, x + ox, y + oy);
		break;
	default:
		gloss_colour(c, x, y, w, h);
	}
}

static bool is_titanium(void) {
	return look.texture == TEX_TITANIUM || look.texture == TEX_TITANIUM_GOLD;
}

bool deco_edge_colour(float rgba[4]) {
	if (look.edge_on) {
		memcpy(rgba, look.edge, sizeof(look.edge));
	}
	return look.edge_on;
}

void deco_border_colour(float rgba[4]) {
	memcpy(rgba, look.border, sizeof(look.border));
}

void deco_init(void) {
	if (look.font) {
		pango_font_description_free(look.font);     /* SIGHUP: again */
	}
	look.font = font_from_xft_name(config.font);
	look.pango = draw_pango_context();
	look.font_height = font_height(look.font, NULL);

	look.frame = config.frame_thickness;
	look.tab_width = look.font_height + 4;
	if (look.tab_width < TT * 2 + 8) {
		look.tab_width = TT * 2 + 8;
	}
	if (look.tab_width < config.tab_width) {
		look.tab_width = config.tab_width;
	}

	colour(config.tab_foreground, "white", look.fg);
	colour(config.tab_background, "gray80", look.bg);
	colour(config.frame_background, "black", look.frame_bg);
	colour(config.button_background, "#1a4f9c", look.button_bg);
	look.no_border = is_none(config.borders);
	if (look.no_border) {
		memcpy(look.border, look.frame_bg, sizeof(look.border));
	} else {
		colour(config.borders, "black", look.border);
	}

	/* the strip along the top takes the tab's colour */
	memcpy(look.strip, look.bg, sizeof(look.strip));
	float base[4];
	look.gloss = !is_none(config.tab_gloss) && color_parse(config.tab_gloss, base);
	if (look.gloss) {
		look.gloss_base[0] = base[0];
		look.gloss_base[1] = base[1];
		look.gloss_base[2] = base[2];
		/* tab_gloss_shade: what the deep side of the tab runs to. "auto"
		 * is the built-in deep blue, right for a dark tab with a light
		 * title; "none" keeps the tab's own colour there (a light tab,
		 * like a yellow one, would turn olive); else a colour */
		float shade[4];
		const char *sh = config.tab_gloss_shade;
		look.gloss_shade = 1;
		if (sh && !strcasecmp(sh, "none")) {
			look.gloss_shade = 0;
		} else if (sh && strcasecmp(sh, "auto") && color_parse(sh, shade)) {
			look.gloss_shade = 2;
			look.gloss_shade_to[0] = shade[0];
			look.gloss_shade_to[1] = shade[1];
			look.gloss_shade_to[2] = shade[2];
		}
		double c[3];
		gloss_colour(c, look.tab_width / 2, 1, look.tab_width + 2, 300);
		look.strip[0] = c[0];
		look.strip[1] = c[1];
		look.strip[2] = c[2];
		look.strip[3] = 1;
	}

	/* tab_texture: a pattern on a flat tab (Border::initStatics) */
	look.texture = TEX_NONE;
	const char *tex = config.tab_texture;
	if (!look.gloss && tex) {
		look.texture = !strcasecmp(tex, "marble") ? TEX_MARBLE :
			!strcasecmp(tex, "titanium") ? TEX_TITANIUM :
			!strcasecmp(tex, "titanium_gold") ? TEX_TITANIUM_GOLD :
			!strcasecmp(tex, "glitter") ? TEX_GLITTER : TEX_NONE;
	}
	if (look.texture) {
		float v[4];
		if (!config.tab_texture_colour ||
				!color_parse(config.tab_texture_colour, v)) {
			v[0] = 0x25 / 255.0f; v[1] = 0x27 / 255.0f; v[2] = 0x2b / 255.0f;
		}
		for (int i = 0; i < 3; ++i) {
			look.stone[i] = look.bg[i];
			look.vein[i] = v[i];
		}
		/* the strip along the top: the deep blue, the gold, or the tab */
		if (look.texture == TEX_TITANIUM) {
			look.strip[0] = 0x2f / 255.0f; look.strip[1] = 0x4f / 255.0f;
			look.strip[2] = 0xae / 255.0f;
		} else if (look.texture == TEX_TITANIUM_GOLD) {
			look.strip[0] = 0xdc / 255.0f; look.strip[1] = 0xb2 / 255.0f;
			look.strip[2] = 0x4c / 255.0f;
		}
		look.strip[3] = 1;
	}

	/* left_line: "auto" follows the strip (glossy or patterned tab only) */
	if (is_none(config.left_line)) {
		look.edge_on = false;
	} else if (!strcasecmp(config.left_line, "auto")) {
		look.edge_on = look.gloss || look.texture;
		memcpy(look.edge, look.strip, sizeof(look.edge));
	} else {
		look.edge_on = color_parse(config.left_line, look.edge);
	}
}

int deco_x_indent(const struct view *view) {
	return view->deco.transient ? TRANSIENT_FRAME + 1 :
		look.tab_width + look.frame + 1;
}

int deco_y_indent(const struct view *view) {
	return view->deco.transient ? TRANSIENT_FRAME + 1 : look.frame + 1;
}

/* ---- tab --------------------------------------------------------------- */

/* the part of the tab window left of the client: Border::shapeTab bounding,
 * plus the button the active window shows in the hole at the top.  On a fine
 * monitor x and y fall between the pixels of the layout. */
static bool tab_bounding(double x, double y, int tab_h, bool active) {
	int T = look.tab_width;
	if (x < 0 || x >= T + 2 || y < 0) {
		return false;
	}
	if (y < TT + 2) {
		return true;                            /* top of tab */
	}
	if (y < T - TT) {
		if (y >= TT + 1 && (x < TT + 2 || x >= T - TT)) {
			return true;                        /* struts beside the hole */
		}
		return active && x >= TT + 3 && x < T - 3 && y >= TT + 3 && y < T - 3;
	}
	if (y < tab_h) {
		return true;                            /* main tab */
	}
	double i = y - tab_h + 1;                   /* diagonal */
	return i >= 1 && i < T - 1 && x >= i;
}

static bool in_button(double x, double y, int inset) {
	int T = look.tab_width;
	return x >= TT + 3 + inset && x < T - 3 - inset &&
		y >= TT + 3 + inset && y < T - 3 - inset;
}

/* inside the 1px outline: Border::shapeTab clip */
static bool tab_clip(double x, double y, int tab_h, bool active) {
	int T = look.tab_width;
	if (!tab_bounding(x, y, tab_h, active)) {
		return false;
	}
	if (look.no_border) {
		return true;
	}
	if (active && y < T - TT && in_button(x, y, 0)) {
		return in_button(x, y, 1);
	}
	if (y >= 1 && y < 1 + TT && x >= 1) {
		return true;
	}
	if (y >= TT + 1 && y < T + TT * 3 &&
			((x >= 1 && x < 1 + TT) || (x >= T - TT + 1 && x < T + 1))) {
		return true;
	}
	if (x >= 1 && x < T + 1 && y >= T - TT + 1 && y < tab_h) {
		return true;
	}
	double i = y - tab_h + 1;
	return i >= 1 && i < T - 2 && x >= i + 1 && x < T + 1;
}

static PangoLayout *label_layout(PangoContext *context, cairo_t *cr,
		const char *label, int max_width) {
	PangoLayout *layout = cr ? pango_cairo_create_layout(cr) :
		pango_layout_new(context);
	pango_layout_set_font_description(layout, look.font);
	pango_layout_set_single_paragraph_mode(layout, TRUE);
	pango_layout_set_text(layout, label, -1);
	if (max_width >= 0) {
		pango_layout_set_width(layout, max_width * PANGO_SCALE);
		pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	}
	return layout;
}

static int label_width(const char *label, int max_width) {
	PangoLayout *layout = label_layout(look.pango, NULL, label, max_width);
	int w, h;
	pango_layout_get_pixel_size(layout, &w, &h);
	g_object_unref(layout);
	return w;
}

static struct wlr_buffer *render_tab(const struct view *view,
		const char *label, int label_room, int tab_h, bool active) {
	int T = look.tab_width;
	int bw = T + 2, bh = tab_h + T - 2;
	struct pix_buffer *buffer = pix_buffer_create_scaled(bw, bh);
	cairo_surface_t *surface = buffer->surface;
	double scale = draw_scale;
	int pw = cairo_image_surface_get_width(surface);
	int ph = cairo_image_surface_get_height(surface);

	cairo_surface_flush(surface);
	uint32_t *pixels = (uint32_t *)cairo_image_surface_get_data(surface);
	int stride = cairo_image_surface_get_stride(surface) / 4;
	uint32_t border = pix_pack(look.border), bg = pix_pack(look.bg);
	uint32_t button = pix_pack(look.button_bg);
	/* where this window's piece of marble or glitter starts */
	uintptr_t hash = (uintptr_t)view * 2654435761u;
	int ox = (int)((hash >> 8) % 997), oy = (int)((hash >> 20) % 991);
	for (int py = 0; py < ph; ++py) {
		double y = py / scale;
		for (int px = 0; px < pw; ++px) {
			double x = px / scale;
			uint32_t p = 0;
			if (tab_clip(x, y, tab_h, active)) {
				/* a patterned tab: the button shows the piece of the
				 * pattern it covers, as if cut out of the tab */
				if (active && y < T - TT && in_button(x, y, 0) &&
						!look.texture) {
					p = button;
				} else if (look.gloss || look.texture) {
					double c[3];
					tab_colour(c, x, y, bw, tab_h + T + 2, ox, oy);
					float f[4] = { c[0], c[1], c[2], 1 };
					p = pix_pack(f);
				} else {
					p = bg;
				}
			} else if (tab_bounding(x, y, tab_h, active)) {
				p = border;
			}
			pixels[py * stride + px] = p;
		}
	}
	cairo_surface_mark_dirty(surface);

	if (label && *label && label_room > 0) {
		cairo_t *cr = cairo_create(surface);
		cairo_scale(cr, scale, scale);
		cairo_rectangle(cr, 1, T - TT + 1, T, tab_h - (T - TT + 1));
		cairo_clip(cr);

		/* turned a quarter left: the title starts at the bottom of the tab */
		PangoLayout *layout = label_layout(NULL, cr, label, label_room);
		int lw, lh;
		pango_layout_get_pixel_size(layout, &lw, &lh);
		cairo_translate(cr, (bw - lh) / 2, tab_h);
		cairo_rotate(cr, -M_PI / 2);
		/* no shadow under a flat tab's title, but titanium is metal
		 * with a light title, as a glossy tab */
		if (look.gloss || is_titanium()) {
			cairo_set_source_rgba(cr, 0, 0, 0.12, 0.6);     /* shadow */
			cairo_move_to(cr, -1, 1);
			pango_cairo_show_layout(cr, layout);
		}
		cairo_set_source_rgb(cr, look.fg[0], look.fg[1], look.fg[2]);
		cairo_move_to(cr, 0, 0);
		pango_cairo_show_layout(cr, layout);
		g_object_unref(layout);
		cairo_destroy(cr);
		cairo_surface_flush(surface);
	}
	return &buffer->base;
}

/* the triangle in the bottom right corner: Border::shapeResize */
static struct wlr_buffer *render_resize(void) {
	int S = look.frame * 2;
	struct pix_buffer *buffer = pix_buffer_create_scaled(S, S);
	int size = cairo_image_surface_get_width(buffer->surface);
	cairo_surface_flush(buffer->surface);
	uint32_t *pixels = (uint32_t *)cairo_image_surface_get_data(buffer->surface);
	int stride = cairo_image_surface_get_stride(buffer->surface) / 4;
	uint32_t border = pix_pack(look.border), fill = pix_pack(look.frame_bg);
	for (int py = 0; py < size; ++py) {
		for (int px = 0; px < size; ++px) {
			double y = py / draw_scale, u = px / draw_scale + y;
			uint32_t p = 0;
			if (u >= S - 1) {
				bool line = u >= S + 2 && u < S + 3;
				bool inner = y >= 1 && u >= S && !line;
				p = inner || look.no_border ? fill : border;
			}
			pixels[py * stride + px] = p;
		}
	}
	cairo_surface_mark_dirty(buffer->surface);
	return &buffer->base;
}

/* the close button takes the whole square at the top of the tab, its
 * border and the gap round it too: at 1:1 on a fine screen the button
 * itself is a few millimetres, and a press in the gap would go through to
 * whatever is underneath */
static bool in_button_zone(const struct view *view, int fx, int fy, int slop) {
	int T = look.tab_width;
	return view->deco.active && !view->deco.transient &&
		fx >= -slop && fx < T + 2 + slop && fy >= -slop && fy < T + slop;
}

static bool tab_accepts_input(struct wlr_scene_buffer *buffer,
		double *sx, double *sy) {
	struct view *view = buffer->node.data;
	return in_button_zone(view, (int)*sx, (int)*sy, 0) ||
		tab_bounding((int)*sx, (int)*sy, view->deco.tab_height,
		view->deco.active);
}

bool deco_near_button(const struct view *view, int fx, int fy) {
	return view->deco.shown && in_button_zone(view, fx, fy, BUTTON_SLOP);
}

static bool resize_accepts_input(struct wlr_scene_buffer *buffer,
		double *sx, double *sy) {
	return (int)*sx >= look.frame * 2 - (int)*sy - 1;
}

/* one row (or column) of titanium, n long; t runs from (off) / (span - 1) */
static struct wlr_buffer *render_titanium_line(int n, bool across,
		int off, int span) {
	struct pix_buffer *buffer = pix_buffer_create(across ? n : 1, across ? 1 : n);
	cairo_surface_flush(buffer->surface);
	uint32_t *pixels = (uint32_t *)cairo_image_surface_get_data(buffer->surface);
	int stride = cairo_image_surface_get_stride(buffer->surface) / 4;
	for (int i = 0; i < n; ++i) {
		double c[3];
		titanium_colour(c, 0.55, (double)(i + off) / (span > 1 ? span - 1 : 1));
		float f[4] = { c[0], c[1], c[2], 1 };
		pixels[across ? i : i * stride] = pix_pack(f);
	}
	cairo_surface_mark_dirty(buffer->surface);
	return &buffer->base;
}

static void place_titanium(struct view *view, bool strip, bool on,
		int x, int y, int w, int h) {
	struct deco *deco = &view->deco;
	struct wlr_scene_buffer *node = strip ? deco->strip_tex : deco->edge_tex;
	if (!on || w <= 0 || h <= 0) {
		wlr_scene_node_set_enabled(&node->node, false);
		return;
	}
	int n = strip ? w : h;
	int *drawn = strip ? &deco->drawn_strip_w : &deco->drawn_edge_h;
	if (*drawn != n) {
		struct wlr_buffer *buffer = strip ?
			render_titanium_line(n, true, x, x + n) :
			render_titanium_line(n, false, TT + 1, n);
		wlr_scene_buffer_set_buffer(node, buffer);
		wlr_buffer_drop(buffer);
		*drawn = n;
	}
	wlr_scene_buffer_set_dest_size(node, w, h);
	wlr_scene_node_set_position(&node->node, x, y);
	wlr_scene_node_set_enabled(&node->node, true);
}

/* ---- layout ------------------------------------------------------------ */

static void place(struct deco *deco, int which, bool on,
		int x, int y, int w, int h, const float colour[4]) {
	struct wlr_scene_rect *rect = deco->rects[which];
	if (!on || w <= 0 || h <= 0) {
		wlr_scene_node_set_enabled(&rect->node, false);
		return;
	}
	wlr_scene_node_set_position(&rect->node, x, y);
	wlr_scene_rect_set_size(rect, w, h);
	wlr_scene_rect_set_color(rect, colour);
	wlr_scene_node_set_enabled(&rect->node, true);
}

static void layout_transient(struct view *view) {
	struct deco *deco = &view->deco;
	int w = deco->w, h = deco->h, F = TRANSIENT_FRAME, I = F + 1;
	bool on = deco->active;
	bool line = !look.no_border;

	for (int i = 0; i < R_COUNT; ++i) {
		wlr_scene_node_set_enabled(&deco->rects[i]->node, false);
	}
	wlr_scene_node_set_enabled(&deco->tab->node, false);
	wlr_scene_node_set_enabled(&deco->resize->node, false);
	wlr_scene_node_set_enabled(&deco->strip_tex->node, false);
	wlr_scene_node_set_enabled(&deco->edge_tex->node, false);

	/* frame all round, shown for the active window */
	place(deco, R_FRAME_TOP, on, 0, 0, w + I * 2, F, look.frame_bg);
	place(deco, R_FRAME_LEFT, on, 0, F, F, h + 2, look.frame_bg);
	place(deco, R_CORNER, on, w + I + 1, F, F, h + 2, look.frame_bg);
	place(deco, R_LEFT_BOTTOM, on, 0, h + I + 1, w + I * 2, F, look.frame_bg);

	place(deco, R_BORDER_TOP, line, I - 1, I - 1, w + 2, 1, look.border);
	place(deco, R_BORDER_BOTTOM, line, I - 1, I + h, w + 2, 1, look.border);
	place(deco, R_BORDER_LEFT, line, I - 1, I, 1, h, look.border);
	place(deco, R_BORDER_RIGHT, line, I + w, I, 1, h, look.border);
}

static void layout_normal(struct view *view) {
	struct deco *deco = &view->deco;
	int w = deco->w, h = deco->h;
	int T = look.tab_width, F = look.frame;
	int xi = T + F + 1, yi = F + 1;
	int tab_h = deco->tab_height;
	bool on = deco->active;
	bool line = !look.no_border;

	/* frame, shown for the active window: Border::setFrameVisibility */
	place(deco, R_FRAME_TOP, on, T + 2, TT + 2, w, F - TT - 2, look.frame_bg);
	place(deco, R_FRAME_LEFT, on, T + 2, F, F - 2, h + 1, look.frame_bg);
	place(deco, R_CORNER, on, T + w + 1, 1, F, F - 1, look.frame_bg);
	place(deco, R_CORNER_TOP, on && line, T + w + 1, 0, F + 1, 1, look.border);
	place(deco, R_CORNER_RIGHT, on && line, T + w + 1 + F, 0, 1, F, look.border);
	int below_tab = tab_h + T - 2;
	place(deco, R_LEFT_OUTLINE, on && line, T + 1, below_tab,
		1, h + F + 2 - below_tab, look.border);
	place(deco, R_LEFT_BOTTOM, on && line, T + 1, h + F + 1, F - 1, 1, look.border);

	/* line round the client: Border::shapeParent */
	place(deco, R_BORDER_TOP, line, xi - 1, yi - 1, w + 2, 1, look.border);
	place(deco, R_BORDER_BOTTOM, line, xi - 1, yi + h, w + 2, 1, look.border);
	place(deco, R_BORDER_LEFT, line, xi - 1, yi, 1, h, look.border);
	place(deco, R_BORDER_RIGHT, line, xi + w, yi, 1, h, look.border);

	/* the tab window reaches along the top of the client as a strip */
	place(deco, R_STRIP_OUTLINE, line, T + 2, 0, w - 1, TT + 2, look.border);
	bool tex = is_titanium();
	if (line) {
		place(deco, R_STRIP, !tex, T + 2, 1, w - 2, TT, look.strip);
		place_titanium(view, true, tex, T + 2, 1, w - 2, TT);
	} else {
		place(deco, R_STRIP, !tex, T + 2, 0, w - 1, TT + 2, look.strip);
		place_titanium(view, true, tex, T + 2, 0, w - 1, TT + 2);
	}

	/* Border::shapeEdge; titanium shades down it unless left_line names
	 * a colour of its own */
	bool tex_edge = tex && look.edge_on && !strcasecmp(config.left_line, "auto");
	place(deco, R_EDGE, look.edge_on && !tex_edge, T + 2, TT + 1, TT,
		h + yi - TT - 2, look.edge);
	place_titanium(view, false, tex_edge, T + 2, TT + 1, TT, h + yi - TT - 2);

	wlr_scene_node_set_enabled(&deco->tab->node, true);

	bool handle = on && !view_is_fixed_size(view) && w > F * 2 && h > F * 2;
	wlr_scene_node_set_enabled(&deco->resize->node, handle);
	wlr_scene_node_set_position(&deco->resize->node, w - F * 2, h - F * 2);
}

/* Border::fixTabHeight: how long the tab is and how much of the title fits */
static int fix_tab_height(const char *label, int max_height, int *label_room) {
	int T = look.tab_width;
	int room = max_height - T;              /* the diagonal takes T more */
	if (config.tab_length > 0 && config.tab_length < room) {
		room = config.tab_length;
	}
	*label_room = room - 6 - T;
	if (*label_room < 0) {
		*label_room = 0;
	}
	int tab_h = room;
	if (config.tab_length <= 0) {
		int fit = label_width(label, *label_room) + 6 + T;
		if (fit < tab_h) {
			tab_h = fit;
		}
	}
	return tab_h < T + 2 ? T + 2 : tab_h;
}

void deco_update(struct view *view) {
	struct deco *deco = &view->deco;
	/* everything that changes the frame (title, focus, state) is also
	 * news for the bar */
	taskbar_update(view);
	if (!deco->tree) {
		return;
	}

	deco->transient = view_is_transient(view);
	deco->active = view->active;
	deco->w = view->w;
	deco->h = view->h;
	deco->shown = view->mapped && !view->fullscreen && view->w > 0 && view->h > 0;

	wlr_scene_node_set_enabled(&deco->tree->node, deco->shown);
	wlr_scene_node_set_position(&deco->tree->node,
		-deco_x_indent(view), -deco_y_indent(view));
	if (!deco->shown) {
		wlr_scene_node_set_enabled(&deco->resize->node, false);
		return;
	}
	if (deco->transient) {
		layout_transient(view);
		return;
	}

	const char *title = view_title(view);
	if (!title || !*title) {
		title = "incognito";
	}
	int label_room;
	deco->tab_height = fix_tab_height(title, deco->h, &label_room);

	if (!deco->drawn_label || strcmp(deco->drawn_label, title) ||
			deco->drawn_tab_height != deco->tab_height ||
			deco->drawn_active != deco->active) {
		struct wlr_buffer *buffer = render_tab(view, title, label_room,
			deco->tab_height, deco->active);
		wlr_scene_buffer_set_buffer(deco->tab, buffer);
		wlr_scene_buffer_set_dest_size(deco->tab, look.tab_width + 2,
			deco->tab_height + look.tab_width - 2);
		wlr_buffer_drop(buffer);
		free(deco->drawn_label);
		deco->drawn_label = strdup(title);
		deco->drawn_tab_height = deco->tab_height;
		deco->drawn_active = deco->active;
	}
	layout_normal(view);
}

void deco_create(struct view *view) {
	struct deco *deco = &view->deco;

	/* the frame goes under the client, the resize corner over it */
	deco->tree = wlr_scene_tree_create(view->scene_tree);
	wlr_scene_node_lower_to_bottom(&deco->tree->node);
	static const float none[4] = { 0, 0, 0, 0 };
	for (int i = 0; i < R_COUNT; ++i) {
		deco->rects[i] = wlr_scene_rect_create(deco->tree, 1, 1, none);
		wlr_scene_node_set_enabled(&deco->rects[i]->node, false);
	}
	deco->strip_tex = wlr_scene_buffer_create(deco->tree, NULL);
	deco->edge_tex = wlr_scene_buffer_create(deco->tree, NULL);
	wlr_scene_node_set_enabled(&deco->strip_tex->node, false);
	wlr_scene_node_set_enabled(&deco->edge_tex->node, false);
	deco->tab = wlr_scene_buffer_create(deco->tree, NULL);
	deco->tab->node.data = view;
	deco->tab->point_accepts_input = tab_accepts_input;

	struct wlr_buffer *corner = render_resize();
	deco->resize = wlr_scene_buffer_create(view->scene_tree, corner);
	wlr_scene_buffer_set_dest_size(deco->resize, look.frame * 2, look.frame * 2);
	wlr_buffer_drop(corner);
	deco->resize->node.data = view;
	deco->resize->point_accepts_input = resize_accepts_input;
	wlr_scene_node_set_enabled(&deco->resize->node, false);
	wlr_scene_node_set_enabled(&deco->tree->node, false);
}

void deco_redraw(struct view *view) {
	struct deco *deco = &view->deco;
	if (!deco->tree) {
		return;
	}
	free(deco->drawn_label);
	deco->drawn_label = NULL;
	deco->drawn_strip_w = deco->drawn_edge_h = 0;
	struct wlr_buffer *corner = render_resize();
	wlr_scene_buffer_set_buffer(deco->resize, corner);
	wlr_scene_buffer_set_dest_size(deco->resize, look.frame * 2, look.frame * 2);
	wlr_buffer_drop(corner);
	deco_update(view);
}

void deco_destroy(struct view *view) {
	/* the scene nodes go with view->scene_tree */
	free(view->deco.drawn_label);
	view->deco.drawn_label = NULL;
	view->deco.tree = NULL;
}

/* Client::moveOrResize and Border::eventButton decide by position alone */
enum deco_part deco_part_at(const struct view *view, int fx, int fy) {
	const struct deco *deco = &view->deco;
	if (!deco->shown) {
		return DECO_NONE;
	}
	int xi = deco_x_indent(view), yi = deco_y_indent(view);
	int w = deco->w, h = deco->h;

	if (deco->transient) {
		bool inside = fx >= xi && fy >= yi && fx < xi + w && fy < yi + h;
		return inside || !deco->active ? DECO_NONE : DECO_FRAME;
	}

	int T = look.tab_width, F = look.frame;
	if (fx < T + 2) {
		if (in_button_zone(view, fx, fy, 0)) {
			return DECO_BUTTON;
		}
		if (!tab_bounding(fx, fy, deco->tab_height, deco->active)) {
			return DECO_NONE;
		}
		return DECO_TAB;
	}
	if (fy < TT + 2 && fx < w + T + 1) {
		return DECO_TAB;                        /* strip along the top */
	}
	if (!deco->active) {
		return DECO_NONE;
	}
	int cx = fx - xi, cy = fy - yi;
	if (cx >= w - F * 2 && cy >= h - F * 2 && cx < w && cy < h) {
		return DECO_RESIZE;
	}
	if (fx < xi && fy > h) {
		return DECO_RESIZE_V;
	}
	if (fy < yi && fx > w + xi - yi) {
		return DECO_RESIZE_H;
	}
	return DECO_FRAME;
}
