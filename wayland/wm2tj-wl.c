/*
 * wm2tj-wl — wm2tj for Wayland (prototype).
 *
 * The server skeleton started from tinywl (wlroots, CC0; see LICENSE.tinywl).
 * Window handling follows wm2tj (X11): the frame is in deco.c, the mouse
 * rules of wm/Buttons.C are in the cursor handlers below.
 */
#include <assert.h>
#include <fcntl.h>
#include <getopt.h>
#include <libinput.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/backend/session.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/xwayland.h>
#include <xkbcommon/xkbcommon.h>

#include "wm2tj-wl.h"

struct keyboard {
	struct wl_list link;
	struct server *server;
	struct wlr_keyboard *wlr_keyboard;
	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};

static void process_cursor_motion(struct server *server, uint32_t time);
static void clamp_reachable(struct view *view, int *x, int *y);
static void reset_cursor_mode(struct server *server);

/* ---- helpers ----------------------------------------------------------- */

void spawn(const char *command) {
	if (!command || !*command) {
		return;
	}
	pid_t pid = fork();
	if (pid == 0) {
		/* fork twice so the child is not ours to wait for */
		setsid();
		if (fork() == 0) {
			sigset_t set;
			sigemptyset(&set);
			sigprocmask(SIG_SETMASK, &set, NULL);
			execl("/bin/sh", "/bin/sh", "-c", command, (void *)NULL);
		}
		_exit(0);
	}
	if (pid > 0) {
		waitpid(pid, NULL, 0);
	}
}

/* new_window from ~/.wm2rc if its program is installed, otherwise $TERMINAL
 * and the usual terminals, the Wayland ones first (WindowManager::spawn) */
void spawn_terminal(void) {
	static const char script[] =
		"set -- $cmd; "
		"if [ -n \"$1\" ] && command -v \"$1\" >/dev/null 2>&1; then eval \"exec $cmd\"; fi; "
		"for t in $TERMINAL foot x-terminal-emulator ptyxis kgx gnome-terminal konsole "
		"tilix xfce4-terminal mate-terminal lxterminal qterminal alacritty kitty urxvt xterm; do "
		"command -v \"$t\" >/dev/null 2>&1 && exec \"$t\"; done; "
		"echo \"wm2tj-wl: new_window: $cmd: not found, nor any terminal\" >&2; exit 127";
	const char *cmd = config.new_window ? config.new_window : "";
	/* cmd='...' in front, with the quotes in it escaped */
	char *line = malloc(strlen(cmd) * 4 + sizeof(script) + 16), *o = line;
	o += sprintf(o, "cmd='");
	for (; *cmd; ++cmd) {
		if (*cmd == '\'') {
			o += sprintf(o, "'\\''");
		} else {
			*o++ = *cmd;
		}
	}
	sprintf(o, "'; %s", script);
	spawn(line);
	free(line);
}

const char *view_title(const struct view *view) {
	return view->impl->title(view);
}

struct wlr_surface *view_surface(const struct view *view) {
	return view->impl->surface(view);
}

bool view_is_transient(const struct view *view) {
	return view->impl->has_parent(view);
}

bool view_is_fixed_size(const struct view *view) {
	int min_w, min_h, max_w, max_h;
	view->impl->size_limits(view, &min_w, &min_h, &max_w, &max_h);
	return min_w > 0 && min_h > 0 && min_w == max_w && min_h == max_h;
}

void view_set_position(struct view *view, int x, int y) {
	view->x = x;
	view->y = y;
	wlr_scene_node_set_position(&view->scene_tree->node, x, y);
	if (view->impl->moved) {
		view->impl->moved(view);
	}
}

/* the output at a point, or the nearest one; NULL with no outputs at all */
struct output *output_at(struct server *server, double lx, double ly) {
	struct wlr_output *output =
		wlr_output_layout_output_at(server->output_layout, lx, ly);
	if (!output) {
		double cx, cy;
		wlr_output_layout_closest_point(server->output_layout, NULL,
			lx, ly, &cx, &cy);
		output = wlr_output_layout_output_at(server->output_layout, cx, cy);
	}
	return output ? output->data : NULL;
}

struct output *output_at_cursor(struct server *server) {
	return output_at(server, server->cursor->x, server->cursor->y);
}

/* the monitor a box is mostly on: all of it, or what the bars leave */
static void output_box_for(struct server *server, int x, int y, int w, int h,
		bool usable, struct wlr_box *box) {
	struct output *output = output_at(server, x + w / 2.0, y + h / 2.0);
	if (!output) {
		*box = (struct wlr_box){ 0, 0, 0, 0 };
	} else if (usable) {
		*box = output->usable;
	} else {
		wlr_output_layout_get_box(server->output_layout, output->wlr_output, box);
	}
}

/* Client::minYAt: a window does not go under a bar along the top */
static int view_min_y(struct view *view, int x, int y) {
	struct server *server = view->server;
	if (view->fullscreen) {
		return INT_MIN;
	}
	int yi = deco_y_indent(view);
	struct output *output = output_at(server, x + view->w / 2.0, y - yi);
	if (!output) {
		return INT_MIN;
	}
	struct wlr_box full;
	wlr_output_layout_get_box(server->output_layout, output->wlr_output, &full);
	return output->usable.y > full.y ? output->usable.y + yi : INT_MIN;
}

/* ---- focus and stacking ------------------------------------------------ */

static void raise_view(struct view *view) {
	if (view->hidden) {
		return;
	}
	struct server *server = view->server;
	wlr_scene_node_raise_to_top(&view->scene_tree->node);
	wl_list_remove(&view->link);
	wl_list_insert(&server->views, &view->link);
	if (view->impl->raised) {
		view->impl->raised(view);
	}

	/* its dialogs stay on top of it */
	struct view *children[32];
	int n = 0;
	struct view *v;
	wl_list_for_each_reverse(v, &server->views, link) {
		if (v != view && v->impl->is_child_of(v, view) && n < 32) {
			children[n++] = v;
		}
	}
	for (int i = 0; i < n; ++i) {
		raise_view(children[i]);
	}
}

void view_raise(struct view *view) {
	raise_view(view);
}

bool view_shown(const struct view *view) {
	return view->mapped && !view->hidden &&
		(view->sticky || view->desktop == view->server->current_desktop);
}

void server_keyboard_enter(struct server *server, struct wlr_surface *surface) {
	struct wlr_seat *seat = server->seat;
	if (server->locked && !session_is_lock_surface(server, surface)) {
		return;
	}
	if (seat->keyboard_state.focused_surface == surface) {
		return;
	}
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
	if (keyboard) {
		wlr_seat_keyboard_notify_enter(seat, surface, keyboard->keycodes,
			keyboard->num_keycodes, &keyboard->modifiers);
	} else {
		wlr_seat_keyboard_notify_enter(seat, surface, NULL, 0, NULL);
	}
}

void server_refocus(struct server *server) {
	if (server->locked) {
		session_refocus(server);
	} else if (server->menu) {
		return;                 /* menu_close() comes back here */
	} else if (server->focused_layer) {
		layers_refocus(server);
	} else if (server->unmanaged_focus) {
		server_keyboard_enter(server, server->unmanaged_focus);
	} else if (server->active_view) {
		server_keyboard_enter(server, view_surface(server->active_view));
	} else {
		wlr_seat_keyboard_notify_clear_focus(server->seat);
	}
}

/* nothing is active until something else takes over */
void server_deactivate(struct server *server) {
	struct view *view = server->active_view;
	if (view) {
		server->active_view = NULL;
		view->active = false;
		view->impl->set_activated(view, false);
		deco_update(view);
		server_refocus(server);
	}
}

void focus_view(struct view *view) {
	struct server *server = view->server;
	struct view *prev = server->active_view;

	if (prev != view) {
		if (prev) {
			prev->active = false;
			prev->impl->set_activated(prev, false);
			deco_update(prev);
		}
		server->active_view = view;
		view->active = true;
		view->impl->set_activated(view, true);
		deco_update(view);
	}

	/* the keys stay with a launcher or bar that holds them */
	server_refocus(server);
}

void server_focus_top(struct server *server) {
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		if (view_shown(view)) {
			focus_view(view);
			return;
		}
	}
	server->active_view = NULL;
	server_refocus(server);
}

/* Client::hide: off the screen and onto the menu */
void view_hide(struct view *view) {
	struct server *server = view->server;
	if (view->hidden || !view->mapped) {
		return;
	}
	if (view == server->grabbed_view) {
		server_cancel_grab(server);
	}
	view->hidden = true;
	if (view->impl->set_hidden) {
		view->impl->set_hidden(view);
	}
	wl_list_remove(&view->link);
	wl_list_insert(server->hidden.prev, &view->link);
	wlr_scene_node_set_enabled(&view->scene_tree->node, false);
	if (view == server->active_view) {
		/* nothing is active until the pointer finds a window */
		server_deactivate(server);
	}
	taskbar_update(view);
	session_update_inhibit(server);
	server_pointer_refresh(server);
}

/* Client::unhide */
void view_unhide(struct view *view) {
	struct server *server = view->server;
	if (!view->hidden) {
		return;
	}
	view->hidden = false;
	/* it comes back where we are, not where it was put away */
	view->desktop = server->current_desktop;
	if (view->impl->set_hidden) {
		view->impl->set_hidden(view);
	}
	wl_list_remove(&view->link);
	wl_list_insert(&server->views, &view->link);
	wlr_scene_node_set_enabled(&view->scene_tree->node, true);
	deco_update(view);
	raise_view(view);
	taskbar_update_outputs(view);
	session_update_inhibit(server);
	desktops_update(server);
	if (config.click_to_focus) {
		focus_view(view);
	}
	server_pointer_refresh(server);
}

void view_bring_forward(struct view *view) {
	struct server *server = view->server;
	if (view->hidden) {
		view_unhide(view);
	} else if (!view_shown(view)) {
		desktop_switch(server, view->desktop);
	}
	raise_view(view);
	focus_view(view);
}

/* WindowManager::circulate: bring the next window of this desktop round */
static void circulate(struct server *server) {
	struct view *view, *next = NULL;
	int n = 0;
	wl_list_for_each(view, &server->views, link) {
		if (view_shown(view)) {
			next = view;            /* the bottom one, in the end */
			++n;
		}
	}
	if (n > 1) {
		raise_view(next);
		focus_view(next);
	}
}

/* ---- maximize and fullscreen ------------------------------------------- */

/* Client::applyStateGeometry */
static void view_apply_state(struct view *view) {
	struct server *server = view->server;
	struct wlr_box box;

	if (!view->maximized && !view->fullscreen) {
		if (!view->have_restore) {
			return;
		}
		view->have_restore = false;
		box = view->restore;
	} else {
		if (!view->have_restore) {
			view->restore = (struct wlr_box){ view->x, view->y, view->w, view->h };
			view->have_restore = true;
		}
		struct wlr_box mon;
		output_box_for(server, view->restore.x, view->restore.y,
			view->restore.width, view->restore.height, !view->fullscreen, &mon);
		if (view->fullscreen) {
			box = mon;
		} else {
			int xi = deco_x_indent(view), yi = deco_y_indent(view);
			box.x = mon.x + xi;
			box.y = mon.y + yi;
			box.width = mon.x + mon.width - box.x - 1;
			box.height = mon.y + mon.height - box.y - 1;
			if (view->impl->snap_size) {
				view->impl->snap_size(view, &box.width, &box.height);
			}
		}
	}

	view_set_position(view, box.x, box.y);
	view->impl->set_size(view, box.width, box.height);
	view->impl->set_state(view);
	deco_update(view);
	wlr_scene_node_reparent(&view->scene_tree->node, view->fullscreen ?
		server->layer_fullscreen : server->layer_views);
	raise_view(view);
}

void server_usable_changed(struct server *server) {
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		if (view->fullscreen) {
			continue;
		}
		if (view->maximized) {
			/* in place: view_apply_state() would raise it */
			struct wlr_box mon;
			output_box_for(server, view->restore.x, view->restore.y,
				view->restore.width, view->restore.height, true, &mon);
			int xi = deco_x_indent(view), yi = deco_y_indent(view);
			view_set_position(view, mon.x + xi, mon.y + yi);
			int w = mon.x + mon.width - view->x - 1;
			int h = mon.y + mon.height - view->y - 1;
			if (view->impl->snap_size) {
				view->impl->snap_size(view, &w, &h);
			}
			view->impl->set_size(view, w, h);
			continue;
		}
		/* Client::keepOffStrut */
		int min_y = view_min_y(view, view->x, view->y);
		if (view->y < min_y) {
			view_set_position(view, view->x, min_y);
		}
		/* its monitor went: bring it where it can be reached */
		int x = view->x, y = view->y;
		struct wlr_box frame = { x - deco_x_indent(view), y - deco_y_indent(view),
			view->w + deco_x_indent(view), view->h + deco_y_indent(view) };
		if (!wlr_output_layout_intersects(server->output_layout, NULL, &frame) &&
				!wl_list_empty(&server->output_layout->outputs)) {
			struct wlr_box mon;
			output_box_for(server, x, y, view->w, view->h, true, &mon);
			if (x + view->w > mon.x + mon.width) x = mon.x + mon.width - view->w - 1;
			if (y + view->h > mon.y + mon.height) y = mon.y + mon.height - view->h - 1;
			clamp_reachable(view, &x, &y);
			view_set_position(view, x, y);
		}
	}
}

void view_set_maximized(struct view *view, bool maximized) {
	if (!view->mapped || view->maximized == maximized ||
			view_is_fixed_size(view)) {
		return;
	}
	view->maximized = maximized;
	view_apply_state(view);
}

void view_set_fullscreen(struct view *view, bool fullscreen) {
	if (!view->mapped || view->fullscreen == fullscreen) {
		return;
	}
	view->fullscreen = fullscreen;
	view_apply_state(view);
}

/* ---- keyboard ---------------------------------------------------------- */

static void keyboard_handle_modifiers(struct wl_listener *listener, void *data) {
	struct keyboard *keyboard = wl_container_of(listener, keyboard, modifiers);
	session_activity(keyboard->server);
	/* a password is not for the input method */
	if (!keyboard->server->locked &&
			ime_handle_modifiers(keyboard->server, keyboard->wlr_keyboard)) {
		return;
	}
	wlr_seat_set_keyboard(keyboard->server->seat, keyboard->wlr_keyboard);
	wlr_seat_keyboard_notify_modifiers(keyboard->server->seat,
		&keyboard->wlr_keyboard->modifiers);
}

/*
 * The volume and brightness keys are the bar's (wm2tj-bar-wl), as under
 * X11 where wm2tj-bar grabs them.  A Wayland client cannot grab keys, so
 * the bar listens on a socket and we hand them over by name.  No bar
 * listening: the key goes on to the program as any other.
 */
static bool send_to_bar(xkb_keysym_t sym) {
	switch (sym) {
	case XKB_KEY_XF86AudioRaiseVolume:
	case XKB_KEY_XF86AudioLowerVolume:
	case XKB_KEY_XF86AudioMute:
	case XKB_KEY_XF86AudioMicMute:
	case XKB_KEY_XF86MonBrightnessUp:
	case XKB_KEY_XF86MonBrightnessDown:
		break;
	default:
		return false;
	}
	const char *dir = getenv("XDG_RUNTIME_DIR");
	const char *display = getenv("WAYLAND_DISPLAY");
	if (!dir || !display) {
		return false;
	}
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/wm2tj-bar.%s.keys",
		dir, display);
	char name[64] = "key ";
	xkb_keysym_get_name(sym, name + 4, sizeof(name) - 5);
	strcat(name, "\n");
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) {
		return false;
	}
	bool sent = sendto(fd, name, strlen(name), 0,
		(struct sockaddr *)&addr, sizeof(addr)) >= 0;
	close(fd);
	return sent;
}

/* Ctrl+Alt+Left / Right: the next desktop, with Shift the window comes
 * along.  Super+1 .. 9: that desktop, with Shift the window is sent there.
 * With one desktop the keys are the program's. */
static bool handle_desktop_key(struct server *server, uint32_t modifiers,
		xkb_keysym_t sym, xkb_keysym_t base) {
	bool shift = modifiers & WLR_MODIFIER_SHIFT;
	uint32_t mods = modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT |
		WLR_MODIFIER_LOGO);
	int to;
	if (server->desktop_count < 2) {
		return false;
	}
	if (mods == (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT) &&
			(sym == XKB_KEY_Left || sym == XKB_KEY_Right)) {
		to = server->current_desktop + (sym == XKB_KEY_Right ? 1 : -1);
	} else if (mods == WLR_MODIFIER_LOGO && base >= XKB_KEY_1 && base <= XKB_KEY_9) {
		to = base - XKB_KEY_1;
	} else {
		return false;
	}
	if (to < 0 || to >= server->desktop_count) {
		return true;
	}
	if (server->menu) {
		menu_close(server);
	}
	struct view *view = server->active_view;
	if (shift && view && !view_is_transient(view)) {
		view_to_desktop(view, to);
		if (mods != WLR_MODIFIER_LOGO) {
			view_bring_forward(view);
		}
	} else if (!shift) {
		desktop_switch(server, to);
	}
	return true;
}

/* Provisional keys, until the menu and a key table exist. */
static bool handle_keybinding(struct server *server, uint32_t modifiers,
		xkb_keysym_t sym, xkb_keysym_t base) {
	if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
		if (server->session) {
			wlr_session_change_vt(server->session,
				sym - XKB_KEY_XF86Switch_VT_1 + 1);
		}
		return true;
	}
	if (send_to_bar(sym)) {
		return true;
	}
	if (server->locked) {
		return false;           /* the rest would reach behind the lock */
	}
	bool ctrl = modifiers & WLR_MODIFIER_CTRL;
	bool alt = modifiers & WLR_MODIFIER_ALT;
	bool logo = modifiers & WLR_MODIFIER_LOGO;

	if (handle_desktop_key(server, modifiers, sym, base)) {
		return true;
	}
	if (logo && !ctrl && !alt && base == XKB_KEY_l && *config.lock_command) {
		spawn(config.lock_command);
		return true;
	}
	if (ctrl && alt && sym == XKB_KEY_BackSpace) {
		wl_display_terminate(server->wl_display);
		return true;
	}
	if (logo && sym == XKB_KEY_Return) {
		spawn_terminal();
		return true;
	}
	if (alt && !ctrl && (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab)) {
		circulate(server);
		return true;
	}
	return false;
}

/* ---- the menu's keys, held down ---- */

/* the clients repeat a held key themselves; for the menu it is up to us */
static struct {
	struct wl_event_source *timer;
	struct wlr_keyboard *keyboard;
	uint32_t keycode;
	xkb_keysym_t sym;
	char utf8[16];
} repeat;

static void repeat_stop(void) {
	if (repeat.keyboard) {
		repeat.keyboard = NULL;
		wl_event_source_timer_update(repeat.timer, 0);
	}
}

static int repeat_again(void *data) {
	struct server *server = data;
	if (!repeat.keyboard || !server->menu) {
		repeat_stop();
		return 0;
	}
	wl_event_source_timer_update(repeat.timer, 1000 / repeat.keyboard->repeat_info.rate);
	menu_key(server, repeat.sym, repeat.utf8);
	return 0;
}

static void key_to_menu(struct server *server, struct wlr_keyboard *keyboard,
		uint32_t keycode, xkb_keysym_t sym, uint32_t modifiers) {
	char utf8[16] = "";
	if (!(modifiers & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT | WLR_MODIFIER_LOGO))) {
		xkb_state_key_get_utf8(keyboard->xkb_state, keycode, utf8, sizeof(utf8));
	}
	repeat_stop();
	menu_key(server, sym, utf8);
	/* what an input method sends on, it repeats itself */
	if (server->menu && keyboard->repeat_info.rate > 0 &&
			keyboard->repeat_info.delay > 0 &&
			!ime_owns_keyboard(server, keyboard) &&
			xkb_keymap_key_repeats(keyboard->keymap, keycode)) {
		repeat.keyboard = keyboard;
		repeat.keycode = keycode;
		repeat.sym = sym;
		snprintf(repeat.utf8, sizeof(repeat.utf8), "%s", utf8);
		wl_event_source_timer_update(repeat.timer, keyboard->repeat_info.delay);
	}
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
	struct keyboard *keyboard = wl_container_of(listener, keyboard, key);
	struct server *server = keyboard->server;
	struct wlr_keyboard_key_event *event = data;
	struct wlr_seat *seat = server->seat;
	struct wlr_keyboard *wlr_keyboard = keyboard->wlr_keyboard;
	bool pressed = event->state == WL_KEYBOARD_KEY_STATE_PRESSED;

	session_activity(server);
	uint32_t keycode = event->keycode + 8;
	const xkb_keysym_t *syms;
	int nsyms = xkb_state_key_get_syms(wlr_keyboard->xkb_state, keycode, &syms);

	if (repeat.keyboard == wlr_keyboard && repeat.keycode == keycode) {
		repeat_stop();
	}
	bool handled = false;
	uint32_t modifiers = wlr_keyboard_get_modifiers(wlr_keyboard);
	if (pressed) {
		/* the key without Shift: Super+Shift+1 is "1" on any layout */
		const xkb_keysym_t *plain;
		int nplain = xkb_keymap_key_get_syms_by_level(wlr_keyboard->keymap, keycode,
			xkb_state_key_get_layout(wlr_keyboard->xkb_state, keycode), 0, &plain);
		for (int i = 0; i < nsyms; i++) {
			handled = handle_keybinding(server, modifiers, syms[i],
				nplain > 0 ? plain[0] : syms[i]) || handled;
		}
	}
	if (server->locked) {
		/* to the lock screen and nowhere else, whoever has the focus */
		if (!handled && session_is_lock_surface(server,
				seat->keyboard_state.focused_surface)) {
			wlr_seat_set_keyboard(seat, wlr_keyboard);
			wlr_seat_keyboard_notify_key(seat, event->time_msec,
				event->keycode, event->state);
		}
		return;
	}
	if (!handled && ime_handle_key(server, wlr_keyboard,
			event->time_msec, event->keycode, event->state)) {
		return;
	}
	if (server->menu) {
		/* typing searches the menu; the clients hear nothing */
		if (!handled && pressed && nsyms > 0) {
			key_to_menu(server, wlr_keyboard, keycode, syms[0], modifiers);
		}
		return;
	}
	if (!handled) {
		wlr_seat_set_keyboard(seat, wlr_keyboard);
		wlr_seat_keyboard_notify_key(seat, event->time_msec,
			event->keycode, event->state);
	}
}

static void keyboard_handle_destroy(struct wl_listener *listener, void *data) {
	struct keyboard *keyboard = wl_container_of(listener, keyboard, destroy);
	if (repeat.keyboard == keyboard->wlr_keyboard) {
		repeat_stop();
	}
	wl_list_remove(&keyboard->modifiers.link);
	wl_list_remove(&keyboard->key.link);
	wl_list_remove(&keyboard->destroy.link);
	wl_list_remove(&keyboard->link);
	free(keyboard);
}

void server_update_capabilities(struct server *server) {
	uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
	if (!wl_list_empty(&server->keyboards)) {
		caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	}
	if (server->touch_devices > 0) {
		caps |= WL_SEAT_CAPABILITY_TOUCH;
	}
	wlr_seat_set_capabilities(server->seat, caps);
}

static void server_new_keyboard(struct server *server,
		struct wlr_input_device *device, bool virtual) {
	struct wlr_keyboard *wlr_keyboard = wlr_keyboard_from_input_device(device);

	struct keyboard *keyboard = calloc(1, sizeof(*keyboard));
	keyboard->server = server;
	keyboard->wlr_keyboard = wlr_keyboard;

	if (!virtual) {
		/* layout from XKB_DEFAULT_LAYOUT and friends (jp on a JIS board) */
		struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, NULL,
			XKB_KEYMAP_COMPILE_NO_FLAGS);
		if (keymap) {
			wlr_keyboard_set_keymap(wlr_keyboard, keymap);
			xkb_keymap_unref(keymap);
		}
		xkb_context_unref(context);
	}
	wlr_keyboard_set_repeat_info(wlr_keyboard, 25, 600);

	keyboard->modifiers.notify = keyboard_handle_modifiers;
	wl_signal_add(&wlr_keyboard->events.modifiers, &keyboard->modifiers);
	keyboard->key.notify = keyboard_handle_key;
	wl_signal_add(&wlr_keyboard->events.key, &keyboard->key);
	keyboard->destroy.notify = keyboard_handle_destroy;
	wl_signal_add(&device->events.destroy, &keyboard->destroy);

	wlr_seat_set_keyboard(server->seat, keyboard->wlr_keyboard);
	wl_list_insert(&server->keyboards, &keyboard->link);
	server_update_capabilities(server);
}

struct pointer {
	struct wl_list link;                /* server.pointers */
	struct wlr_input_device *device;
	struct wl_listener destroy;
};

static void pointer_destroy(struct wl_listener *listener, void *data) {
	struct pointer *pointer = wl_container_of(listener, pointer, destroy);
	wl_list_remove(&pointer->link);
	wl_list_remove(&pointer->destroy.link);
	free(pointer);
}

/* Under X11 the touchpad is set up in xorg.conf; here it is ours to do. */
static void configure_pointer(struct wlr_input_device *device) {
	if (!wlr_input_device_is_libinput(device)) {
		return;
	}
	struct libinput_device *dev = wlr_libinput_get_device_handle(device);
	if (libinput_device_config_tap_get_finger_count(dev) > 0) {
		libinput_device_config_tap_set_enabled(dev, config.tap_to_click ?
			LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
	}
	if (libinput_device_config_scroll_has_natural_scroll(dev)) {
		libinput_device_config_scroll_set_natural_scroll_enabled(dev,
			config.natural_scroll);
	}
	if (libinput_device_config_dwt_is_available(dev)) {
		libinput_device_config_dwt_set_enabled(dev, config.disable_while_typing ?
			LIBINPUT_CONFIG_DWT_ENABLED : LIBINPUT_CONFIG_DWT_DISABLED);
	}
	uint32_t methods = libinput_device_config_click_get_methods(dev);
	if (methods & LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER) {
		libinput_device_config_click_set_method(dev, config.click_finger ?
			LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER :
			libinput_device_config_click_get_default_method(dev));
	}
	if (libinput_device_config_accel_is_available(dev)) {
		libinput_device_config_accel_set_speed(dev, config.pointer_speed);
	}
}

static void server_new_input(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, new_input);
	struct wlr_input_device *device = data;
	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		server_new_keyboard(server, device, false);
		break;
	case WLR_INPUT_DEVICE_POINTER: {
		configure_pointer(device);
		wlr_cursor_attach_input_device(server->cursor, device);
		struct pointer *pointer = calloc(1, sizeof(*pointer));
		pointer->device = device;
		pointer->destroy.notify = pointer_destroy;
		wl_signal_add(&device->events.destroy, &pointer->destroy);
		wl_list_insert(&server->pointers, &pointer->link);
		break;
	}
	case WLR_INPUT_DEVICE_TOUCH:
		input_new_touch(server, device);
		break;
	case WLR_INPUT_DEVICE_TABLET:
		input_new_tablet(server, device);
		break;
	default:
		break;
	}
	server_update_capabilities(server);
}

/* wtype and friends: also what the tests type with */
static void server_new_virtual_keyboard(struct wl_listener *listener, void *data) {
	struct server *server =
		wl_container_of(listener, server, new_virtual_keyboard);
	struct wlr_virtual_keyboard_v1 *keyboard = data;
	server_new_keyboard(server, &keyboard->keyboard.base, true);
}

static void server_new_virtual_pointer(struct wl_listener *listener, void *data) {
	struct server *server =
		wl_container_of(listener, server, new_virtual_pointer);
	struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
	wlr_cursor_attach_input_device(server->cursor,
		&event->new_pointer->pointer.base);
}

/* ---- seat requests ----------------------------------------------------- */

static void seat_request_cursor(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, request_cursor);
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	if (server->cursor_mode == CURSOR_PASSTHROUGH &&
			server->seat->pointer_state.focused_client == event->seat_client) {
		wlr_cursor_set_surface(server->cursor, event->surface,
			event->hotspot_x, event->hotspot_y);
	}
}

static void seat_request_set_shape(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, request_set_shape);
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (event->device_type == WLR_CURSOR_SHAPE_MANAGER_V1_DEVICE_TYPE_POINTER &&
			server->cursor_mode == CURSOR_PASSTHROUGH &&
			server->seat->pointer_state.focused_client == event->seat_client) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr,
			wlr_cursor_shape_v1_name(event->shape));
	}
}

static void seat_request_set_selection(struct wl_listener *listener, void *data) {
	struct server *server =
		wl_container_of(listener, server, request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(server->seat, event->source, event->serial);
}

static void seat_request_set_primary_selection(struct wl_listener *listener,
		void *data) {
	struct server *server =
		wl_container_of(listener, server, request_set_primary_selection);
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(server->seat, event->source, event->serial);
}

static void seat_request_start_drag(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, request_start_drag);
	struct wlr_seat_request_start_drag_event *event = data;
	if (wlr_seat_validate_pointer_grab_serial(server->seat, event->origin,
			event->serial)) {
		wlr_seat_start_pointer_drag(server->seat, event->drag, event->serial);
		return;
	}
	struct wlr_touch_point *point;
	if (wlr_seat_validate_touch_grab_serial(server->seat, event->origin,
			event->serial, &point)) {
		wlr_seat_start_touch_drag(server->seat, event->drag, event->serial, point);
	} else {
		wlr_data_source_destroy(event->drag->source);
	}
}

static void seat_drag_destroy(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, drag_destroy);
	/* the icon's scene node went with its surface */
	server->drag_icon = NULL;
	wl_list_remove(&server->drag_destroy.link);
}

static void seat_start_drag(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, start_drag);
	struct wlr_drag *drag = data;
	server->press_locked = false;
	if (drag->icon) {
		server->drag_icon = wlr_scene_drag_icon_create(server->layer_overlay,
			drag->icon);
		wlr_scene_node_set_position(&server->drag_icon->node,
			server->cursor->x, server->cursor->y);
	}
	server->drag_destroy.notify = seat_drag_destroy;
	wl_signal_add(&drag->events.destroy, &server->drag_destroy);
}

/* ---- pointer ----------------------------------------------------------- */

/*
 * What is under the pointer: a client surface (with surface coords), a part
 * of a frame, or nothing but the background.
 */
struct view *server_view_at(struct server *server, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy,
		enum deco_part *part, struct layer_surface **layer) {
	*surface = NULL;
	*part = DECO_NONE;
	*layer = NULL;

	if (server->locked) {
		*surface = session_lock_surface_at(server, lx, ly, sx, sy);
		return NULL;
	}

	/* top to bottom; the overlay tree (drag icons) is not in the way */
	struct wlr_scene_tree *const trees[] = {
		server->layers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY],
		server->layer_unmanaged,
		server->layer_fullscreen,
		server->layers[ZWLR_LAYER_SHELL_V1_LAYER_TOP],
		server->layer_views,
		server->layers[ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM],
		server->layers[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND],
	};
	struct wlr_scene_node *node = NULL;
	for (size_t i = 0; i < sizeof(trees) / sizeof(trees[0]) && !node; ++i) {
		node = wlr_scene_node_at(&trees[i]->node, lx, ly, sx, sy);
	}
	if (!node) {
		return NULL;
	}
	struct wlr_scene_tree *tree = node->parent;
	while (tree && !tree->node.data) {
		tree = tree->node.parent;
	}
	struct view *view = tree ? tree->node.data : NULL;

	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_surface *scene_surface =
			wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));
		if (scene_surface) {
			*surface = scene_surface->surface;
			if (!view) {
				*layer = layer_surface_from_surface(*surface);
			}
			return view;
		}
	}
	if (view) {
		*part = deco_part_at(view,
			(int)lx - (view->x - deco_x_indent(view)),
			(int)ly - (view->y - deco_y_indent(view)));
	}
	return view;
}

static void reset_cursor_mode(struct server *server) {
	server->cursor_mode = CURSOR_PASSTHROUGH;
	server->grabbed_view = NULL;
	server->button_kill = false;
	wl_event_source_timer_update(server->button_timer, 0);
	desktop_drag_edge(server, 0);
}

/* the window being dragged goes away, the screen is locked: let go */
void server_cancel_grab(struct server *server) {
	reset_cursor_mode(server);
	server->press_locked = false;
}

/* the close button held for destroy_window_delay: a different pointer, and
 * letting go now ends the program without asking it */
static int button_held(void *data) {
	struct server *server = data;
	if (server->cursor_mode == CURSOR_BUTTON) {
		server->button_kill = true;
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, "not-allowed");
	}
	return 0;
}

/*
 * WindowManager::outerEdge: -1 or 1 if the pointer is against the left or
 * right edge of the screen, with no other monitor beyond it; else 0.
 */
static int outer_edge(struct server *server) {
	double x = server->cursor->x, y = server->cursor->y;
	struct output *output = output_at_cursor(server);
	if (!output) {
		return 0;
	}
	struct wlr_box mon;
	wlr_output_layout_get_box(server->output_layout, output->wlr_output, &mon);
	int side = x <= mon.x ? -1 : x >= mon.x + mon.width - 1 ? 1 : 0;
	int beyond = side < 0 ? mon.x - 1 : mon.x + mon.width;
	if (!side || wlr_output_layout_output_at(server->output_layout, beyond, y)) {
		return 0;
	}
	return side;
}

static void begin_grab(struct view *view, enum cursor_mode mode, uint32_t edges,
		uint32_t button) {
	struct server *server = view->server;
	server->grabbed_view = view;
	server->grab_button = button;
	server->cursor_mode = mode;
	server->grab_x = server->cursor->x;
	server->grab_y = server->cursor->y;
	server->grab_box = (struct wlr_box){ view->x, view->y, view->w, view->h };
	server->resize_edges = edges;
	server->moved = false;
	wlr_seat_pointer_clear_focus(server->seat);

	const char *shape = "default";
	if (mode == CURSOR_RESIZE) {
		bool right = edges & WLR_EDGE_RIGHT, bottom = edges & WLR_EDGE_BOTTOM;
		shape = right && bottom ? "se-resize" : right ? "e-resize" :
			bottom ? "s-resize" : (edges & WLR_EDGE_LEFT) ? "w-resize" : "n-resize";
	}
	wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, shape);
}

static void process_cursor_move(struct server *server) {
	struct view *view = server->grabbed_view;
	int dx = server->cursor->x - server->grab_x;
	int dy = server->cursor->y - server->grab_y;

	if (server->cursor_mode == CURSOR_TAB) {
		if (abs(dx) < DRAG_THRESHOLD && abs(dy) < DRAG_THRESHOLD) {
			return;
		}
		server->cursor_mode = CURSOR_MOVE;
	}
	server->moved = true;
	if (view->maximized || view->fullscreen) {
		return;
	}
	int x = server->grab_box.x + dx, y = server->grab_box.y + dy;
	int min_y = view_min_y(view, x, y);
	view_set_position(view, x, y < min_y ? min_y : y);
	desktop_drag_edge(server, outer_edge(server));
}

static void process_cursor_resize(struct server *server) {
	struct view *view = server->grabbed_view;
	int dx = server->cursor->x - server->grab_x;
	int dy = server->cursor->y - server->grab_y;
	struct wlr_box box = server->grab_box;

	if (view->maximized || view->fullscreen) {
		return;
	}
	if (server->resize_edges & WLR_EDGE_RIGHT) {
		box.width += dx;
	} else if (server->resize_edges & WLR_EDGE_LEFT) {
		box.x += dx;
		box.width -= dx;
	}
	if (server->resize_edges & WLR_EDGE_BOTTOM) {
		box.height += dy;
	} else if (server->resize_edges & WLR_EDGE_TOP) {
		box.y += dy;
		box.height -= dy;
	}

	int min_w, min_h, max_w, max_h;
	view->impl->size_limits(view, &min_w, &min_h, &max_w, &max_h);
	if (min_w < 1) min_w = 1;
	if (min_h < 1) min_h = 1;
	if (box.width < min_w) box.width = min_w;
	if (box.height < min_h) box.height = min_h;
	if (max_w > 0 && box.width > max_w) box.width = max_w;
	if (max_h > 0 && box.height > max_h) box.height = max_h;
	if (view->impl->snap_size) {
		view->impl->snap_size(view, &box.width, &box.height);
	}

	/* a left or top edge stays with the pointer: keep the far side still */
	if (server->resize_edges & WLR_EDGE_LEFT) {
		box.x = server->grab_box.x + server->grab_box.width - box.width;
	}
	if (server->resize_edges & WLR_EDGE_TOP) {
		box.y = server->grab_box.y + server->grab_box.height - box.height;
	}
	if (box.x != view->x || box.y != view->y) {
		view_set_position(view, box.x, box.y);
	}
	view->impl->set_size(view, box.width, box.height);
}

static int raise_timeout(void *data) {
	struct server *server = data;
	struct view *view = server->raise_view;
	server->raise_view = NULL;
	if (view && view_shown(view) && !server->menu &&
			server->cursor_mode == CURSOR_PASSTHROUGH &&
			server->seat->pointer_state.button_count == 0) {
		focus_view(view);
		raise_view(view);
		server_pointer_refresh(server);
	}
	return 0;
}

void server_hover(struct server *server, struct view *view) {
	struct wlr_seat *seat = server->seat;
	/* focus follows the pointer unless click_to_focus; not while a client
	 * has a menu up, which a focus change would close */
	if (!view || view == server->active_view || config.click_to_focus ||
			wlr_seat_pointer_has_grab(seat) ||
			seat->pointer_state.button_count > 0) {
		if (server->raise_view) {
			server->raise_view = NULL;
			wl_event_source_timer_update(server->raise_timer, 0);
		}
		return;
	}
	if (config.auto_raise) {
		/* WindowManager::considerFocusChange: once the pointer has come
		 * to rest there */
		wl_event_source_timer_update(server->raise_timer,
			server->raise_view == view ? config.pointer_stopped_delay :
			config.auto_raise_delay);
		server->raise_view = view;
		return;
	}
	if (config.raise_on_focus) {
		raise_view(view);
	}
	focus_view(view);
}

static void process_cursor_motion(struct server *server, uint32_t time) {
	struct wlr_seat *seat = server->seat;

	if (server->drag_icon && seat->drag) {
		wlr_scene_node_set_position(&server->drag_icon->node,
			server->cursor->x, server->cursor->y);
	}

	if (server->menu) {
		menu_motion(server);
		return;
	}
	if (desktop_sliding()) {
		return;                 /* the pointer is being carried along */
	}

	switch (server->cursor_mode) {
	case CURSOR_TAB:
	case CURSOR_MOVE:
		process_cursor_move(server);
		return;
	case CURSOR_RESIZE:
		process_cursor_resize(server);
		return;
	case CURSOR_BUTTON:
		return;
	case CURSOR_PASSTHROUGH:
		break;
	}

	/* a drag that began on a client stays with it until the button is up */
	if (server->press_locked && seat->pointer_state.focused_surface &&
			seat->pointer_state.button_count > 0 && !seat->drag) {
		wlr_seat_pointer_notify_motion(seat, time,
			server->cursor->x - server->press_origin_x,
			server->cursor->y - server->press_origin_y);
		return;
	}

	double sx, sy;
	struct wlr_surface *surface;
	enum deco_part part;
	struct layer_surface *layer;
	struct view *view = server_view_at(server, server->cursor->x, server->cursor->y,
		&surface, &sx, &sy, &part, &layer);

	if (!surface) {
		const char *shape = "default";
		if (part == DECO_RESIZE) shape = "se-resize";
		else if (part == DECO_RESIZE_H) shape = "e-resize";
		else if (part == DECO_RESIZE_V) shape = "s-resize";
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr, shape);
	}

	server_hover(server, view);

	if (surface) {
		wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
		wlr_seat_pointer_notify_motion(seat, time, sx, sy);
	} else {
		wlr_seat_pointer_clear_focus(seat);
	}
}

void server_pointer_refresh(struct server *server) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	process_cursor_motion(server, now.tv_sec * 1000 + now.tv_nsec / 1000000);
}

void server_motion(struct server *server, uint32_t time) {
	process_cursor_motion(server, time);
}

static void server_cursor_motion(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, cursor_motion);
	struct wlr_pointer_motion_event *event = data;
	session_activity(server);
	wlr_cursor_move(server->cursor, &event->pointer->base,
		event->delta_x, event->delta_y);
	process_cursor_motion(server, event->time_msec);
}

static void server_cursor_motion_absolute(struct wl_listener *listener, void *data) {
	struct server *server =
		wl_container_of(listener, server, cursor_motion_absolute);
	struct wlr_pointer_motion_absolute_event *event = data;
	session_activity(server);
	wlr_cursor_warp_absolute(server->cursor, &event->pointer->base,
		event->x, event->y);
	process_cursor_motion(server, event->time_msec);
}

/* a button let go after the frame took the press */
static void finish_grab(struct server *server, uint32_t time) {
	struct view *view = server->grabbed_view;
	enum cursor_mode mode = server->cursor_mode;
	bool kill = server->button_kill;
	reset_cursor_mode(server);

	double sx, sy;
	struct wlr_surface *surface;
	enum deco_part part;
	struct layer_surface *layer;
	struct view *under = server_view_at(server, server->cursor->x, server->cursor->y,
		&surface, &sx, &sy, &part, &layer);

	if (mode == CURSOR_BUTTON) {
		/* let go on the button: close.  Dragged off it: nothing.  A
		 * touchpad's click moves the pointer a little, so "on" reaches
		 * a few pixels round it */
		int fx = (int)server->cursor->x - (view->x - deco_x_indent(view));
		int fy = (int)server->cursor->y - (view->y - deco_y_indent(view));
		if ((under == view && !surface && part == DECO_BUTTON) ||
				deco_near_button(view, fx, fy)) {
			if (kill) {
				view->impl->kill(view);         /* view may be gone now */
				process_cursor_motion(server, time);
				return;
			}
			view->impl->close(view);
		}
	} else if (mode == CURSOR_TAB) {
		/* a click on the tab that did not turn into a move; a second one
		 * soon after toggles maximize (Border::eventButton) */
		if (server->last_tab_view == view &&
				time - server->last_tab_time < (uint32_t)config.double_click_time) {
			server->last_tab_view = NULL;
			view_set_maximized(view, !view->maximized);
		} else {
			server->last_tab_view = view;
			server->last_tab_time = time;
		}
	} else if (mode == CURSOR_MOVE) {
		server->last_tab_view = NULL;
	}
	process_cursor_motion(server, time);
}

void server_press_client(struct server *server, struct view *view,
		struct layer_surface *layer) {
	layers_handle_click(server, layer);
	if (view && !wlr_seat_pointer_has_grab(server->seat) &&
			!wlr_seat_touch_has_grab(server->seat)) {
		raise_view(view);
		focus_view(view);
	}
}

static void handle_button(struct server *server, uint32_t time, uint32_t button,
		bool pressed) {
	struct wlr_seat *seat = server->seat;
	enum wl_pointer_button_state state = pressed ?
		WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;

	if (server->menu) {
		/* it opened on a press and picks on a press; releases mean nothing */
		if (pressed) {
			menu_press(server);
		}
		return;
	}

	if (!pressed) {
		if (server->cursor_mode != CURSOR_PASSTHROUGH) {
			/* A move the client asked for began with a press the client
			 * was sent, so the seat has that button down: it must hear of
			 * the release too, or it counts the button as held for ever.
			 * Nobody has the pointer during a grab, so nothing is sent. */
			wlr_seat_pointer_notify_button(seat, time,
				button, state);
			if (button == server->grab_button) {
				finish_grab(server, time);
			}
			return;
		}
		wlr_seat_pointer_notify_button(seat, time,
			button, state);
		if (seat->pointer_state.button_count == 0) {
			server->press_locked = false;
			process_cursor_motion(server, time);
		}
		return;
	}

	if (server->cursor_mode != CURSOR_PASSTHROUGH) {
		return;                 /* another button during a move or resize */
	}

	double sx, sy;
	struct wlr_surface *surface;
	enum deco_part part;
	struct layer_surface *layer;
	struct view *view = server_view_at(server, server->cursor->x, server->cursor->y,
		&surface, &sx, &sy, &part, &layer);

	if (server->unmanaged_focus && (!surface ||
			wlr_surface_get_root_surface(surface) != server->unmanaged_focus)) {
		/* a click anywhere else takes the keys back from an X11 window
		 * that had grabbed them (dmenu and the like) */
		server->unmanaged_focus = NULL;
		server_refocus(server);
	}

	if (surface) {
		/* a click in the client: raise and focus, and the client still
		 * gets the click (WindowManager::eventButton).  Not while it has a
		 * menu up: the click belongs to the menu. */
		server_press_client(server, view, layer);
		if (seat->pointer_state.button_count == 0) {
			server->press_locked = true;
			server->press_origin_x = server->cursor->x - sx;
			server->press_origin_y = server->cursor->y - sy;
		}
		wlr_seat_pointer_notify_button(seat, time,
			button, state);
		return;
	}

	if (server->locked) {
		return;
	}
	layers_handle_click(server, NULL);
	if (!view) {
		/* background: right click opens the menu, left click brings the
		 * next window round (the other way round from 1996, for touchpads) */
		if (button == BTN_LEFT) {
			circulate(server);
		} else if (button == BTN_RIGHT) {
			menu_open(server);
		}
		return;
	}

	if (button == BTN_RIGHT) {
		circulate(server);      /* right click on a frame, as wm2 did */
		return;
	}
	/* middle click (three-finger tap) on the tab hides the window */
	if (button == BTN_MIDDLE && part == DECO_TAB && !view_is_transient(view)) {
		view_hide(view);
		return;
	}
	raise_view(view);
	focus_view(view);
	if (button != BTN_LEFT) {
		return;
	}

	switch (part) {
	case DECO_TAB:
		begin_grab(view, CURSOR_TAB, 0, button);
		break;
	case DECO_BUTTON:
		begin_grab(view, CURSOR_BUTTON, 0, button);
		if (config.destroy_window_delay > 0) {
			wl_event_source_timer_update(server->button_timer,
				config.destroy_window_delay);
		}
		break;
	case DECO_FRAME:
		begin_grab(view, CURSOR_MOVE, 0, button);
		break;
	case DECO_RESIZE_H:
		begin_grab(view, CURSOR_RESIZE, WLR_EDGE_RIGHT, button);
		break;
	case DECO_RESIZE_V:
		begin_grab(view, CURSOR_RESIZE, WLR_EDGE_BOTTOM, button);
		break;
	case DECO_RESIZE:
		begin_grab(view, CURSOR_RESIZE, WLR_EDGE_RIGHT | WLR_EDGE_BOTTOM, button);
		break;
	case DECO_NONE:
		break;
	}
}

void server_button(struct server *server, uint32_t time, uint32_t button,
		bool pressed) {
	handle_button(server, time, button, pressed);
}

static void server_cursor_button(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, cursor_button);
	struct wlr_pointer_button_event *event = data;
	session_activity(server);
	handle_button(server, event->time_msec, event->button,
		event->state == WL_POINTER_BUTTON_STATE_PRESSED);
}

static void server_cursor_axis(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, cursor_axis);
	struct wlr_pointer_axis_event *event = data;
	session_activity(server);
	if (server->menu) {
		return;
	}
	wlr_seat_pointer_notify_axis(server->seat, event->time_msec,
		event->orientation, event->delta, event->delta_discrete,
		event->source, event->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, cursor_frame);
	wlr_seat_pointer_notify_frame(server->seat);
}

/* ---- views: what xdg-shell and X11 windows share ------------------------ */

void server_output_box(struct server *server, int lx, int ly, bool usable,
		struct wlr_box *box) {
	output_box_for(server, lx, ly, 0, 0, usable, box);
}

void view_init(struct view *view, struct server *server,
		const struct view_impl *impl) {
	view->server = server;
	view->impl = impl;
	wl_list_init(&view->link);
}

/* where a new window goes: dialogs over their parent, the rest stepping
 * down from the top left of the monitor the pointer is on */
static void place_view(struct view *view) {
	struct server *server = view->server;
	int xi = deco_x_indent(view), yi = deco_y_indent(view);
	struct wlr_box mon;
	output_box_for(server, server->cursor->x, server->cursor->y, 0, 0, true, &mon);

	int x, y;
	struct view *pv = NULL, *v;
	wl_list_for_each(v, &server->views, link) {
		if (view->impl->is_child_of(view, v)) {
			pv = v;
			break;
		}
	}
	if (pv) {
		x = pv->x + (pv->w - view->w) / 2;
		y = pv->y + (pv->h - view->h) / 2;
		output_box_for(server, pv->x, pv->y, pv->w, pv->h, true, &mon);
	} else {
		int step = server->placed++ % 8;
		x = mon.x + xi + 24 + step * 32;
		y = mon.y + yi + 24 + step * 32;
	}
	if (x + view->w + 1 > mon.x + mon.width) x = mon.x + mon.width - view->w - 1;
	if (y + view->h + 1 > mon.y + mon.height) y = mon.y + mon.height - view->h - 1;
	if (x < mon.x + xi) x = mon.x + xi;
	if (y < mon.y + yi) y = mon.y + yi;
	view_set_position(view, x, y);
}

/* a window that names its own place (X11: -geometry, a program that puts
 * itself somewhere) gets it as long as the frame can still be reached
 * (Client::manage).  x, y: the client area. */
static void clamp_reachable(struct view *view, int *x, int *y) {
	struct server *server = view->server;
	int xi = deco_x_indent(view), yi = deco_y_indent(view);
	struct wlr_box mon;
	output_box_for(server, *x, *y, view->w, view->h, true, &mon);

	if (*x > mon.x + mon.width - xi) *x = mon.x + mon.width - xi;
	if (*y > mon.y + mon.height - yi) *y = mon.y + mon.height - yi;
	if (*x < mon.x + xi) *x = mon.x + xi;
	if (*y < mon.y + yi) *y = mon.y + yi;
}

void view_request_position(struct view *view, int x, int y) {
	struct server *server = view->server;
	if (!view->mapped || view->maximized || view->fullscreen ||
			view == server->grabbed_view) {
		return;
	}
	clamp_reachable(view, &x, &y);
	if (x != view->x || y != view->y) {
		view_set_position(view, x, y);
	}
}

void view_map(struct view *view, enum view_place place) {
	struct server *server = view->server;

	view->mapped = true;
	view->desktop = server->current_desktop;
	struct view *v;
	wl_list_for_each(v, &server->views, link) {
		if (view->impl->is_child_of(view, v)) {
			view->desktop = v->desktop;     /* a dialog stays with its window */
		}
	}
	deco_update(view);          /* dialog or not decides the frame's size */
	if (place == VIEW_PLACE_AUTO) {
		place_view(view);
	} else {
		int x = view->x, y = view->y;
		if (place == VIEW_PLACE_FRAME) {
			x += deco_x_indent(view);
			y += deco_y_indent(view);
		}
		clamp_reachable(view, &x, &y);
		view_set_position(view, x, y);
	}
	wl_list_insert(&server->views, &view->link);
	bool shown = view_shown(view);
	wlr_scene_node_set_enabled(&view->scene_tree->node, shown);
	deco_update(view);
	raise_view(view);
	if (shown) {
		focus_view(view);
	}
	taskbar_add(view);
	desktops_update(server);
	session_update_inhibit(server);
}

void view_unmap(struct view *view) {
	struct server *server = view->server;
	bool was_active = view == server->active_view;

	taskbar_remove(view);
	desktop_view_gone(view);

	if (view == server->grabbed_view) {
		reset_cursor_mode(server);
	}
	if (view == server->raise_view) {
		server->raise_view = NULL;
	}
	if (view == server->last_tab_view) {
		server->last_tab_view = NULL;
	}
	menu_view_gone(server, view);
	view->mapped = false;
	view->hidden = false;
	view->active = false;
	view->sticky = false;
	/* a window that comes back starts over as an ordinary one */
	view->maximized = view->fullscreen = view->have_restore = false;
	wlr_scene_node_set_enabled(&view->scene_tree->node, false);
	wlr_scene_node_reparent(&view->scene_tree->node, server->layer_views);
	wl_list_remove(&view->link);
	wl_list_init(&view->link);
	if (was_active) {
		server->active_view = NULL;
		server_focus_top(server);
	}
	desktops_update(server);
	session_update_inhibit(server);
	/* the pointer may now be over another window */
	server_pointer_refresh(server);
}

void view_resized(struct view *view, int w, int h) {
	if (w <= 0 || h <= 0 || (w == view->w && h == view->h)) {
		return;
	}
	view->w = w;
	view->h = h;
	deco_update(view);
}

/* A client's own title bar asks for these (GTK header bars, X11 programs
 * through _NET_WM_MOVERESIZE).  The press went to the client, so the seat
 * knows which button is down; with none down there is nothing to drag by. */
void view_begin_move(struct view *view) {
	struct server *server = view->server;
	struct wlr_seat *seat = server->seat;
	if (!view->mapped || view->hidden || server->menu ||
			server->cursor_mode != CURSOR_PASSTHROUGH ||
			seat->pointer_state.button_count == 0) {
		return;
	}
	server->press_locked = false;
	begin_grab(view, CURSOR_MOVE, 0, seat->pointer_state.grab_button);
}

void view_begin_resize(struct view *view, uint32_t edges) {
	struct server *server = view->server;
	struct wlr_seat *seat = server->seat;
	if (!view->mapped || view->hidden || server->menu ||
			server->cursor_mode != CURSOR_PASSTHROUGH ||
			seat->pointer_state.button_count == 0) {
		return;
	}
	server->press_locked = false;
	begin_grab(view, CURSOR_RESIZE, edges, seat->pointer_state.grab_button);
}

/* ---- state dump (tests) ------------------------------------------------ */

/* SIGTERM, SIGINT (pkill, the bar's "log out"): leave in good order, so that
 * the console and the X server are put back.  Through a pipe and not
 * wl_event_loop_add_signal(), which blocks the signal: Xwayland would inherit
 * that. */
static int quit_pipe[2] = { -1, -1 };

static void quit_signal(int signal) {
	ssize_t n = write(quit_pipe[1], "", 1);
	(void)n;
}

static int handle_quit(int fd, uint32_t mask, void *data) {
	struct server *server = data;
	wlr_log(WLR_INFO, "asked to quit");
	wl_display_terminate(server->wl_display);
	return 0;
}

/*
 * SIGUSR1 writes the windows, top first, to the file named by WM2TJ_DUMP.
 * A Wayland client cannot ask where windows are, so the tests read this.
 */
static int handle_dump_signal(int signal, void *data) {
	struct server *server = data;
	const char *path = getenv("WM2TJ_DUMP");
	if (!path || !*path) {
		return 0;
	}
	char tmp[1024];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "w");
	if (!f) {
		return 0;
	}
	fprintf(f, "cursor x=%d y=%d\n", (int)server->cursor->x, (int)server->cursor->y);
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		const char *title = view_title(view);
		if (!view_shown(view)) {
			fprintf(f, "away desktop=%d w=%d h=%d title=%s\n", view->desktop,
				view->w, view->h, title ? title : "");
			continue;
		}
		fprintf(f, "view x=%d y=%d w=%d h=%d active=%d maximized=%d "
			"fullscreen=%d transient=%d tab=%d desktop=%d sticky=%d "
			"kind=%s title=%s\n",
			view->x, view->y, view->w, view->h, view->active,
			view->maximized, view->fullscreen, view_is_transient(view),
			view->deco.tab_height, view->desktop, view->sticky,
			view->impl->kind, title ? title : "");
	}
	wl_list_for_each(view, &server->hidden, link) {
		const char *title = view_title(view);
		fprintf(f, "hidden w=%d h=%d title=%s\n", view->w, view->h,
			title ? title : "");
	}
	xwayland_dump(server, f);
	fprintf(f, "seat buttons=%zu\n", server->seat->pointer_state.button_count);
	menu_dump(server, f);
	ime_dump(server, f);
	fprintf(f, "desktops current=%d count=%d sliding=%d\n",
		server->current_desktop, server->desktop_count, desktop_sliding());
	outputs_dump(server, f);
	session_dump(server, f);
	fclose(f);
	rename(tmp, path);
	return 0;
}

/*
 * SIGHUP reads ~/.wm2rc again and draws every frame anew: what wm2tj (X11)
 * does by restarting itself, which the settings dialog asks for.  Here the
 * windows stay where they are; only the look, the menu and the touchpad
 * settings change.
 */
static int handle_reload_signal(int signal, void *data) {
	struct server *server = data;
	wlr_log(WLR_INFO, "SIGHUP: reading the settings again");
	if (server->menu) {
		menu_close(server);
	}
	config_load();
	deco_init();
	menu_init();
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		deco_redraw(view);
	}
	wl_list_for_each(view, &server->hidden, link) {
		deco_redraw(view);
	}
	struct pointer *pointer;
	wl_list_for_each(pointer, &server->pointers, link) {
		configure_pointer(pointer->device);
	}
	outputs_reload(server);
	desktops_update(server);
	/* the tab may be wider now: keep maximized windows on the screen */
	server_usable_changed(server);
	server_pointer_refresh(server);
	return 0;
}

/* tests/fake-input.c, in the test build only: touch, pens and gestures that
 * no headless client can make */
void test_input_init(struct server *server) __attribute__((weak));

/* ---- main -------------------------------------------------------------- */

int main(int argc, char *argv[]) {
	char *startup_cmd = NULL;
	enum wlr_log_importance verbosity = WLR_INFO;

	int c;
	while ((c = getopt(argc, argv, "s:dh")) != -1) {
		switch (c) {
		case 's':
			startup_cmd = optarg;
			break;
		case 'd':
			verbosity = WLR_DEBUG;
			break;
		default:
			printf("Usage: %s [-d] [-s startup command]\n", argv[0]);
			return 0;
		}
	}
	if (optind < argc) {
		printf("Usage: %s [-d] [-s startup command]\n", argv[0]);
		return 0;
	}
	wlr_log_init(verbosity, NULL);

	/* SIGUSR1 is read through the event loop (handle_dump_signal).  Block
	 * it before anything starts a thread (Pango does, for its fonts), or a
	 * thread that never heard of it takes the signal and the default
	 * action ends the session. */
	sigset_t usr1;
	sigemptyset(&usr1);
	sigaddset(&usr1, SIGUSR1);
	sigaddset(&usr1, SIGHUP);           /* handle_reload_signal, the same way */
	sigprocmask(SIG_BLOCK, &usr1, NULL);

	config_load();
	deco_init();
	menu_init();

	struct server server = {0};
	server.wl_display = wl_display_create();
	server.backend = wlr_backend_autocreate(
		wl_display_get_event_loop(server.wl_display), &server.session);
	if (server.backend == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_backend");
		return 1;
	}
	server.renderer = wlr_renderer_autocreate(server.backend);
	if (server.renderer == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_renderer");
		return 1;
	}
	wlr_renderer_init_wl_display(server.renderer, server.wl_display);
	server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
	if (server.allocator == NULL) {
		wlr_log(WLR_ERROR, "failed to create wlr_allocator");
		return 1;
	}

	server.compositor = wlr_compositor_create(server.wl_display, 5, server.renderer);
	wlr_subcompositor_create(server.wl_display);
	wlr_data_device_manager_create(server.wl_display);
	wlr_primary_selection_v1_device_manager_create(server.wl_display);
	wlr_data_control_manager_v1_create(server.wl_display);
	wlr_viewporter_create(server.wl_display);
	wlr_single_pixel_buffer_manager_v1_create(server.wl_display);
	wlr_fractional_scale_manager_v1_create(server.wl_display, 1);
	wlr_presentation_create(server.wl_display, server.backend, 2);
	wlr_screencopy_manager_v1_create(server.wl_display);
	taskbar_init(&server);

	server.output_layout = wlr_output_layout_create(server.wl_display);
	wlr_xdg_output_manager_v1_create(server.wl_display, server.output_layout);

	server.scene = wlr_scene_create();
	server.scene_layout =
		wlr_scene_attach_output_layout(server.scene, server.output_layout);
	struct wlr_scene_tree *root = &server.scene->tree;
	server.layer_background = wlr_scene_tree_create(root);
	server.layers[ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND] = wlr_scene_tree_create(root);
	server.layers[ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM] = wlr_scene_tree_create(root);
	server.layer_views = wlr_scene_tree_create(root);
	server.layers[ZWLR_LAYER_SHELL_V1_LAYER_TOP] = wlr_scene_tree_create(root);
	server.layer_fullscreen = wlr_scene_tree_create(root);
	server.layer_unmanaged = wlr_scene_tree_create(root);
	server.layers[ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY] = wlr_scene_tree_create(root);
	server.layer_overlay = wlr_scene_tree_create(root);
	server.layer_lock = wlr_scene_tree_create(root);
	layers_init(&server);
	static const float background[4] = { 0.13f, 0.15f, 0.18f, 1.0f };
	server.background =
		wlr_scene_rect_create(server.layer_background, 1, 1, background);
	outputs_init(&server);

	wl_list_init(&server.views);
	wl_list_init(&server.hidden);
	workspaces_init(&server);
	desktops_init(&server);
	session_init(&server);
	struct wl_event_loop *loop = wl_display_get_event_loop(server.wl_display);
	server.button_timer = wl_event_loop_add_timer(loop, button_held, &server);
	server.raise_timer = wl_event_loop_add_timer(loop, raise_timeout, &server);
	repeat.timer = wl_event_loop_add_timer(loop, repeat_again, &server);
	xdg_init(&server);

	server.cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(server.cursor, server.output_layout);
	/* XCURSOR_THEME and XCURSOR_SIZE, as everywhere else */
	const char *cursor_size = getenv("XCURSOR_SIZE");
	int size = cursor_size ? atoi(cursor_size) : 0;
	server.cursor_mgr = wlr_xcursor_manager_create(getenv("XCURSOR_THEME"),
		size > 0 && size <= 256 ? size : 24);
	server.cursor_mode = CURSOR_PASSTHROUGH;
	server.cursor_motion.notify = server_cursor_motion;
	wl_signal_add(&server.cursor->events.motion, &server.cursor_motion);
	server.cursor_motion_absolute.notify = server_cursor_motion_absolute;
	wl_signal_add(&server.cursor->events.motion_absolute,
		&server.cursor_motion_absolute);
	server.cursor_button.notify = server_cursor_button;
	wl_signal_add(&server.cursor->events.button, &server.cursor_button);
	server.cursor_axis.notify = server_cursor_axis;
	wl_signal_add(&server.cursor->events.axis, &server.cursor_axis);
	server.cursor_frame.notify = server_cursor_frame;
	wl_signal_add(&server.cursor->events.frame, &server.cursor_frame);

	struct wlr_cursor_shape_manager_v1 *cursor_shape =
		wlr_cursor_shape_manager_v1_create(server.wl_display, 1);
	server.request_set_shape.notify = seat_request_set_shape;
	wl_signal_add(&cursor_shape->events.request_set_shape,
		&server.request_set_shape);

	wl_list_init(&server.keyboards);
	wl_list_init(&server.pointers);
	server.new_input.notify = server_new_input;
	wl_signal_add(&server.backend->events.new_input, &server.new_input);
	server.seat = wlr_seat_create(server.wl_display, "seat0");
	server.request_cursor.notify = seat_request_cursor;
	wl_signal_add(&server.seat->events.request_set_cursor, &server.request_cursor);
	server.request_set_selection.notify = seat_request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection,
		&server.request_set_selection);
	server.request_set_primary_selection.notify = seat_request_set_primary_selection;
	wl_signal_add(&server.seat->events.request_set_primary_selection,
		&server.request_set_primary_selection);
	server.request_start_drag.notify = seat_request_start_drag;
	wl_signal_add(&server.seat->events.request_start_drag,
		&server.request_start_drag);
	server.start_drag.notify = seat_start_drag;
	wl_signal_add(&server.seat->events.start_drag, &server.start_drag);
	server_update_capabilities(&server);
	input_init(&server);
	ime_init(&server);
	xwayland_init(&server);

	struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard =
		wlr_virtual_keyboard_manager_v1_create(server.wl_display);
	server.new_virtual_keyboard.notify = server_new_virtual_keyboard;
	wl_signal_add(&virtual_keyboard->events.new_virtual_keyboard,
		&server.new_virtual_keyboard);
	struct wlr_virtual_pointer_manager_v1 *virtual_pointer =
		wlr_virtual_pointer_manager_v1_create(server.wl_display);
	server.new_virtual_pointer.notify = server_new_virtual_pointer;
	wl_signal_add(&virtual_pointer->events.new_virtual_pointer,
		&server.new_virtual_pointer);

	struct wl_event_source *quit = NULL;
	if (pipe(quit_pipe) == 0) {
		for (int i = 0; i < 2; ++i) {
			fcntl(quit_pipe[i], F_SETFD, FD_CLOEXEC);
			fcntl(quit_pipe[i], F_SETFL, O_NONBLOCK);
		}
		quit = wl_event_loop_add_fd(wl_display_get_event_loop(server.wl_display),
			quit_pipe[0], WL_EVENT_READABLE, handle_quit, &server);
		struct sigaction sa = { .sa_handler = quit_signal, .sa_flags = SA_RESTART };
		sigaction(SIGTERM, &sa, NULL);
		sigaction(SIGINT, &sa, NULL);
	}
	server.reload_signal = wl_event_loop_add_signal(
		wl_display_get_event_loop(server.wl_display), SIGHUP,
		handle_reload_signal, &server);
	server.dump_signal = wl_event_loop_add_signal(
		wl_display_get_event_loop(server.wl_display), SIGUSR1,
		handle_dump_signal, &server);

	if (test_input_init) {
		test_input_init(&server);
	}

	const char *socket = wl_display_add_socket_auto(server.wl_display);
	if (!socket) {
		wlr_backend_destroy(server.backend);
		return 1;
	}
	if (!wlr_backend_start(server.backend)) {
		wlr_backend_destroy(server.backend);
		wl_display_destroy(server.wl_display);
		return 1;
	}

	setenv("WAYLAND_DISPLAY", socket, true);
	setenv("XDG_CURRENT_DESKTOP", "wm2tj", true);
	setenv("XDG_SESSION_TYPE", "wayland", true);
	if (startup_cmd) {
		spawn(startup_cmd);
	}
	/* the tests read both names from this line */
	wlr_log(WLR_INFO, "Running wm2tj-wl on WAYLAND_DISPLAY=%s DISPLAY=%s", socket,
		server.xwayland ? server.xwayland->display_name : "");
	wl_display_run(server.wl_display);

	if (quit) {
		wl_event_source_remove(quit);
	}
	xwayland_finish(&server);
	wl_display_destroy_clients(server.wl_display);

	session_finish(&server);
	desktops_finish(&server);
	input_finish(&server);
	outputs_finish(&server);
	wl_event_source_remove(server.button_timer);
	wl_event_source_remove(server.raise_timer);
	wl_event_source_remove(repeat.timer);
	ime_finish(&server);
	xdg_finish(&server);
	wl_list_remove(&server.new_layer_surface.link);
	wl_list_remove(&server.cursor_motion.link);
	wl_list_remove(&server.cursor_motion_absolute.link);
	wl_list_remove(&server.cursor_button.link);
	wl_list_remove(&server.cursor_axis.link);
	wl_list_remove(&server.cursor_frame.link);
	wl_list_remove(&server.request_set_shape.link);
	wl_list_remove(&server.new_input.link);
	wl_list_remove(&server.new_virtual_keyboard.link);
	wl_list_remove(&server.new_virtual_pointer.link);
	wl_list_remove(&server.request_cursor.link);
	wl_list_remove(&server.request_set_selection.link);
	wl_list_remove(&server.request_set_primary_selection.link);
	wl_list_remove(&server.request_start_drag.link);
	wl_list_remove(&server.start_drag.link);

	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_xcursor_manager_destroy(server.cursor_mgr);
	wlr_cursor_destroy(server.cursor);
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	wl_display_destroy(server.wl_display);
	return 0;
}
