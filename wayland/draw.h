/* Drawing helpers shared by the frame (deco.c) and the menu (menu.c). */
#ifndef WM2TJ_DRAW_H
#define WM2TJ_DRAW_H

#include <cairo.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <wlr/types/wlr_buffer.h>

/* a wlr_buffer over a cairo image surface (ARGB32) */
struct pix_buffer {
	struct wlr_buffer base;
	cairo_surface_t *surface;
};

struct pix_buffer *pix_buffer_create(int width, int height);
/* w x h on the layout; draw with cairo_scale(cr, deco_scale(), ...) and give
 * the scene node that size */
struct pix_buffer *pix_buffer_create_scaled(int w, int h);
uint32_t pix_pack(const float c[4]);

/* an Xft name ("Family:style=Bold:pixelsize=13", "Hack-11") for Pango */
PangoFontDescription *font_from_xft_name(const char *name);
PangoContext *draw_pango_context(void);
/* ascent + descent in pixels */
int font_height(PangoFontDescription *font, int *ascent);

/* Border::edgePixel: the colour of the line down the left of the frame */
bool deco_edge_colour(float rgba[4]);
void deco_border_colour(float rgba[4]);

#endif
