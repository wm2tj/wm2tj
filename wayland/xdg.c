/*
 * xdg-shell: the windows of native Wayland programs, their popups, and the
 * negotiation over who draws the frame (always us).
 */
#include <stdlib.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_shell.h>

#include "wm2tj-wl.h"

struct xdg_view {
	struct view view;
	struct wlr_xdg_toplevel *toplevel;
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wlr_scene_tree *content_tree;    /* the surface without its popups */

	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
	struct wl_listener set_title;
	struct wl_listener request_minimize;
	struct wl_listener set_parent;
};

struct popup {
	struct wlr_xdg_popup *xdg_popup;
	struct server *server;
	struct wl_listener commit;
	struct wl_listener destroy;
};

struct decoration {
	struct wlr_xdg_toplevel_decoration_v1 *wlr;
	struct wl_listener request_mode;
	struct wl_listener destroy;
};

static const struct view_impl xdg_impl;

static struct xdg_view *xdg_view_from_view(const struct view *view) {
	struct xdg_view *xv = wl_container_of(view, xv, view);
	return xv;
}

/* ---- what the rest of the compositor asks of a window ------------------ */

static const char *xdg_title(const struct view *view) {
	return xdg_view_from_view(view)->toplevel->title;
}

static const char *xdg_app_id(const struct view *view) {
	return xdg_view_from_view(view)->toplevel->app_id;
}

static struct wlr_surface *xdg_surface(const struct view *view) {
	return xdg_view_from_view(view)->toplevel->base->surface;
}

static bool xdg_has_parent(const struct view *view) {
	return xdg_view_from_view(view)->toplevel->parent != NULL;
}

static bool xdg_is_child_of(const struct view *view, const struct view *parent) {
	return parent->impl == &xdg_impl &&
		xdg_view_from_view(view)->toplevel->parent ==
		xdg_view_from_view(parent)->toplevel;
}

static void xdg_size_limits(const struct view *view,
		int *min_w, int *min_h, int *max_w, int *max_h) {
	const struct wlr_xdg_toplevel_state *state =
		&xdg_view_from_view(view)->toplevel->current;
	*min_w = state->min_width;
	*min_h = state->min_height;
	*max_w = state->max_width;
	*max_h = state->max_height;
}

static void xdg_set_activated(struct view *view, bool activated) {
	wlr_xdg_toplevel_set_activated(xdg_view_from_view(view)->toplevel, activated);
}

static void xdg_set_size(struct view *view, int w, int h) {
	wlr_xdg_toplevel_set_size(xdg_view_from_view(view)->toplevel, w, h);
}

static void xdg_set_state(struct view *view) {
	struct wlr_xdg_toplevel *toplevel = xdg_view_from_view(view)->toplevel;
	wlr_xdg_toplevel_set_maximized(toplevel, view->maximized);
	wlr_xdg_toplevel_set_fullscreen(toplevel, view->fullscreen);
}

static void xdg_close(struct view *view) {
	wlr_xdg_toplevel_send_close(xdg_view_from_view(view)->toplevel);
}

/* its connection is cut, as XKillClient does under X11 */
static void xdg_kill(struct view *view) {
	wl_client_destroy(wl_resource_get_client(
		xdg_view_from_view(view)->toplevel->resource));
}

static const struct view_impl xdg_impl = {
	.kind = "xdg",
	.title = xdg_title,
	.app_id = xdg_app_id,
	.surface = xdg_surface,
	.has_parent = xdg_has_parent,
	.is_child_of = xdg_is_child_of,
	.size_limits = xdg_size_limits,
	.set_activated = xdg_set_activated,
	.set_size = xdg_set_size,
	.set_state = xdg_set_state,
	.close = xdg_close,
	.kill = xdg_kill,
};

/* ---- toplevels --------------------------------------------------------- */

/* the size the client settled on; shadows a client draws outside its
 * window geometry are cut off, the frame sits right against the window */
static void update_geometry(struct xdg_view *xv) {
	struct wlr_box *geo = &xv->toplevel->base->geometry;
	if (geo->width <= 0 || geo->height <= 0) {
		return;
	}
	wlr_scene_subsurface_tree_set_clip(&xv->content_tree->node, geo);
	view_resized(&xv->view, geo->width, geo->height);
}

static void toplevel_map(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, map);
	update_geometry(xv);
	view_map(&xv->view, VIEW_PLACE_AUTO);

	if (xv->toplevel->requested.fullscreen) {
		view_set_fullscreen(&xv->view, true);
	} else if (xv->toplevel->requested.maximized) {
		view_set_maximized(&xv->view, true);
	}
}

static void toplevel_unmap(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, unmap);
	view_unmap(&xv->view);
}

static void toplevel_commit(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, commit);
	struct wlr_xdg_toplevel *toplevel = xv->toplevel;

	if (toplevel->base->initial_commit) {
		/* the client picks its size.  "Tiled" on every edge is how a
		 * client is told to drop its own shadow and rounded corners. */
		wlr_xdg_toplevel_set_tiled(toplevel, WLR_EDGE_TOP | WLR_EDGE_BOTTOM |
			WLR_EDGE_LEFT | WLR_EDGE_RIGHT);
		if (xv->decoration) {
			wlr_xdg_toplevel_decoration_v1_set_mode(xv->decoration,
				WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
		}
		wlr_xdg_toplevel_set_size(toplevel, 0, 0);
		return;
	}
	if (xv->view.mapped) {
		update_geometry(xv);
	}
}

static void toplevel_destroy(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, destroy);

	wl_list_remove(&xv->map.link);
	wl_list_remove(&xv->unmap.link);
	wl_list_remove(&xv->commit.link);
	wl_list_remove(&xv->destroy.link);
	wl_list_remove(&xv->request_move.link);
	wl_list_remove(&xv->request_resize.link);
	wl_list_remove(&xv->request_maximize.link);
	wl_list_remove(&xv->request_fullscreen.link);
	wl_list_remove(&xv->request_minimize.link);
	wl_list_remove(&xv->set_title.link);
	wl_list_remove(&xv->set_parent.link);

	if (xv->decoration) {
		/* a client that is cut off (it crashed, or was killed) goes in
		 * any order: the decoration may outlive the window */
		xv->decoration->data = NULL;
	}
	deco_destroy(&xv->view);
	wlr_scene_node_destroy(&xv->view.scene_tree->node);
	free(xv);
}

/* The serial shows the request answers a press this client really got. */
static void toplevel_request_move(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, request_move);
	struct wlr_xdg_toplevel_move_event *event = data;
	if (wlr_seat_validate_pointer_grab_serial(xv->view.server->seat,
			xv->toplevel->base->surface, event->serial)) {
		view_begin_move(&xv->view);
	}
}

static void toplevel_request_resize(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, request_resize);
	struct wlr_xdg_toplevel_resize_event *event = data;
	if (wlr_seat_validate_pointer_grab_serial(xv->view.server->seat,
			xv->toplevel->base->surface, event->serial)) {
		view_begin_resize(&xv->view, event->edges);
	}
}

/* xdg-shell wants an answer to these even when nothing changes */
static void toplevel_request_maximize(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, request_maximize);
	view_set_maximized(&xv->view, xv->toplevel->requested.maximized);
	if (xv->toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(xv->toplevel->base);
	}
}

static void toplevel_request_fullscreen(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, request_fullscreen);
	view_set_fullscreen(&xv->view, xv->toplevel->requested.fullscreen);
	if (xv->toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(xv->toplevel->base);
	}
}

static void toplevel_request_minimize(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, request_minimize);
	if (xv->toplevel->requested.minimized) {
		view_hide(&xv->view);
	}
}

static void toplevel_set_title(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, set_title);
	deco_update(&xv->view);
}

static void toplevel_set_parent(struct wl_listener *listener, void *data) {
	struct xdg_view *xv = wl_container_of(listener, xv, set_parent);
	deco_update(&xv->view);
}

static void handle_new_toplevel(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, new_xdg_toplevel);
	struct wlr_xdg_toplevel *toplevel = data;

	struct xdg_view *xv = calloc(1, sizeof(*xv));
	struct view *view = &xv->view;
	view_init(view, server, &xdg_impl);
	xv->toplevel = toplevel;

	/* scene_tree sits at the top left of the client area; the frame hangs
	 * off it to the left and above */
	view->scene_tree = wlr_scene_tree_create(server->layer_views);
	view->scene_tree->node.data = view;
	wlr_scene_node_set_enabled(&view->scene_tree->node, false);
	view->surface_tree =
		wlr_scene_xdg_surface_create(view->scene_tree, toplevel->base);
	/* its first child is the surface with its subsurfaces; popups are
	 * added beside it later */
	struct wlr_scene_node *content =
		wl_container_of(view->surface_tree->children.next, content, link);
	xv->content_tree = wlr_scene_tree_from_node(content);
	/* popups and ime.c find the window's place through this */
	toplevel->base->data = view->surface_tree;
	deco_create(view);

	xv->map.notify = toplevel_map;
	wl_signal_add(&toplevel->base->surface->events.map, &xv->map);
	xv->unmap.notify = toplevel_unmap;
	wl_signal_add(&toplevel->base->surface->events.unmap, &xv->unmap);
	xv->commit.notify = toplevel_commit;
	wl_signal_add(&toplevel->base->surface->events.commit, &xv->commit);
	xv->destroy.notify = toplevel_destroy;
	wl_signal_add(&toplevel->events.destroy, &xv->destroy);

	xv->request_move.notify = toplevel_request_move;
	wl_signal_add(&toplevel->events.request_move, &xv->request_move);
	xv->request_resize.notify = toplevel_request_resize;
	wl_signal_add(&toplevel->events.request_resize, &xv->request_resize);
	xv->request_maximize.notify = toplevel_request_maximize;
	wl_signal_add(&toplevel->events.request_maximize, &xv->request_maximize);
	xv->request_fullscreen.notify = toplevel_request_fullscreen;
	wl_signal_add(&toplevel->events.request_fullscreen, &xv->request_fullscreen);
	xv->request_minimize.notify = toplevel_request_minimize;
	wl_signal_add(&toplevel->events.request_minimize, &xv->request_minimize);
	xv->set_title.notify = toplevel_set_title;
	wl_signal_add(&toplevel->events.set_title, &xv->set_title);
	xv->set_parent.notify = toplevel_set_parent;
	wl_signal_add(&toplevel->events.set_parent, &xv->set_parent);
}

/* ---- decoration negotiation --------------------------------------------
 * Clients that ask are told the server draws the frame.  Clients that never
 * ask (GTK header bars) keep their own bar and get the tab beside it, as
 * they do under wm2tj on X11. */

static struct xdg_view *xdg_view_from_toplevel(struct wlr_xdg_toplevel *toplevel) {
	struct wlr_scene_tree *tree = toplevel->base->data;
	if (!tree) {
		return NULL;
	}
	struct view *view = tree->node.parent->node.data;
	return xdg_view_from_view(view);
}

static void decoration_request_mode(struct wl_listener *listener, void *data) {
	struct decoration *deco = wl_container_of(listener, deco, request_mode);
	if (deco->wlr->toplevel->base->initialized) {
		wlr_xdg_toplevel_decoration_v1_set_mode(deco->wlr,
			WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	}
}

static void decoration_destroy(struct wl_listener *listener, void *data) {
	struct decoration *deco = wl_container_of(listener, deco, destroy);
	struct xdg_view *xv = deco->wlr->data;
	if (xv) {
		xv->decoration = NULL;
	}
	wl_list_remove(&deco->request_mode.link);
	wl_list_remove(&deco->destroy.link);
	free(deco);
}

static void handle_new_decoration(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_decoration_v1 *wlr = data;

	struct decoration *deco = calloc(1, sizeof(*deco));
	deco->wlr = wlr;
	struct xdg_view *xv = xdg_view_from_toplevel(wlr->toplevel);
	wlr->data = xv;
	if (xv) {
		xv->decoration = wlr;
	}
	deco->request_mode.notify = decoration_request_mode;
	wl_signal_add(&wlr->events.request_mode, &deco->request_mode);
	deco->destroy.notify = decoration_destroy;
	wl_signal_add(&wlr->events.destroy, &deco->destroy);
	decoration_request_mode(&deco->request_mode, NULL);
}

/* ---- popups ------------------------------------------------------------ */

static void popup_commit(struct wl_listener *listener, void *data) {
	struct popup *popup = wl_container_of(listener, popup, commit);
	if (!popup->xdg_popup->base->initial_commit) {
		return;
	}
	/* keep it on the monitor its window is on */
	struct wlr_scene_tree *tree = popup->xdg_popup->base->data;
	int lx, ly;
	wlr_scene_node_coords(&tree->node.parent->node, &lx, &ly);
	struct wlr_box mon;
	server_output_box(popup->server, lx, ly, false, &mon);
	mon.x -= lx;
	mon.y -= ly;
	wlr_xdg_popup_unconstrain_from_box(popup->xdg_popup, &mon);
}

static void popup_destroy(struct wl_listener *listener, void *data) {
	struct popup *popup = wl_container_of(listener, popup, destroy);
	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->destroy.link);
	free(popup);
}

static void handle_new_popup(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, new_xdg_popup);
	struct wlr_xdg_popup *xdg_popup = data;

	struct wlr_scene_tree *parent_tree = NULL;
	struct wlr_xdg_surface *parent =
		wlr_xdg_surface_try_from_wlr_surface(xdg_popup->parent);
	if (parent) {
		parent_tree = parent->data;
	} else if (xdg_popup->parent) {
		/* a bar's menu */
		struct wlr_layer_surface_v1 *layer =
			wlr_layer_surface_v1_try_from_wlr_surface(xdg_popup->parent);
		if (layer && layer->data) {
			parent_tree = layer_scene_tree(layer->data);
		}
	}
	if (!parent_tree) {
		return;
	}
	struct popup *popup = calloc(1, sizeof(*popup));
	popup->xdg_popup = xdg_popup;
	popup->server = server;
	xdg_popup->base->data =
		wlr_scene_xdg_surface_create(parent_tree, xdg_popup->base);

	popup->commit.notify = popup_commit;
	wl_signal_add(&xdg_popup->base->surface->events.commit, &popup->commit);
	popup->destroy.notify = popup_destroy;
	wl_signal_add(&xdg_popup->events.destroy, &popup->destroy);
}

/* ---- setup ------------------------------------------------------------- */

void xdg_init(struct server *server) {
	server->xdg_shell = wlr_xdg_shell_create(server->wl_display, 3);
	server->new_xdg_toplevel.notify = handle_new_toplevel;
	wl_signal_add(&server->xdg_shell->events.new_toplevel,
		&server->new_xdg_toplevel);
	server->new_xdg_popup.notify = handle_new_popup;
	wl_signal_add(&server->xdg_shell->events.new_popup, &server->new_xdg_popup);

	/* the frame is the server's: xdg-decoration for those who ask, the
	 * KDE protocol for GTK 3 */
	struct wlr_xdg_decoration_manager_v1 *decoration =
		wlr_xdg_decoration_manager_v1_create(server->wl_display);
	server->new_xdg_decoration.notify = handle_new_decoration;
	wl_signal_add(&decoration->events.new_toplevel_decoration,
		&server->new_xdg_decoration);
	wlr_server_decoration_manager_set_default_mode(
		wlr_server_decoration_manager_create(server->wl_display),
		WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
}

void xdg_finish(struct server *server) {
	wl_list_remove(&server->new_xdg_toplevel.link);
	wl_list_remove(&server->new_xdg_popup.link);
	wl_list_remove(&server->new_xdg_decoration.link);
}
