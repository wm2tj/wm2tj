/*
 * wlr-layer-shell: bars, wallpapers, launchers and notifications are clients
 * that ask for a place on a layer of an output rather than for a window.
 * What a bar reserves (its exclusive zone) is taken off the output's usable
 * area; that is the Wayland counterpart of a dock's strut under wm2tj on X11.
 */
#include <stdlib.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>

#include "wm2tj-wl.h"

struct layer_surface {
	struct wl_list link;                /* server.layer_surfaces */
	struct server *server;
	struct output *output;              /* NULL once the output is gone */
	struct wlr_layer_surface_v1 *wlr;
	struct wlr_scene_layer_surface_v1 *scene;
	enum zwlr_layer_shell_v1_layer layer;
	bool mapped;

	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
};

struct layer_surface *layer_surface_from_surface(struct wlr_surface *surface) {
	while (surface) {
		surface = wlr_surface_get_root_surface(surface);
		struct wlr_layer_surface_v1 *layer =
			wlr_layer_surface_v1_try_from_wlr_surface(surface);
		if (layer) {
			return layer->data;
		}
		/* a popup: look at what it popped up from */
		struct wlr_xdg_surface *xdg = wlr_xdg_surface_try_from_wlr_surface(surface);
		if (!xdg || xdg->role != WLR_XDG_SURFACE_ROLE_POPUP || !xdg->popup) {
			return NULL;
		}
		surface = xdg->popup->parent;
	}
	return NULL;
}

struct wlr_scene_tree *layer_scene_tree(struct layer_surface *layer) {
	return layer->scene->tree;
}

static void give_keyboard(struct layer_surface *layer) {
	struct server *server = layer->server;
	server->focused_layer = layer;
	server_keyboard_enter(server, layer->wlr->surface);
}

void layers_refocus(struct server *server) {
	if (server->focused_layer && server->focused_layer->mapped) {
		server_keyboard_enter(server, server->focused_layer->wlr->surface);
	}
}

/* A launcher or a lock screen asks for all the keys while it is up. */
static void update_focus(struct server *server) {
	struct layer_surface *layer, *exclusive = NULL;
	wl_list_for_each(layer, &server->layer_surfaces, link) {
		if (layer->mapped && layer->layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP &&
				layer->wlr->current.keyboard_interactive ==
				ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
				(!exclusive || layer->layer > exclusive->layer)) {
			exclusive = layer;
		}
	}
	if (exclusive) {
		if (server->focused_layer != exclusive) {
			give_keyboard(exclusive);
		}
		return;
	}
	struct layer_surface *focused = server->focused_layer;
	if (focused && (!focused->mapped || focused->wlr->current.keyboard_interactive ==
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE)) {
		server->focused_layer = NULL;
		server_refocus(server);
	}
}

void layers_handle_click(struct server *server, struct layer_surface *layer) {
	if (layer && layer->mapped && layer->wlr->current.keyboard_interactive !=
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
		if (server->focused_layer != layer) {
			give_keyboard(layer);
		}
		return;
	}
	/* a click somewhere else takes the keys back from a bar that only had
	 * them on demand; one that asked for all of them keeps them */
	struct layer_surface *focused = server->focused_layer;
	if (focused && focused != layer && focused->wlr->current.keyboard_interactive ==
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND) {
		server->focused_layer = NULL;
		server_refocus(server);
	}
}

void layers_arrange(struct output *output) {
	struct server *server = output->server;
	struct wlr_box full;
	wlr_output_layout_get_box(server->output_layout, output->wlr_output, &full);
	if (wlr_box_empty(&full)) {
		return;
	}
	struct wlr_box usable = full;

	/* those that reserve room first, top layer first; then the rest fit
	 * into what is left */
	for (int pass = 0; pass < 2; ++pass) {
		for (int which = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
				which >= ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND; --which) {
			struct layer_surface *layer;
			wl_list_for_each(layer, &server->layer_surfaces, link) {
				if (layer->output != output || (int)layer->layer != which ||
						!layer->wlr->initialized) {
					continue;
				}
				bool reserves = layer->wlr->current.exclusive_zone > 0;
				if (reserves == (pass == 0)) {
					wlr_scene_layer_surface_v1_configure(layer->scene,
						&full, &usable);
				}
			}
		}
	}

	xwayland_apply_struts(server, &full, &usable);
	if (!wlr_box_equal(&usable, &output->usable)) {
		output->usable = usable;
		server_usable_changed(server);
		xwayland_update_workarea(server);
	}
}

static void layer_map(struct wl_listener *listener, void *data) {
	struct layer_surface *layer = wl_container_of(listener, layer, map);
	layer->mapped = true;
	if (layer->output) {
		layers_arrange(layer->output);
	}
	update_focus(layer->server);
}

static void layer_unmap(struct wl_listener *listener, void *data) {
	struct layer_surface *layer = wl_container_of(listener, layer, unmap);
	layer->mapped = false;
	if (layer->output) {
		layers_arrange(layer->output);
	}
	update_focus(layer->server);
}

static void layer_commit(struct wl_listener *listener, void *data) {
	struct layer_surface *layer = wl_container_of(listener, layer, commit);
	struct server *server = layer->server;
	if (!layer->wlr->initialized || !layer->output) {
		return;
	}
	if (!layer->wlr->initial_commit && !layer->wlr->current.committed) {
		return;
	}
	if (layer->wlr->current.layer != layer->layer) {
		layer->layer = layer->wlr->current.layer;
		wlr_scene_node_reparent(&layer->scene->tree->node,
			server->layers[layer->layer]);
	}
	/* the first commit gets its configure from here */
	layers_arrange(layer->output);
	update_focus(server);
}

static void layer_destroy(struct wl_listener *listener, void *data) {
	struct layer_surface *layer = wl_container_of(listener, layer, destroy);
	struct server *server = layer->server;

	wl_list_remove(&layer->map.link);
	wl_list_remove(&layer->unmap.link);
	wl_list_remove(&layer->commit.link);
	wl_list_remove(&layer->destroy.link);
	wl_list_remove(&layer->link);
	layer->mapped = false;
	if (server->focused_layer == layer) {
		server->focused_layer = NULL;
		server_refocus(server);
	}
	if (layer->output) {
		layers_arrange(layer->output);
	}
	free(layer);
}

static void server_new_layer_surface(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, new_layer_surface);
	struct wlr_layer_surface_v1 *wlr = data;

	/* no output named: the one the pointer is on */
	if (!wlr->output) {
		struct output *output = output_at_cursor(server);
		if (!output) {
			wlr_layer_surface_v1_destroy(wlr);
			return;
		}
		wlr->output = output->wlr_output;
	}

	struct layer_surface *layer = calloc(1, sizeof(*layer));
	layer->server = server;
	layer->wlr = wlr;
	layer->output = wlr->output->data;
	layer->layer = wlr->pending.layer;
	layer->scene = wlr_scene_layer_surface_v1_create(
		server->layers[layer->layer], wlr);
	wlr->data = layer;

	layer->map.notify = layer_map;
	wl_signal_add(&wlr->surface->events.map, &layer->map);
	layer->unmap.notify = layer_unmap;
	wl_signal_add(&wlr->surface->events.unmap, &layer->unmap);
	layer->commit.notify = layer_commit;
	wl_signal_add(&wlr->surface->events.commit, &layer->commit);
	layer->destroy.notify = layer_destroy;
	wl_signal_add(&wlr->events.destroy, &layer->destroy);
	wl_list_insert(&server->layer_surfaces, &layer->link);
}

void layers_output_destroyed(struct output *output) {
	struct server *server = output->server;
	struct layer_surface *layer, *next;
	wl_list_for_each_safe(layer, next, &server->layer_surfaces, link) {
		if (layer->output == output) {
			layer->output = NULL;
			wlr_layer_surface_v1_destroy(layer->wlr);
		}
	}
}

void layers_init(struct server *server) {
	wl_list_init(&server->layer_surfaces);
	server->layer_shell = wlr_layer_shell_v1_create(server->wl_display, 4);
	server->new_layer_surface.notify = server_new_layer_surface;
	wl_signal_add(&server->layer_shell->events.new_surface,
		&server->new_layer_surface);
}
