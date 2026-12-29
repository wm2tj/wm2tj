/*
 * Virtual desktops, after wm/Manager.C: windows off the current desktop are
 * simply not shown.  One set of desktops covers all the monitors, as under
 * X11.  A window dragged against the outer left or right edge of the screen
 * goes to the desktop on that side and takes us along (flipDesktop).
 */
#include <stdlib.h>
#include <time.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>

#include "wm2tj-wl.h"

#define SLIDE_TICK 10           /* ms */

static struct {
	struct server *server;
	struct wl_event_source *flip_timer;
	int flip_side;              /* the edge the drag is held against */

	struct wl_event_source *slide_timer;
	bool sliding;
	int64_t slide_start;
	int slide_to;
	int shift;                  /* how far the dragged window is carried */
	double px, py;              /* the pointer before */
} desk;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* everything that depends on what is on the screen */
static void desktops_changed(struct server *server) {
	struct view *view;
	struct wl_list *const lists[] = { &server->views, &server->hidden };
	for (int i = 0; i < 2; ++i) {
		wl_list_for_each(view, lists[i], link) {
			taskbar_update_outputs(view);
		}
	}
	workspaces_update(server);
	xwayland_update_desktops(server);
	session_update_inhibit(server);
}

static void show_current(struct server *server) {
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		wlr_scene_node_set_enabled(&view->scene_tree->node, view_shown(view));
	}
}

bool desktop_sliding(void) {
	return desk.sliding;
}

/* the desktops have arrived: everything where it belongs */
static void slide_finish(struct server *server) {
	if (!desk.sliding) {
		return;
	}
	desk.sliding = false;
	wl_event_source_timer_update(desk.slide_timer, 0);
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		if (view->sliding) {
			view->sliding = false;
			view_set_position(view, view->x, view->y);
		}
	}
	show_current(server);
}

static int slide_step(void *data) {
	struct server *server = data;
	int ms = config.edge_flip_slide;
	int64_t elapsed = now_ms() - desk.slide_start;
	double t = elapsed >= ms ? 1 : (double)elapsed / ms;
	double e = 1 - (1 - t) * (1 - t) * (1 - t);             /* ease out */

	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		if (view->sliding) {
			int off = view->slide_from + (view->slide_to - view->slide_from) * e;
			wlr_scene_node_set_position(&view->scene_tree->node,
				view->x + off, view->y);
		}
	}
	/* the dragged window is a sliding one too; the pointer stays on it */
	wlr_cursor_warp(server->cursor, NULL, desk.px + desk.shift * e, desk.py);

	if (t >= 1) {
		slide_finish(server);
		server_pointer_refresh(server);
		desktops_update(server);
	} else {
		wl_event_source_timer_update(desk.slide_timer, SLIDE_TICK);
	}
	return 0;
}

void desktop_switch(struct server *server, int desktop) {
	slide_finish(server);
	if (desktop < 0) desktop = 0;
	if (desktop >= server->desktop_count) desktop = server->desktop_count - 1;
	if (desktop == server->current_desktop) {
		return;
	}
	server_cancel_grab(server);
	server->current_desktop = desktop;
	show_current(server);
	if (server->active_view && !view_shown(server->active_view)) {
		server_deactivate(server);
	}
	/* the window under the pointer, else the one on top */
	server_pointer_refresh(server);
	if (!server->active_view) {
		server_focus_top(server);
	}
	desktops_update(server);
	desktops_changed(server);
}

/* a window and the dialogs hanging from it */
static void set_desktop(struct view *view, int desktop) {
	struct view *v;
	view->desktop = desktop;
	wl_list_for_each(v, &view->server->views, link) {
		if (v != view && v->desktop != desktop && v->impl->is_child_of(v, view)) {
			set_desktop(v, desktop);
		}
	}
}

void view_to_desktop(struct view *view, int desktop) {
	struct server *server = view->server;
	if (desktop < 0 || desktop >= server->desktop_count || view->sticky ||
			desktop == view->desktop) {
		return;
	}
	slide_finish(server);
	set_desktop(view, desktop);
	show_current(server);
	if (server->active_view && !view_shown(server->active_view)) {
		server_cancel_grab(server);
		server_deactivate(server);
		server_pointer_refresh(server);
		if (!server->active_view) {
			server_focus_top(server);
		}
	}
	desktops_update(server);
	desktops_changed(server);
}

/*
 * WindowManager::updateDynamicDesktops: keep the desktops that have windows
 * (hidden ones count where they were) and the current one, close the gaps
 * between them, and leave one empty desktop at the end.  Without
 * dynamic_desktops the number is the one in ~/.wm2rc.
 */
void desktops_update(struct server *server) {
	struct wl_list *const lists[] = { &server->views, &server->hidden };
	int n = server->desktop_count;
	int map[DESKTOPS_MAX];
	bool used[DESKTOPS_MAX] = { false };
	struct view *view;
	int k = 0;

	if (desk.sliding) {
		return;                 /* slide_step() calls again at the end */
	}
	if (config.dynamic_desktops) {
		for (int i = 0; i < 2; ++i) {
			wl_list_for_each(view, lists[i], link) {
				if (!view->sticky) {
					used[view->desktop] = true;
				}
			}
		}
		int last = -1;
		for (int d = 0; d < n; ++d) {
			map[d] = used[d] || d == server->current_desktop ? k++ : -1;
			if (map[d] >= 0) {
				last = d;
			}
		}
		if (last < 0 || used[last]) {
			++k;                /* the empty one at the end */
		}
		if (k < config.desktops) k = config.desktops;
		if (k > DESKTOPS_MAX) k = DESKTOPS_MAX;
	} else {
		k = config.desktops;
		for (int d = 0; d < n; ++d) {
			map[d] = d < k ? d : k - 1;
		}
	}

	bool changed = k != n;
	for (int d = 0; d < n; ++d) {
		changed = changed || (map[d] >= 0 && map[d] != d);
	}
	if (!changed) {
		return;
	}
	for (int i = 0; i < 2; ++i) {
		wl_list_for_each(view, lists[i], link) {
			if (map[view->desktop] >= 0) {
				view->desktop = map[view->desktop];
			} else {
				view->desktop = 0;      /* a sticky one, on a desktop that went */
			}
		}
	}
	server->desktop_count = k;
	server->current_desktop = map[server->current_desktop];
	show_current(server);
	desktops_changed(server);
}

/* WindowManager::flipDesktop; see there for how far the window is carried */
static void flip_desktop(struct server *server, struct view *view, int dir) {
	int d = server->current_desktop + dir;
	if (view->sticky || d < 0 || d >= server->desktop_count) {
		return;
	}
	struct wlr_box all;
	wlr_output_layout_get_box(server->output_layout, NULL, &all);
	int W = all.width;
	int left = view->x - deco_x_indent(view) - all.x;
	int frame_w = view->w + deco_x_indent(view) + 1;
	int px = server->cursor->x - all.x;
	int shift;
	if (dir > 0) {
		shift = -W;
		if (left + shift < 0) shift = -left;
		if (px + shift < 1) shift = 1 - px;
		if (shift > 0) shift = 0;
	} else {
		shift = W;
		if (left + shift + frame_w > W) shift = W - frame_w - left;
		if (px + shift > W - 2) shift = W - 2 - px;
		if (shift < 0) shift = 0;
	}

	int old = server->current_desktop;
	int keep_desktop = view->desktop;
	set_desktop(view, d);
	server->current_desktop = d;
	view_raise(view);

	desk.shift = shift;
	desk.px = server->cursor->x;
	desk.py = server->cursor->y;
	desk.slide_start = now_ms();
	desk.sliding = true;
	/* the old desktop's windows leave on the side we go by, the new one's
	 * come in from the other; only their scene nodes move.  The carried
	 * window (and its dialogs) really ends up elsewhere. */
	struct view *v;
	wl_list_for_each(v, &server->views, link) {
		if (v->sticky) {
			continue;
		}
		bool carried = v == view;
		for (struct view *c = v; !carried && c; ) {
			struct view *parent = NULL, *q;
			wl_list_for_each(q, &server->views, link) {
				if (q != c && c->impl->is_child_of(c, q)) {
					parent = q;
					break;
				}
			}
			carried = parent == view;
			c = parent;
		}
		if (carried && keep_desktop == old) {
			if (shift && !v->maximized && !v->fullscreen) {
				v->x += shift;
				v->slide_from = -shift;
				v->slide_to = 0;
				v->sliding = true;
			}
		} else if (v->desktop == old) {
			v->slide_from = 0;
			v->slide_to = -dir * W;
			v->sliding = true;
		} else if (v->desktop == d) {
			v->slide_from = dir * W;
			v->slide_to = 0;
			v->sliding = true;
			wlr_scene_node_set_enabled(&v->scene_tree->node, true);
		}
	}
	desktops_changed(server);
	slide_step(server);
}

static int flip_timeout(void *data) {
	struct server *server = data;
	int side = desk.flip_side;
	desk.flip_side = 0;
	if (side && server->cursor_mode == CURSOR_MOVE && server->grabbed_view) {
		flip_desktop(server, server->grabbed_view, side);
	}
	return 0;
}

void desktop_drag_edge(struct server *server, int side) {
	if (side && (config.edge_flip_delay <= 0 ||
			server->current_desktop + side < 0 ||
			server->current_desktop + side >= server->desktop_count)) {
		side = 0;
	}
	if (side == desk.flip_side) {
		return;                 /* still there: the clock is running */
	}
	desk.flip_side = side;
	wl_event_source_timer_update(desk.flip_timer,
		side ? config.edge_flip_delay : 0);
}

void desktop_view_gone(struct view *view) {
	view->sliding = false;
}

void desktops_init(struct server *server) {
	struct wl_event_loop *loop = wl_display_get_event_loop(server->wl_display);
	desk.server = server;
	server->desktop_count = config.desktops;
	desk.flip_timer = wl_event_loop_add_timer(loop, flip_timeout, server);
	desk.slide_timer = wl_event_loop_add_timer(loop, slide_step, server);
}

void desktops_finish(struct server *server) {
	wl_event_source_remove(desk.flip_timer);
	wl_event_source_remove(desk.slide_timer);
}
