/*
 * What a session needs besides windows: the lock screen (ext-session-lock,
 * for swaylock), noticing that nobody is there (ext-idle-notify, for
 * swayidle; idle-inhibit, for video players), night light (gamma-control)
 * and programs handing the focus over (xdg-activation).
 *
 * The lock.  From the moment a locker asks until it says "unlock":
 *  - every scene tree but the lock's is switched off, so nothing else is
 *    drawn, or found under the pointer, or caught by a screenshot;
 *  - server_keyboard_enter() gives the keys to nobody but a lock surface;
 *  - the keys do not go through the input method or the key bindings.
 * A locker that dies leaves the screen locked (and dark red); we start
 * lock_command again so that there is something to type the password into.
 */
#include <stdlib.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/xwayland.h>

#include "wm2tj-wl.h"

#define LOCKED_TIMEOUT 1000     /* ms: say "locked" even if a screen is stuck */
#define RESPAWN_DELAY 1000
#define RESPAWN_MAX 5

struct lock_surface {
	struct wl_list link;
	struct wlr_session_lock_surface_v1 *wlr;
	struct wlr_scene_tree *tree;
	struct wl_listener map;
	struct wl_listener destroy;
};

struct inhibitor {
	struct wl_list link;
	struct wlr_idle_inhibitor_v1 *wlr;
	struct wl_listener destroy;
	struct wl_listener map, unmap;
};

static struct {
	struct server *server;

	struct wlr_session_lock_v1 *lock;       /* NULL while locked: it died */
	bool locked_sent;
	struct wl_list surfaces;
	struct wlr_scene_rect *cover;
	struct wl_event_source *locked_timer, *respawn_timer;
	int respawns;
	struct wl_listener new_lock, new_surface, unlock, lock_destroy;

	struct wlr_idle_notifier_v1 *idle;
	struct wl_list inhibitors;
	bool inhibited;
	struct wl_listener new_inhibitor;

	struct wl_listener request_activate;
} ses;

static const float cover_locked[4] = { 0, 0, 0, 1 };
static const float cover_died[4] = { 0.25f, 0, 0, 1 };

/* ---- the lock screen --------------------------------------------------- */

/* the trees that vanish while locked: all but the lock's own */
static void show_desktop(struct server *server, bool show) {
	struct wlr_scene_tree *const trees[] = {
		server->layer_background, server->layers[0], server->layers[1],
		server->layer_views, server->layers[2], server->layer_fullscreen,
		server->layer_unmanaged, server->layers[3], server->layer_overlay,
	};
	for (size_t i = 0; i < sizeof(trees) / sizeof(trees[0]); ++i) {
		wlr_scene_node_set_enabled(&trees[i]->node, show);
	}
	wlr_scene_node_set_enabled(&server->layer_lock->node, !show);
}

bool session_is_lock_surface(struct server *server, struct wlr_surface *surface) {
	struct lock_surface *s;
	surface = surface ? wlr_surface_get_root_surface(surface) : NULL;
	wl_list_for_each(s, &ses.surfaces, link) {
		if (s->wlr->surface == surface) {
			return true;
		}
	}
	return false;
}

struct wlr_surface *session_lock_surface_at(struct server *server,
		double lx, double ly, double *sx, double *sy) {
	struct wlr_scene_node *node =
		wlr_scene_node_at(&server->layer_lock->node, lx, ly, sx, sy);
	if (!node || node->type != WLR_SCENE_NODE_BUFFER) {
		return NULL;
	}
	struct wlr_scene_surface *s =
		wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
	return s ? s->surface : NULL;
}

/* the keys go to the lock surface on the pointer's monitor, or any */
void session_refocus(struct server *server) {
	struct lock_surface *s, *found = NULL;
	struct output *here = output_at_cursor(server);
	wl_list_for_each(s, &ses.surfaces, link) {
		if (s->wlr->surface->mapped &&
				(!found || (here && s->wlr->output == here->wlr_output))) {
			found = s;
		}
	}
	if (found) {
		server_keyboard_enter(server, found->wlr->surface);
	} else {
		wlr_seat_keyboard_notify_clear_focus(server->seat);
	}
}

/* the locker may take it that nothing secret is on any screen now */
static void send_locked(void) {
	if (ses.lock && !ses.locked_sent) {
		ses.locked_sent = true;
		wl_event_source_timer_update(ses.locked_timer, 0);
		wlr_session_lock_v1_send_locked(ses.lock);
	}
}

static void check_drawn(struct server *server) {
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output->wlr_output->enabled && !output->lock_shown &&
				wlr_output_layout_get(server->output_layout, output->wlr_output)) {
			return;
		}
	}
	send_locked();
}

void session_output_drawn(struct output *output) {
	if (output->server->locked && !output->lock_shown) {
		output->lock_shown = true;
		check_drawn(output->server);
	}
}

static int locked_timeout(void *data) {
	send_locked();
	return 0;
}

static void place_surface(struct lock_surface *s) {
	struct wlr_box box;
	wlr_output_layout_get_box(ses.server->output_layout, s->wlr->output, &box);
	wlr_scene_node_set_position(&s->tree->node, box.x, box.y);
	if (!wlr_box_empty(&box) && (!s->wlr->configured ||
			(int)s->wlr->pending.width != box.width ||
			(int)s->wlr->pending.height != box.height)) {
		wlr_session_lock_surface_v1_configure(s->wlr, box.width, box.height);
	}
}

void session_outputs_changed(struct server *server) {
	struct wlr_box all;
	wlr_output_layout_get_box(server->output_layout, NULL, &all);
	if (!ses.cover) {
		return;
	}
	wlr_scene_node_set_position(&ses.cover->node, all.x, all.y);
	wlr_scene_rect_set_size(ses.cover, all.width, all.height);
	struct lock_surface *s;
	wl_list_for_each(s, &ses.surfaces, link) {
		if (s->wlr->output) {
			place_surface(s);
		}
	}
	if (server->locked) {
		check_drawn(server);
	}
}

static void surface_map(struct wl_listener *listener, void *data) {
	session_refocus(ses.server);
	server_pointer_refresh(ses.server);
}

static void surface_destroy(struct wl_listener *listener, void *data) {
	struct lock_surface *s = wl_container_of(listener, s, destroy);
	struct server *server = ses.server;
	wl_list_remove(&s->map.link);
	wl_list_remove(&s->destroy.link);
	wl_list_remove(&s->link);
	wlr_scene_node_destroy(&s->tree->node);
	free(s);
	if (server->locked) {
		session_refocus(server);
	}
}

static void handle_new_surface(struct wl_listener *listener, void *data) {
	struct wlr_session_lock_surface_v1 *wlr = data;
	struct lock_surface *s = calloc(1, sizeof(*s));
	s->wlr = wlr;
	s->tree = wlr_scene_subsurface_tree_create(ses.server->layer_lock, wlr->surface);
	s->map.notify = surface_map;
	wl_signal_add(&wlr->surface->events.map, &s->map);
	s->destroy.notify = surface_destroy;
	wl_signal_add(&wlr->events.destroy, &s->destroy);
	wl_list_insert(&ses.surfaces, &s->link);
	place_surface(s);
}

static void forget_lock(void) {
	wl_list_remove(&ses.new_surface.link);
	wl_list_remove(&ses.unlock.link);
	wl_list_remove(&ses.lock_destroy.link);
	ses.lock = NULL;
	wl_event_source_timer_update(ses.locked_timer, 0);
}

static void handle_unlock(struct wl_listener *listener, void *data) {
	struct server *server = ses.server;
	forget_lock();
	server->locked = false;
	ses.respawns = 0;
	wl_event_source_timer_update(ses.respawn_timer, 0);
	show_desktop(server, true);
	wlr_seat_keyboard_notify_clear_focus(server->seat);
	server_refocus(server);
	server_pointer_refresh(server);
}

static void respawn_later(void) {
	if (ses.respawns < RESPAWN_MAX) {
		wl_event_source_timer_update(ses.respawn_timer, RESPAWN_DELAY);
	}
}

static int respawn(void *data) {
	struct server *server = data;
	if (server->locked && !ses.lock) {
		++ses.respawns;
		spawn(config.lock_command);
		respawn_later();        /* and again, if this one does not come up */
	}
	return 0;
}

/* gone without "unlock": it crashed, or was killed.  Stay locked. */
static void handle_lock_destroy(struct wl_listener *listener, void *data) {
	forget_lock();
	wlr_log(WLR_ERROR, "the lock screen died; staying locked");
	wlr_scene_rect_set_color(ses.cover, cover_died);
	respawn_later();
}

static void handle_new_lock(struct wl_listener *listener, void *data) {
	struct wlr_session_lock_v1 *lock = data;
	struct server *server = ses.server;
	if (ses.lock) {
		wlr_session_lock_v1_destroy(lock);      /* one is enough */
		return;
	}
	ses.lock = lock;
	ses.locked_sent = false;
	ses.new_surface.notify = handle_new_surface;
	wl_signal_add(&lock->events.new_surface, &ses.new_surface);
	ses.unlock.notify = handle_unlock;
	wl_signal_add(&lock->events.unlock, &ses.unlock);
	ses.lock_destroy.notify = handle_lock_destroy;
	wl_signal_add(&lock->events.destroy, &ses.lock_destroy);

	/* let go of whatever is going on */
	menu_close(server);
	server_cancel_grab(server);
	input_cancel(server);
	wlr_seat_pointer_end_grab(server->seat);
	wlr_seat_keyboard_end_grab(server->seat);

	server->locked = true;
	wlr_scene_rect_set_color(ses.cover, cover_locked);
	show_desktop(server, false);
	wlr_seat_pointer_clear_focus(server->seat);
	wlr_seat_keyboard_notify_clear_focus(server->seat);

	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		output->lock_shown = false;
		if (output->wlr_output->enabled) {
			wlr_output_schedule_frame(output->wlr_output);
		}
	}
	wl_event_source_timer_update(ses.locked_timer, LOCKED_TIMEOUT);
	check_drawn(server);
}

/* ---- idle -------------------------------------------------------------- */

void session_activity(struct server *server) {
	if (ses.idle) {
		wlr_idle_notifier_v1_notify_activity(ses.idle, server->seat);
	}
	outputs_wake(server);
}

static struct view *view_from_surface(struct server *server,
		struct wlr_surface *surface) {
	struct wlr_surface *root = wlr_surface_get_root_surface(surface);
	struct wl_list *const lists[] = { &server->views, &server->hidden };
	for (int i = 0; i < 2; ++i) {
		struct view *view;
		wl_list_for_each(view, lists[i], link) {
			if (view_surface(view) == root) {
				return view;
			}
		}
	}
	return NULL;
}

/* a film keeps the screen on while its window is there to be seen */
void session_update_inhibit(struct server *server) {
	bool inhibit = false;
	struct inhibitor *i;
	if (!ses.idle) {
		return;
	}
	wl_list_for_each(i, &ses.inhibitors, link) {
		struct view *view = view_from_surface(server, i->wlr->surface);
		inhibit = inhibit || (i->wlr->surface->mapped && (!view || view_shown(view)));
	}
	if (inhibit != ses.inhibited) {
		ses.inhibited = inhibit;
		wlr_idle_notifier_v1_set_inhibited(ses.idle, inhibit);
	}
}

static void inhibitor_map(struct wl_listener *listener, void *data) {
	session_update_inhibit(ses.server);
}

static void inhibitor_destroy(struct wl_listener *listener, void *data) {
	struct inhibitor *i = wl_container_of(listener, i, destroy);
	wl_list_remove(&i->destroy.link);
	wl_list_remove(&i->map.link);
	wl_list_remove(&i->unmap.link);
	wl_list_remove(&i->link);
	free(i);
	session_update_inhibit(ses.server);
}

static void handle_new_inhibitor(struct wl_listener *listener, void *data) {
	struct wlr_idle_inhibitor_v1 *wlr = data;
	struct inhibitor *i = calloc(1, sizeof(*i));
	i->wlr = wlr;
	i->destroy.notify = inhibitor_destroy;
	wl_signal_add(&wlr->events.destroy, &i->destroy);
	i->map.notify = inhibitor_map;
	wl_signal_add(&wlr->surface->events.map, &i->map);
	i->unmap.notify = inhibitor_map;
	wl_signal_add(&wlr->surface->events.unmap, &i->unmap);
	wl_list_insert(&ses.inhibitors, &i->link);
	session_update_inhibit(ses.server);
}

/* ---- xdg-activation ---------------------------------------------------- */

/* A program passes on a token to say "that window next" (a link clicked in
 * one opens in another).  It counts only if the token came from a key or a
 * click; without one it is a program pushing itself forward. */
static void handle_request_activate(struct wl_listener *listener, void *data) {
	struct wlr_xdg_activation_v1_request_activate_event *event = data;
	struct view *view = view_from_surface(ses.server, event->surface);
	if (view && event->token->seat) {
		view_bring_forward(view);
	}
}

/* ---- setup ------------------------------------------------------------- */

void session_dump(struct server *server, FILE *f) {
	struct wlr_surface *keys = server->seat->keyboard_state.focused_surface;
	fprintf(f, "session locked=%d locker=%d surfaces=%d keys_on_lock=%d inhibited=%d\n",
		server->locked, ses.lock != NULL, wl_list_length(&ses.surfaces),
		session_is_lock_surface(server, keys), ses.inhibited);
}

void session_init(struct server *server) {
	struct wl_event_loop *loop = wl_display_get_event_loop(server->wl_display);
	ses.server = server;
	wl_list_init(&ses.surfaces);
	wl_list_init(&ses.inhibitors);

	ses.cover = wlr_scene_rect_create(server->layer_lock, 1, 1, cover_locked);
	wlr_scene_node_set_enabled(&server->layer_lock->node, false);
	ses.locked_timer = wl_event_loop_add_timer(loop, locked_timeout, server);
	ses.respawn_timer = wl_event_loop_add_timer(loop, respawn, server);
	struct wlr_session_lock_manager_v1 *lock =
		wlr_session_lock_manager_v1_create(server->wl_display);
	ses.new_lock.notify = handle_new_lock;
	wl_signal_add(&lock->events.new_lock, &ses.new_lock);

	ses.idle = wlr_idle_notifier_v1_create(server->wl_display);
	struct wlr_idle_inhibit_manager_v1 *inhibit =
		wlr_idle_inhibit_v1_create(server->wl_display);
	ses.new_inhibitor.notify = handle_new_inhibitor;
	wl_signal_add(&inhibit->events.new_inhibitor, &ses.new_inhibitor);

	wlr_scene_set_gamma_control_manager_v1(server->scene,
		wlr_gamma_control_manager_v1_create(server->wl_display));

	struct wlr_xdg_activation_v1 *activation =
		wlr_xdg_activation_v1_create(server->wl_display);
	ses.request_activate.notify = handle_request_activate;
	wl_signal_add(&activation->events.request_activate, &ses.request_activate);
}

void session_finish(struct server *server) {
	if (ses.lock) {
		forget_lock();
	}
	wl_list_remove(&ses.new_lock.link);
	wl_list_remove(&ses.new_inhibitor.link);
	wl_list_remove(&ses.request_activate.link);
	wl_event_source_remove(ses.locked_timer);
	wl_event_source_remove(ses.respawn_timer);
	ses.idle = NULL;
	ses.cover = NULL;
}
