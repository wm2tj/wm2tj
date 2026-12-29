/*
 * The list of windows for a bar (wlr-foreign-toplevel-management): what
 * _NET_CLIENT_LIST and _NET_ACTIVE_WINDOW are to wm2tj-bar under X11.
 * A bar sees each window's title, program and state, and can bring it
 * forward, hide it (wm2tj's hide is the bar's "minimize") or close it.
 * Dialogs are left out, as a taskbar leaves them out.
 */
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>

#include "wm2tj-wl.h"

struct toplevel {
	struct view *view;
	struct wlr_foreign_toplevel_handle_v1 *handle;
	struct wl_listener request_activate;
	struct wl_listener request_minimize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
	struct wl_listener request_close;
};

void taskbar_init(struct server *server) {
	server->toplevel_manager =
		wlr_foreign_toplevel_manager_v1_create(server->wl_display);
}

static void handle_activate(struct wl_listener *listener, void *data) {
	struct toplevel *t = wl_container_of(listener, t, request_activate);
	view_bring_forward(t->view);
}

static void handle_minimize(struct wl_listener *listener, void *data) {
	struct toplevel *t = wl_container_of(listener, t, request_minimize);
	struct wlr_foreign_toplevel_handle_v1_minimized_event *event = data;
	if (event->minimized) {
		view_hide(t->view);
	} else {
		view_bring_forward(t->view);
	}
}

static void handle_maximize(struct wl_listener *listener, void *data) {
	struct toplevel *t = wl_container_of(listener, t, request_maximize);
	struct wlr_foreign_toplevel_handle_v1_maximized_event *event = data;
	view_set_maximized(t->view, event->maximized);
}

static void handle_fullscreen(struct wl_listener *listener, void *data) {
	struct toplevel *t = wl_container_of(listener, t, request_fullscreen);
	struct wlr_foreign_toplevel_handle_v1_fullscreen_event *event = data;
	view_set_fullscreen(t->view, event->fullscreen);
}

static void handle_close(struct wl_listener *listener, void *data) {
	struct toplevel *t = wl_container_of(listener, t, request_close);
	t->view->impl->close(t->view);
}

static bool same(const char *a, const char *b) {
	return !strcmp(a ? a : "", b ? b : "");
}

void taskbar_update(struct view *view) {
	struct toplevel *t = view->toplevel;
	if (!t) {
		return;
	}
	struct wlr_foreign_toplevel_handle_v1 *h = t->handle;
	const char *title = view_title(view);
	if (!same(h->title, title)) {
		wlr_foreign_toplevel_handle_v1_set_title(h, title ? title : "");
	}
	const char *app_id = view->impl->app_id ? view->impl->app_id(view) : NULL;
	if (!same(h->app_id, app_id)) {
		wlr_foreign_toplevel_handle_v1_set_app_id(h, app_id ? app_id : "");
	}
	/* the setters tell the clients only when something changed */
	wlr_foreign_toplevel_handle_v1_set_activated(h, view->active && !view->hidden);
	wlr_foreign_toplevel_handle_v1_set_minimized(h, view->hidden);
	wlr_foreign_toplevel_handle_v1_set_maximized(h, view->maximized);
	wlr_foreign_toplevel_handle_v1_set_fullscreen(h, view->fullscreen);
}

/* The protocol has no word for desktops.  A window on another desktop is on
 * no monitor's list, one that is hidden stays on the list of the desktop it
 * was put away on. */
void taskbar_update_outputs(struct view *view) {
	struct toplevel *t = view->toplevel;
	if (!t) {
		return;
	}
	struct server *server = view->server;
	bool here = view->sticky || view->desktop == server->current_desktop;
	struct output *on = output_at(server, view->x + view->w / 2.0,
		view->y + view->h / 2.0), *output;
	wl_list_for_each(output, &server->outputs, link) {
		/* the setters ignore what they already know */
		if (here && output == on) {
			wlr_foreign_toplevel_handle_v1_output_enter(t->handle, output->wlr_output);
		} else {
			wlr_foreign_toplevel_handle_v1_output_leave(t->handle, output->wlr_output);
		}
	}
}

void taskbar_add(struct view *view) {
	struct server *server = view->server;
	if (view->toplevel || !server->toplevel_manager || view_is_transient(view)) {
		return;
	}
	struct toplevel *t = calloc(1, sizeof(*t));
	t->view = view;
	t->handle = wlr_foreign_toplevel_handle_v1_create(server->toplevel_manager);
	if (!t->handle) {
		free(t);
		return;
	}
	t->request_activate.notify = handle_activate;
	wl_signal_add(&t->handle->events.request_activate, &t->request_activate);
	t->request_minimize.notify = handle_minimize;
	wl_signal_add(&t->handle->events.request_minimize, &t->request_minimize);
	t->request_maximize.notify = handle_maximize;
	wl_signal_add(&t->handle->events.request_maximize, &t->request_maximize);
	t->request_fullscreen.notify = handle_fullscreen;
	wl_signal_add(&t->handle->events.request_fullscreen, &t->request_fullscreen);
	t->request_close.notify = handle_close;
	wl_signal_add(&t->handle->events.request_close, &t->request_close);
	view->toplevel = t;
	taskbar_update(view);
	taskbar_update_outputs(view);
}

void taskbar_remove(struct view *view) {
	struct toplevel *t = view->toplevel;
	if (!t) {
		return;
	}
	wl_list_remove(&t->request_activate.link);
	wl_list_remove(&t->request_minimize.link);
	wl_list_remove(&t->request_maximize.link);
	wl_list_remove(&t->request_fullscreen.link);
	wl_list_remove(&t->request_close.link);
	wlr_foreign_toplevel_handle_v1_destroy(t->handle);
	free(t);
	view->toplevel = NULL;
}
