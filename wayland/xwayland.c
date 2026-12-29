/*
 * X11 programs, through Xwayland.
 *
 * wlroots runs the X server and plays the X window manager's part towards
 * it; here each X window becomes one of two things:
 *
 *  - a window like any other (struct view): framed, placed, focused by the
 *    same code as an xdg-shell window;
 *  - "unmanaged": menus, tooltips and other override-redirect windows, plus
 *    the window types wm2tj leaves alone on X11 too (docks, splash screens,
 *    notifications).  These sit where the program puts them, without a frame.
 *
 * Root coordinates of the X screen are layout coordinates, and an X window
 * is told where its client area is whenever it moves, so that the menus it
 * opens (in root coordinates) come up in the right place.
 */
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/util/log.h>
#include <wlr/xwayland.h>
#include <xcb/xcb_icccm.h>

#include "wm2tj-wl.h"

struct xview {
	struct view view;
	struct wl_list link;                /* xviews */
	struct wlr_xwayland_surface *xsurface;
	bool unmanaged;                     /* decided at each map */
	bool took_keyboard;                 /* unmanaged and has the keys */

	struct wl_listener associate;
	struct wl_listener dissociate;
	struct wl_listener destroy;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener request_configure;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener request_minimize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
	struct wl_listener request_activate;
	struct wl_listener set_title;
	struct wl_listener set_parent;
	struct wl_listener set_geometry;
	struct wl_listener request_sticky;
	struct wl_listener set_strut;
};

static bool is_managed(const struct xview *xv) {
	return xv->view.mapped && !xv->unmanaged;
}

static struct wl_list xviews;           /* every X window, for the dump */
static const struct view_impl xwl_impl;
static void tell_frame(struct xview *xv);
static void flush(void);

static struct xview *xview_from_view(const struct view *view) {
	struct xview *xv = wl_container_of(view, xv, view);
	return xv;
}

/* ---- what the rest of the compositor asks of a window ------------------ */

static const char *xwl_title(const struct view *view) {
	return xview_from_view(view)->xsurface->title;
}

static const char *xwl_app_id(const struct view *view) {
	return xview_from_view(view)->xsurface->class;
}

static struct wlr_surface *xwl_surface(const struct view *view) {
	return xview_from_view(view)->xsurface->surface;
}

static bool xwl_has_parent(const struct view *view) {
	return xview_from_view(view)->xsurface->parent != NULL;
}

static bool xwl_is_child_of(const struct view *view, const struct view *parent) {
	return parent->impl == &xwl_impl &&
		xview_from_view(view)->xsurface->parent ==
		xview_from_view(parent)->xsurface;
}

/* WM_NORMAL_HINTS; wlroots leaves -1 where the program gave none */
static void xwl_size_limits(const struct view *view,
		int *min_w, int *min_h, int *max_w, int *max_h) {
	const xcb_size_hints_t *hints = xview_from_view(view)->xsurface->size_hints;
	*min_w = *min_h = *max_w = *max_h = 0;
	if (!hints) {
		return;
	}
	if (hints->min_width > 0) *min_w = hints->min_width;
	if (hints->min_height > 0) *min_h = hints->min_height;
	if (hints->max_width > 0) *max_w = hints->max_width;
	if (hints->max_height > 0) *max_h = hints->max_height;
}

static void xwl_set_activated(struct view *view, bool activated) {
	wlr_xwayland_surface_activate(xview_from_view(view)->xsurface, activated);
}

static void xwl_set_size(struct view *view, int w, int h) {
	wlr_xwayland_surface_configure(xview_from_view(view)->xsurface,
		view->x, view->y, w, h);
}

static void xwl_set_state(struct view *view) {
	struct wlr_xwayland_surface *xs = xview_from_view(view)->xsurface;
	wlr_xwayland_surface_set_maximized(xs, view->maximized, view->maximized);
	wlr_xwayland_surface_set_fullscreen(xs, view->fullscreen);
	tell_frame(xview_from_view(view));
	flush();
}

static void xwl_kill(struct view *view) {
	xcb_connection_t *conn = wlr_xwayland_get_xwm_connection(view->server->xwayland);
	if (conn) {
		xcb_kill_client(conn, xview_from_view(view)->xsurface->window_id);
		xcb_flush(conn);
	}
}

static void xwl_set_hidden(struct view *view) {
	wlr_xwayland_surface_set_minimized(xview_from_view(view)->xsurface, view->hidden);
}

static void xwl_close(struct view *view) {
	wlr_xwayland_surface_close(xview_from_view(view)->xsurface);
}

/* WM_NORMAL_HINTS resize increments: xterm wants whole character cells */
static void xwl_snap_size(const struct view *view, int *w, int *h) {
	const xcb_size_hints_t *hints = xview_from_view(view)->xsurface->size_hints;
	if (!hints || !(hints->flags & XCB_ICCCM_SIZE_HINT_P_RESIZE_INC)) {
		return;
	}
	int base_w = hints->base_width > 0 ? hints->base_width : 0;
	int base_h = hints->base_height > 0 ? hints->base_height : 0;
	if (hints->width_inc > 1 && *w > base_w) {
		*w = base_w + (*w - base_w) / hints->width_inc * hints->width_inc;
	}
	if (hints->height_inc > 1 && *h > base_h) {
		*h = base_h + (*h - base_h) / hints->height_inc * hints->height_inc;
	}
}

/* the X server must know where the window is: programs place their menus
 * by it */
static void xwl_moved(struct view *view) {
	struct wlr_xwayland_surface *xs = xview_from_view(view)->xsurface;
	wlr_xwayland_surface_configure(xs, view->x, view->y, xs->width, xs->height);
}

static void xwl_raised(struct view *view) {
	wlr_xwayland_surface_restack(xview_from_view(view)->xsurface, NULL,
		XCB_STACK_MODE_ABOVE);
}

static const struct view_impl xwl_impl = {
	.kind = "x11",
	.title = xwl_title,
	.app_id = xwl_app_id,
	.surface = xwl_surface,
	.has_parent = xwl_has_parent,
	.is_child_of = xwl_is_child_of,
	.size_limits = xwl_size_limits,
	.set_activated = xwl_set_activated,
	.set_size = xwl_set_size,
	.set_state = xwl_set_state,
	.close = xwl_close,
	.kill = xwl_kill,
	.set_hidden = xwl_set_hidden,
	.moved = xwl_moved,
	.raised = xwl_raised,
	.snap_size = xwl_snap_size,
};

/* ---- which windows we leave alone -------------------------------------- */

static bool has_type(struct wlr_xwayland_surface *xs,
		enum wlr_xwayland_net_wm_window_type type) {
	return wlr_xwayland_surface_has_window_type(xs, type);
}

/* override-redirect, and the types WindowManager::isUnmanagedType lists */
static bool is_unmanaged(struct wlr_xwayland_surface *xs) {
	return xs->override_redirect ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DOCK) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DESKTOP) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_NOTIFICATION) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_SPLASH) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_TOOLTIP) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_POPUP_MENU) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) ||
		has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_MENU);
}

/* a dock goes over the windows but under a fullscreen one, a desktop under
 * them all, the rest (menus, tooltips) over everything */
static struct wlr_scene_tree *unmanaged_layer(struct server *server,
		struct wlr_xwayland_surface *xs) {
	if (xs->override_redirect) {
		return server->layer_unmanaged;
	}
	if (has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DOCK)) {
		return server->layers[ZWLR_LAYER_SHELL_V1_LAYER_TOP];
	}
	if (has_type(xs, WLR_XWAYLAND_NET_WM_WINDOW_TYPE_DESKTOP)) {
		return server->layers[ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM];
	}
	return server->layer_unmanaged;
}

/*
 * Where a new X11 window asks to be.
 *
 * A place the user gave (-geometry +X+Y) is for the corner of the frame.
 * A place the program chose is usually one it saved last time, and what it
 * saved is where its client area was: taking that for the frame would walk
 * the window down and right by a frame's width on every start.  Many
 * programs also claim 0,0 without meaning it, so that one does not count.
 */
static enum view_place asked_place(struct wlr_xwayland_surface *xs) {
	const xcb_size_hints_t *hints = xs->size_hints;
	if (!hints) {
		return VIEW_PLACE_AUTO;
	}
	if (hints->flags & XCB_ICCCM_SIZE_HINT_US_POSITION) {
		return VIEW_PLACE_FRAME;
	}
	if ((hints->flags & XCB_ICCCM_SIZE_HINT_P_POSITION) &&
			(xs->x != 0 || xs->y != 0)) {
		return VIEW_PLACE_CLIENT;
	}
	return VIEW_PLACE_AUTO;
}

/* ---- telling the X side ------------------------------------------------- */

/* wlroots says most of what a window manager says; the rest is here */
static struct {
	xcb_connection_t *conn;                 /* NULL until the server is up */
	xcb_window_t root;
	xcb_atom_t frame_extents, wm_desktop, number_of_desktops, current_desktop;
} x11;

static void set_cardinals(xcb_window_t window, xcb_atom_t atom, int n,
		const uint32_t *values) {
	if (x11.conn) {
		xcb_change_property(x11.conn, XCB_PROP_MODE_REPLACE, window, atom,
			XCB_ATOM_CARDINAL, 32, n, values);
	}
}

/* _NET_FRAME_EXTENTS: how much the frame adds on each side */
static void tell_frame(struct xview *xv) {
	struct view *view = &xv->view;
	uint32_t e[4] = { 0, 0, 0, 0 };         /* left, right, top, bottom */
	if (!view->fullscreen) {
		e[0] = deco_x_indent(view);
		e[2] = deco_y_indent(view);
		e[1] = view_is_transient(view) ? e[0] : 1;
		e[3] = view_is_transient(view) ? e[2] : 1;
	}
	set_cardinals(xv->xsurface->window_id, x11.frame_extents, 4, e);
}

static void tell_desktop(struct xview *xv) {
	uint32_t d = xv->view.sticky ? 0xffffffffu : (uint32_t)xv->view.desktop;
	set_cardinals(xv->xsurface->window_id, x11.wm_desktop, 1, &d);
}

static void flush(void) {
	if (x11.conn) {
		xcb_flush(x11.conn);
	}
}

/* ---- docks ------------------------------------------------------------- */

static void struts_changed(struct server *server) {
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		layers_arrange(output);
	}
}

/* _NET_WM_STRUT_PARTIAL counts from the edges of the whole X screen; take
 * off this monitor what reaches into it (WindowManager::recomputeStruts) */
void xwayland_apply_struts(struct server *server, const struct wlr_box *full,
		struct wlr_box *usable) {
	if (!server->xwayland) {
		return;
	}
	struct wlr_box all;
	wlr_output_layout_get_box(server->output_layout, NULL, &all);
	int x1 = usable->x, y1 = usable->y;
	int x2 = x1 + usable->width, y2 = y1 + usable->height;
	int fx2 = full->x + full->width, fy2 = full->y + full->height;
	struct xview *xv;
	wl_list_for_each(xv, &xviews, link) {
		const xcb_ewmh_wm_strut_partial_t *st = xv->xsurface->strut_partial;
		if (!st || !xv->view.mapped || !xv->unmanaged) {
			continue;
		}
		bool across_top = (int)st->top_start_x < fx2 && (int)st->top_end_x >= full->x;
		bool across_bottom = (int)st->bottom_start_x < fx2 &&
			(int)st->bottom_end_x >= full->x;
		bool down_left = (int)st->left_start_y < fy2 && (int)st->left_end_y >= full->y;
		bool down_right = (int)st->right_start_y < fy2 &&
			(int)st->right_end_y >= full->y;
		int top = all.y + (int)st->top, left = all.x + (int)st->left;
		int bottom = all.y + all.height - (int)st->bottom;
		int right = all.x + all.width - (int)st->right;
		if (st->top && across_top && top > y1 && top < fy2) y1 = top;
		if (st->bottom && across_bottom && bottom < y2 && bottom > full->y) y2 = bottom;
		if (st->left && down_left && left > x1 && left < fx2) x1 = left;
		if (st->right && down_right && right < x2 && right > full->x) x2 = right;
	}
	if (x2 - x1 >= 100 && y2 - y1 >= 100) {         /* never all of it */
		*usable = (struct wlr_box){ x1, y1, x2 - x1, y2 - y1 };
	}
}

/* ---- map and unmap ----------------------------------------------------- */

static void xview_commit(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, commit);
	struct wlr_surface *surface = xv->xsurface->surface;
	/* what it has drawn, which trails what it was asked for by a frame */
	view_resized(&xv->view, surface->current.width, surface->current.height);
}

static void xview_map(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, map);
	struct wlr_xwayland_surface *xs = xv->xsurface;
	struct view *view = &xv->view;
	struct server *server = view->server;

	xv->unmanaged = is_unmanaged(xs);
	view->w = xs->width;
	view->h = xs->height;

	if (xv->unmanaged) {
		/* no node.data: the pointer code sees a bare surface */
		view->scene_tree = wlr_scene_tree_create(unmanaged_layer(server, xs));
		view->surface_tree =
			wlr_scene_subsurface_tree_create(view->scene_tree, xs->surface);
		view->x = xs->x;
		view->y = xs->y;
		wlr_scene_node_set_position(&view->scene_tree->node, xs->x, xs->y);
		view->mapped = true;
		/* dmenu and its kind: a window of no type that wants the keys */
		if (xs->override_redirect &&
				wlr_xwayland_surface_override_redirect_wants_focus(xs)) {
			xv->took_keyboard = true;
			server->unmanaged_focus = xs->surface;
			server_keyboard_enter(server, xs->surface);
		}
		if (xs->strut_partial) {
			struts_changed(server);
		}
		return;
	}

	view->scene_tree = wlr_scene_tree_create(server->layer_views);
	view->scene_tree->node.data = view;
	wlr_scene_node_set_enabled(&view->scene_tree->node, false);
	view->surface_tree =
		wlr_scene_subsurface_tree_create(view->scene_tree, xs->surface);
	view->deco = (struct deco){0};
	deco_create(view);

	xv->commit.notify = xview_commit;
	wl_signal_add(&xs->surface->events.commit, &xv->commit);

	enum view_place place = asked_place(xs);
	if (place != VIEW_PLACE_AUTO) {
		view->x = xs->x;
		view->y = xs->y;
	}
	view->sticky = xs->sticky;
	view_map(view, place);
	tell_frame(xv);
	tell_desktop(xv);
	flush();

	if (xs->fullscreen) {
		view_set_fullscreen(view, true);
	} else if (xs->maximized_vert && xs->maximized_horz) {
		view_set_maximized(view, true);
	}
}

static void xview_unmap(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, unmap);
	struct view *view = &xv->view;
	struct server *server = view->server;

	if (!view->mapped) {
		return;
	}
	if (xv->unmanaged) {
		view->mapped = false;
		if (xv->took_keyboard) {
			xv->took_keyboard = false;
			server->unmanaged_focus = NULL;
			server_refocus(server);
		}
		if (xv->xsurface->strut_partial) {
			struts_changed(server);
		}
	} else {
		wl_list_remove(&xv->commit.link);
		view_unmap(view);
		deco_destroy(view);
	}
	wlr_scene_node_destroy(&view->scene_tree->node);
	view->scene_tree = view->surface_tree = NULL;
}

/* the X window has its wl_surface from here until "dissociate" */
static void xview_associate(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, associate);
	struct wlr_surface *surface = xv->xsurface->surface;
	xv->map.notify = xview_map;
	wl_signal_add(&surface->events.map, &xv->map);
	xv->unmap.notify = xview_unmap;
	wl_signal_add(&surface->events.unmap, &xv->unmap);

	/* The X server's message that ties the two together can arrive after the
	 * window's first picture.  wlroots maps on the next commit only, and a
	 * window that has nothing more to draw would never show up. */
	if (wlr_surface_has_buffer(surface) && !surface->mapped) {
		wlr_surface_map(surface);
	}
}

static void xview_dissociate(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, dissociate);
	wl_list_remove(&xv->map.link);
	wl_list_remove(&xv->unmap.link);
}

static void xview_destroy(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, destroy);
	struct server *server = xv->view.server;

	if (xv->took_keyboard) {
		server->unmanaged_focus = NULL;
		server_refocus(server);
	}
	wl_list_remove(&xv->associate.link);
	wl_list_remove(&xv->dissociate.link);
	wl_list_remove(&xv->destroy.link);
	wl_list_remove(&xv->request_configure.link);
	wl_list_remove(&xv->request_move.link);
	wl_list_remove(&xv->request_resize.link);
	wl_list_remove(&xv->request_minimize.link);
	wl_list_remove(&xv->request_maximize.link);
	wl_list_remove(&xv->request_fullscreen.link);
	wl_list_remove(&xv->request_activate.link);
	wl_list_remove(&xv->set_title.link);
	wl_list_remove(&xv->set_parent.link);
	wl_list_remove(&xv->set_geometry.link);
	wl_list_remove(&xv->request_sticky.link);
	wl_list_remove(&xv->set_strut.link);
	wl_list_remove(&xv->link);
	free(xv);
}

/* ---- what the program asks for ----------------------------------------- */

static void xview_request_configure(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_configure);
	struct wlr_xwayland_surface_configure_event *event = data;
	struct wlr_xwayland_surface *xs = xv->xsurface;
	struct view *view = &xv->view;

	if (!is_managed(xv)) {
		/* not on the screen yet, or not ours to arrange: as it likes */
		wlr_xwayland_surface_configure(xs, event->x, event->y,
			event->width, event->height);
		if (view->mapped) {
			view->x = event->x;
			view->y = event->y;
			wlr_scene_node_set_position(&view->scene_tree->node,
				event->x, event->y);
		}
		return;
	}
	/* a maximized window stays as it is */
	if (view->maximized || view->fullscreen) {
		wlr_xwayland_surface_configure(xs, view->x, view->y,
			xs->width, xs->height);
		return;
	}
	/* A program may move its own window (Client::eventConfigureRequest),
	 * within reason; its size is its own business (a terminal changing
	 * its font).  Either way it is told what it got. */
	if (event->mask & (XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y)) {
		view_request_position(view,
			event->mask & XCB_CONFIG_WINDOW_X ? event->x : view->x,
			event->mask & XCB_CONFIG_WINDOW_Y ? event->y : view->y);
	}
	wlr_xwayland_surface_configure(xs, view->x, view->y,
		event->width, event->height);
}

/* an unmanaged window moved itself */
static void xview_set_geometry(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, set_geometry);
	struct wlr_xwayland_surface *xs = xv->xsurface;
	struct view *view = &xv->view;
	if (view->mapped && xv->unmanaged) {
		view->x = xs->x;
		view->y = xs->y;
		view->w = xs->width;
		view->h = xs->height;
		wlr_scene_node_set_position(&view->scene_tree->node, xs->x, xs->y);
	}
}

/* _NET_WM_MOVERESIZE: a title bar the program draws itself */
static void xview_request_move(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_move);
	if (is_managed(xv)) {
		view_begin_move(&xv->view);
	}
}

static void xview_request_resize(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_resize);
	struct wlr_xwayland_resize_event *event = data;
	if (is_managed(xv)) {
		view_begin_resize(&xv->view, event->edges);
	}
}

/* a program's own minimize button: the window goes onto the menu */
static void xview_request_minimize(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_minimize);
	struct wlr_xwayland_minimize_event *event = data;
	if (!is_managed(xv)) {
		return;
	}
	if (event->minimize) {
		view_hide(&xv->view);
	} else {
		view_unhide(&xv->view);
	}
}

static void xview_request_maximize(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_maximize);
	struct wlr_xwayland_surface *xs = xv->xsurface;
	if (is_managed(xv)) {
		view_set_maximized(&xv->view, xs->maximized_vert && xs->maximized_horz);
	}
}

static void xview_request_fullscreen(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_fullscreen);
	if (is_managed(xv)) {
		view_set_fullscreen(&xv->view, xv->xsurface->fullscreen);
	}
}

/* _NET_ACTIVE_WINDOW: the program (or a pager) wants this window in front */
static void xview_request_activate(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_activate);
	if (!is_managed(xv)) {
		return;
	}
	view_bring_forward(&xv->view);
}

/* "on all desktops", from the program or a pager */
static void xview_request_sticky(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, request_sticky);
	struct view *view = &xv->view;
	if (!is_managed(xv)) {
		return;
	}
	bool sticky = xv->xsurface->sticky;
	wlr_xwayland_surface_set_sticky(xv->xsurface, sticky);
	if (view->sticky != sticky) {
		view->sticky = sticky;
		view->desktop = view->server->current_desktop;
		taskbar_update_outputs(view);
		tell_desktop(xv);
		flush();
		desktops_update(view->server);
	}
}

static void xview_set_strut(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, set_strut);
	if (xv->view.mapped && xv->unmanaged) {
		struts_changed(xv->view.server);
	}
}

static void xview_set_title(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, set_title);
	if (is_managed(xv)) {
		deco_update(&xv->view);
	}
}

static void xview_set_parent(struct wl_listener *listener, void *data) {
	struct xview *xv = wl_container_of(listener, xv, set_parent);
	if (is_managed(xv)) {
		deco_update(&xv->view);
	}
}

/* ---- the X server ------------------------------------------------------ */

static void handle_new_surface(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, new_xwayland_surface);
	struct wlr_xwayland_surface *xs = data;

	struct xview *xv = calloc(1, sizeof(*xv));
	view_init(&xv->view, server, &xwl_impl);
	xv->xsurface = xs;
	xs->data = xv;
	wl_list_insert(&xviews, &xv->link);

	xv->associate.notify = xview_associate;
	wl_signal_add(&xs->events.associate, &xv->associate);
	xv->dissociate.notify = xview_dissociate;
	wl_signal_add(&xs->events.dissociate, &xv->dissociate);
	xv->destroy.notify = xview_destroy;
	wl_signal_add(&xs->events.destroy, &xv->destroy);
	xv->request_configure.notify = xview_request_configure;
	wl_signal_add(&xs->events.request_configure, &xv->request_configure);
	xv->request_move.notify = xview_request_move;
	wl_signal_add(&xs->events.request_move, &xv->request_move);
	xv->request_resize.notify = xview_request_resize;
	wl_signal_add(&xs->events.request_resize, &xv->request_resize);
	xv->request_minimize.notify = xview_request_minimize;
	wl_signal_add(&xs->events.request_minimize, &xv->request_minimize);
	xv->request_maximize.notify = xview_request_maximize;
	wl_signal_add(&xs->events.request_maximize, &xv->request_maximize);
	xv->request_fullscreen.notify = xview_request_fullscreen;
	wl_signal_add(&xs->events.request_fullscreen, &xv->request_fullscreen);
	xv->request_activate.notify = xview_request_activate;
	wl_signal_add(&xs->events.request_activate, &xv->request_activate);
	xv->set_title.notify = xview_set_title;
	wl_signal_add(&xs->events.set_title, &xv->set_title);
	xv->set_parent.notify = xview_set_parent;
	wl_signal_add(&xs->events.set_parent, &xv->set_parent);
	xv->set_geometry.notify = xview_set_geometry;
	wl_signal_add(&xs->events.set_geometry, &xv->set_geometry);
	xv->request_sticky.notify = xview_request_sticky;
	wl_signal_add(&xs->events.request_sticky, &xv->request_sticky);
	xv->set_strut.notify = xview_set_strut;
	wl_signal_add(&xs->events.set_strut_partial, &xv->set_strut);
}

void xwayland_update_desktops(struct server *server) {
	if (!x11.conn) {
		return;
	}
	uint32_t n = server->desktop_count, cur = server->current_desktop;
	set_cardinals(x11.root, x11.number_of_desktops, 1, &n);
	set_cardinals(x11.root, x11.current_desktop, 1, &cur);
	struct xview *xv;
	wl_list_for_each(xv, &xviews, link) {
		if (xv->view.mapped && !xv->unmanaged) {
			tell_desktop(xv);
		}
	}
	xwayland_update_workarea(server);
	flush();
}

/* _NET_WORKAREA: one box per desktop.  With several monitors one box cannot
 * say what the bars leave on each; then it is all of the screen. */
void xwayland_update_workarea(struct server *server) {
	if (!x11.conn) {
		return;
	}
	struct wlr_box area, areas[DESKTOPS_MAX];
	wlr_output_layout_get_box(server->output_layout, NULL, &area);
	struct output *output, *only = NULL;
	int n = 0;
	wl_list_for_each(output, &server->outputs, link) {
		if (wlr_output_layout_get(server->output_layout, output->wlr_output)) {
			only = output;
			++n;
		}
	}
	if (n == 1 && !wlr_box_empty(&only->usable)) {
		area = only->usable;
	}
	for (int i = 0; i < server->desktop_count; ++i) {
		areas[i] = area;
	}
	wlr_xwayland_set_workareas(server->xwayland, areas, server->desktop_count);
}

/* wmctrl -s 1, wmctrl -r ... -t 1: what wlroots does not know about */
static bool handle_x_event(struct wlr_xwayland *xwayland,
		xcb_generic_event_t *event) {
	struct server *server = xwayland->data;
	if ((event->response_type & 0x7f) != XCB_CLIENT_MESSAGE) {
		return false;
	}
	xcb_client_message_event_t *m = (xcb_client_message_event_t *)event;
	if (m->type == x11.current_desktop && x11.current_desktop) {
		if (m->data.data32[0] < (uint32_t)server->desktop_count && !server->locked) {
			desktop_switch(server, m->data.data32[0]);
		}
		return true;
	}
	if (m->type == x11.wm_desktop && x11.wm_desktop) {
		struct xview *xv;
		wl_list_for_each(xv, &xviews, link) {
			if (xv->xsurface->window_id == m->window && is_managed(xv) &&
					m->data.data32[0] < (uint32_t)server->desktop_count) {
				view_to_desktop(&xv->view, m->data.data32[0]);
				break;
			}
		}
		return true;
	}
	return false;
}

static xcb_atom_t intern(const char *name) {
	xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(x11.conn,
		xcb_intern_atom(x11.conn, 0, strlen(name), name), NULL);
	xcb_atom_t atom = reply ? reply->atom : XCB_ATOM_NONE;
	free(reply);
	return atom;
}

static void x11_connect(struct server *server) {
	x11.conn = wlr_xwayland_get_xwm_connection(server->xwayland);
	if (!x11.conn) {
		return;
	}
	x11.root = xcb_setup_roots_iterator(xcb_get_setup(x11.conn)).data->root;
	x11.frame_extents = intern("_NET_FRAME_EXTENTS");
	x11.wm_desktop = intern("_NET_WM_DESKTOP");
	x11.number_of_desktops = intern("_NET_NUMBER_OF_DESKTOPS");
	x11.current_desktop = intern("_NET_CURRENT_DESKTOP");
	const xcb_atom_t more[] = { x11.frame_extents, x11.wm_desktop,
		x11.number_of_desktops, x11.current_desktop };
	xcb_change_property(x11.conn, XCB_PROP_MODE_APPEND, x11.root,
		intern("_NET_SUPPORTED"), XCB_ATOM_ATOM, 32, 4, more);
	xwayland_update_desktops(server);
}

/* the X server is up: hand it the seat, and an arrow for the places where
 * X programs set no pointer of their own */
static void handle_ready(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, xwayland_ready);
	wlr_xwayland_set_seat(server->xwayland, server->seat);
	x11_connect(server);

	wlr_xcursor_manager_load(server->cursor_mgr, 1);
	struct wlr_xcursor *xcursor =
		wlr_xcursor_manager_get_xcursor(server->cursor_mgr, "default", 1);
	if (xcursor && xcursor->image_count > 0) {
		struct wlr_xcursor_image *image = xcursor->images[0];
		wlr_xwayland_set_cursor(server->xwayland, image->buffer,
			image->width * 4, image->width, image->height,
			image->hotspot_x, image->hotspot_y);
	}
}

void xwayland_init(struct server *server) {
	wl_list_init(&xviews);
	const char *off = getenv("WM2TJ_NO_XWAYLAND");
	if (off && *off) {
		return;
	}
	/* lazy: the X server starts when the first X program connects */
	server->xwayland = wlr_xwayland_create(server->wl_display,
		server->compositor, true);
	if (!server->xwayland) {
		wlr_log(WLR_ERROR, "Xwayland did not start: no X11 programs");
		return;
	}
	server->xwayland->data = server;
	server->xwayland->user_event_handler = handle_x_event;
	server->xwayland_ready.notify = handle_ready;
	wl_signal_add(&server->xwayland->events.ready, &server->xwayland_ready);
	server->new_xwayland_surface.notify = handle_new_surface;
	wl_signal_add(&server->xwayland->events.new_surface,
		&server->new_xwayland_surface);
	setenv("DISPLAY", server->xwayland->display_name, true);
}

void xwayland_finish(struct server *server) {
	if (!server->xwayland) {
		return;
	}
	x11.conn = NULL;
	wl_list_remove(&server->xwayland_ready.link);
	wl_list_remove(&server->new_xwayland_surface.link);
	wlr_xwayland_destroy(server->xwayland);
	server->xwayland = NULL;
}

/* for the tests: the windows that are on the screen but not ours */
void xwayland_dump(struct server *server, FILE *f) {
	struct xview *xv;
	wl_list_for_each(xv, &xviews, link) {
		if (xv->view.mapped && xv->unmanaged) {
			const char *title = xv->xsurface->title;
			fprintf(f, "unmanaged x=%d y=%d w=%d h=%d override=%d keys=%d title=%s\n",
				xv->view.x, xv->view.y, xv->view.w, xv->view.h,
				xv->xsurface->override_redirect, xv->took_keyboard,
				title ? title : "");
		}
	}
}
