/*
 * Input methods (fcitx5, IBus): the compositor sits between the program
 * being typed into (text-input-v3) and the input method (input-method-v2)
 * and passes each side's news on to the other.
 *
 *   program  -- enable, surrounding text, cursor box -->  input method
 *   program  <-- preedit, commit, delete --------------  input method
 *
 * While an input method holds the keyboard grab every key goes to it first;
 * what it does not use comes back through its own virtual keyboard, and
 * those keys go straight to the program.
 */
#include <stdlib.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_input_method_v2.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_xdg_shell.h>

#include "wm2tj-wl.h"

struct ime {
	struct server *server;
	struct wlr_input_method_v2 *input_method;       /* one at a time */
	struct wl_list text_inputs;
	struct wl_list popups;

	struct wl_listener new_text_input;
	struct wl_listener new_input_method;
	struct wl_listener keyboard_focus_change;

	struct wl_listener im_commit;
	struct wl_listener im_grab_keyboard;
	struct wl_listener im_new_popup;
	struct wl_listener im_destroy;
	struct wl_listener grab_destroy;
	bool menu;                      /* it types into the menu's search row */
};

struct text_input {
	struct wl_list link;
	struct ime *ime;
	struct wlr_text_input_v3 *wlr;
	struct wl_listener enable;
	struct wl_listener commit;
	struct wl_listener disable;
	struct wl_listener destroy;
};

struct im_popup {
	struct wl_list link;
	struct ime *ime;
	struct wlr_input_popup_surface_v2 *wlr;
	struct wlr_scene_tree *tree;
	struct wl_listener commit;
	struct wl_listener destroy;
};

/* the text input being typed into: it has the focus and asked for input */
static struct text_input *active_text_input(struct ime *ime) {
	struct text_input *ti;
	wl_list_for_each(ti, &ime->text_inputs, link) {
		if (ti->wlr->focused_surface && ti->wlr->current_enabled) {
			return ti;
		}
	}
	return NULL;
}

/* where a surface's top left corner is on the layout */
static bool surface_origin(struct wlr_surface *surface, int *lx, int *ly) {
	struct wlr_xdg_toplevel *toplevel =
		wlr_xdg_toplevel_try_from_wlr_surface(surface);
	if (toplevel && toplevel->base->data) {
		struct wlr_scene_tree *tree = toplevel->base->data;
		wlr_scene_node_coords(&tree->node, lx, ly);
		*lx -= toplevel->base->geometry.x;
		*ly -= toplevel->base->geometry.y;
		return true;
	}
	struct wlr_layer_surface_v1 *layer =
		wlr_layer_surface_v1_try_from_wlr_surface(surface);
	if (layer && layer->data) {
		wlr_scene_node_coords(&layer_scene_tree(layer->data)->node, lx, ly);
		return true;
	}
	return false;
}

/* the candidate window goes under the text cursor, or over it at the
 * bottom of the screen */
static void place_popups(struct ime *ime) {
	struct server *server = ime->server;
	struct text_input *ti = active_text_input(ime);
	int sx = 0, sy = 0;
	struct wlr_box at = { 0 };
	bool known;
	if (ime->menu) {
		known = menu_cursor_box(server, &at);
	} else if ((known = ti && surface_origin(ti->wlr->focused_surface, &sx, &sy))) {
		if (ti->wlr->current.features & WLR_TEXT_INPUT_V3_FEATURE_CURSOR_RECTANGLE) {
			at = ti->wlr->current.cursor_rectangle;
		}
		at.x += sx;
		at.y += sy;
	}

	struct im_popup *popup;
	wl_list_for_each(popup, &ime->popups, link) {
		if (!known) {
			wlr_scene_node_set_enabled(&popup->tree->node, false);
			continue;
		}
		struct wlr_box cursor = at;

		int w = popup->wlr->surface->current.width;
		int h = popup->wlr->surface->current.height;
		int x = cursor.x, y = cursor.y + cursor.height;
		struct output *output = output_at(server, cursor.x, cursor.y);
		if (output) {
			struct wlr_box mon;
			wlr_output_layout_get_box(server->output_layout,
				output->wlr_output, &mon);
			if (y + h > mon.y + mon.height) {
				y = cursor.y - h;
			}
			if (x + w > mon.x + mon.width) {
				x = mon.x + mon.width - w;
			}
			if (x < mon.x) {
				x = mon.x;
			}
			if (y < mon.y) {
				y = mon.y;
			}
		}
		wlr_scene_node_set_position(&popup->tree->node, x, y);
		wlr_scene_node_set_enabled(&popup->tree->node, true);
		wlr_scene_node_raise_to_top(&popup->tree->node);

		/* the cursor box as seen from the popup */
		struct wlr_box box = { cursor.x - x, cursor.y - y, cursor.width, cursor.height };
		wlr_input_popup_surface_v2_send_text_input_rectangle(popup->wlr, &box);
	}
}

/* ---- program to input method ------------------------------------------- */

static void send_state(struct text_input *ti) {
	struct wlr_input_method_v2 *im = ti->ime->input_method;
	if (!im) {
		return;
	}
	const struct wlr_text_input_v3_state *state = &ti->wlr->current;
	if (ti->wlr->active_features & WLR_TEXT_INPUT_V3_FEATURE_SURROUNDING_TEXT) {
		wlr_input_method_v2_send_surrounding_text(im,
			state->surrounding.text ? state->surrounding.text : "",
			state->surrounding.cursor, state->surrounding.anchor);
	}
	wlr_input_method_v2_send_text_change_cause(im, state->text_change_cause);
	if (ti->wlr->active_features & WLR_TEXT_INPUT_V3_FEATURE_CONTENT_TYPE) {
		wlr_input_method_v2_send_content_type(im, state->content_type.hint,
			state->content_type.purpose);
	}
	wlr_input_method_v2_send_done(im);
	place_popups(ti->ime);
}

static void deactivate(struct ime *ime) {
	if (ime->input_method && !ime->menu) {
		wlr_input_method_v2_send_deactivate(ime->input_method);
		wlr_input_method_v2_send_done(ime->input_method);
	}
	place_popups(ime);
}

static void text_input_enable(struct wl_listener *listener, void *data) {
	struct text_input *ti = wl_container_of(listener, ti, enable);
	if (ti->ime->input_method && !ti->ime->menu) {
		wlr_input_method_v2_send_activate(ti->ime->input_method);
		send_state(ti);
	}
}

static void text_input_commit(struct wl_listener *listener, void *data) {
	struct text_input *ti = wl_container_of(listener, ti, commit);
	if (ti->wlr->current_enabled && !ti->ime->menu) {
		send_state(ti);
	}
}

static void text_input_disable(struct wl_listener *listener, void *data) {
	struct text_input *ti = wl_container_of(listener, ti, disable);
	if (ti->wlr->focused_surface) {
		deactivate(ti->ime);
	}
}

static void text_input_destroy(struct wl_listener *listener, void *data) {
	struct text_input *ti = wl_container_of(listener, ti, destroy);
	struct ime *ime = ti->ime;
	bool was_active = ti->wlr->focused_surface && ti->wlr->current_enabled;
	wl_list_remove(&ti->enable.link);
	wl_list_remove(&ti->commit.link);
	wl_list_remove(&ti->disable.link);
	wl_list_remove(&ti->destroy.link);
	wl_list_remove(&ti->link);
	free(ti);
	if (was_active) {
		deactivate(ime);
	}
}

static void handle_new_text_input(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, new_text_input);
	struct wlr_text_input_v3 *wlr = data;

	struct text_input *ti = calloc(1, sizeof(*ti));
	ti->ime = ime;
	ti->wlr = wlr;
	ti->enable.notify = text_input_enable;
	wl_signal_add(&wlr->events.enable, &ti->enable);
	ti->commit.notify = text_input_commit;
	wl_signal_add(&wlr->events.commit, &ti->commit);
	ti->disable.notify = text_input_disable;
	wl_signal_add(&wlr->events.disable, &ti->disable);
	ti->destroy.notify = text_input_destroy;
	wl_signal_add(&wlr->events.destroy, &ti->destroy);
	wl_list_insert(&ime->text_inputs, &ti->link);

	/* made by the program that already has the keyboard */
	struct wlr_surface *focused = ime->server->seat->keyboard_state.focused_surface;
	if (focused && wl_resource_get_client(focused->resource) ==
			wl_resource_get_client(wlr->resource)) {
		wlr_text_input_v3_send_enter(wlr, focused);
	}
}

/* the keyboard went to another surface: its text inputs come into play,
 * the old ones go out */
static void handle_keyboard_focus_change(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, keyboard_focus_change);
	struct wlr_seat_keyboard_focus_change_event *event = data;
	struct wlr_surface *surface = event->new_surface;

	struct text_input *ti;
	wl_list_for_each(ti, &ime->text_inputs, link) {
		if (ti->wlr->focused_surface && ti->wlr->focused_surface != surface) {
			if (ti->wlr->current_enabled) {
				deactivate(ime);
			}
			wlr_text_input_v3_send_leave(ti->wlr);
		}
		if (surface && !ti->wlr->focused_surface &&
				wl_resource_get_client(surface->resource) ==
				wl_resource_get_client(ti->wlr->resource)) {
			wlr_text_input_v3_send_enter(ti->wlr, surface);
		}
	}
}

/* ---- input method to program ------------------------------------------- */

static void im_commit(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, im_commit);
	struct wlr_input_method_v2 *im = ime->input_method;
	if (ime->menu) {
		if (im->current.commit_text && *im->current.commit_text) {
			menu_text(ime->server, im->current.commit_text);
		}
		menu_preedit(ime->server,
			im->current.preedit.text ? im->current.preedit.text : "");
		place_popups(ime);
		return;
	}
	struct text_input *ti = active_text_input(ime);
	if (!ti) {
		return;
	}
	/* what is not sent is cleared by the "done": no preedit means none */
	if (im->current.preedit.text) {
		wlr_text_input_v3_send_preedit_string(ti->wlr, im->current.preedit.text,
			im->current.preedit.cursor_begin, im->current.preedit.cursor_end);
	}
	if (im->current.commit_text) {
		wlr_text_input_v3_send_commit_string(ti->wlr, im->current.commit_text);
	}
	if (im->current.delete.before_length || im->current.delete.after_length) {
		wlr_text_input_v3_send_delete_surrounding_text(ti->wlr,
			im->current.delete.before_length, im->current.delete.after_length);
	}
	wlr_text_input_v3_send_done(ti->wlr);
}

static void grab_destroy(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, grab_destroy);
	struct wlr_input_method_keyboard_grab_v2 *grab = data;
	wl_list_remove(&ime->grab_destroy.link);
	wl_list_init(&ime->grab_destroy.link);
	if (grab->keyboard) {
		/* the program missed the modifiers while the grab had them */
		wlr_seat_keyboard_notify_modifiers(ime->server->seat,
			&grab->keyboard->modifiers);
	}
}

static void im_grab_keyboard(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, im_grab_keyboard);
	struct wlr_input_method_keyboard_grab_v2 *grab = data;
	wlr_input_method_keyboard_grab_v2_set_keyboard(grab,
		wlr_seat_get_keyboard(ime->server->seat));
	wl_list_remove(&ime->grab_destroy.link);
	ime->grab_destroy.notify = grab_destroy;
	wl_signal_add(&grab->events.destroy, &ime->grab_destroy);
}

static void popup_commit(struct wl_listener *listener, void *data) {
	struct im_popup *popup = wl_container_of(listener, popup, commit);
	place_popups(popup->ime);
}

static void popup_destroy(struct wl_listener *listener, void *data) {
	struct im_popup *popup = wl_container_of(listener, popup, destroy);
	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->destroy.link);
	wl_list_remove(&popup->link);
	wlr_scene_node_destroy(&popup->tree->node);
	free(popup);
}

static void im_new_popup(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, im_new_popup);
	struct wlr_input_popup_surface_v2 *wlr = data;

	struct im_popup *popup = calloc(1, sizeof(*popup));
	popup->ime = ime;
	popup->wlr = wlr;
	popup->tree = wlr_scene_subsurface_tree_create(
		ime->server->layer_overlay, wlr->surface);
	popup->commit.notify = popup_commit;
	wl_signal_add(&wlr->surface->events.commit, &popup->commit);
	popup->destroy.notify = popup_destroy;
	wl_signal_add(&wlr->events.destroy, &popup->destroy);
	wl_list_insert(&ime->popups, &popup->link);
	place_popups(ime);
}

static void im_destroy(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, im_destroy);
	wl_list_remove(&ime->im_commit.link);
	wl_list_remove(&ime->im_grab_keyboard.link);
	wl_list_remove(&ime->im_new_popup.link);
	wl_list_remove(&ime->im_destroy.link);
	ime->input_method = NULL;
}

static void start_menu(struct ime *ime) {
	struct wlr_input_method_v2 *im = ime->input_method;
	wlr_input_method_v2_send_activate(im);
	wlr_input_method_v2_send_surrounding_text(im, "", 0, 0);
	wlr_input_method_v2_send_content_type(im, 0, 0);        /* plain text */
	wlr_input_method_v2_send_done(im);
}

/* The menu is not a program with a text input of its own: while its search
 * row is there the input method is switched on for it directly. */
void ime_menu(struct server *server, bool on) {
	struct ime *ime = server->ime;
	if (ime->menu == on) {
		return;
	}
	ime->menu = on;
	if (!ime->input_method) {
		return;
	}
	if (on) {
		start_menu(ime);
	} else {
		deactivate(ime);
	}
}

static void handle_new_input_method(struct wl_listener *listener, void *data) {
	struct ime *ime = wl_container_of(listener, ime, new_input_method);
	struct wlr_input_method_v2 *im = data;

	if (ime->input_method) {
		wlr_input_method_v2_send_unavailable(im);       /* one is enough */
		return;
	}
	ime->input_method = im;
	ime->im_commit.notify = im_commit;
	wl_signal_add(&im->events.commit, &ime->im_commit);
	ime->im_grab_keyboard.notify = im_grab_keyboard;
	wl_signal_add(&im->events.grab_keyboard, &ime->im_grab_keyboard);
	ime->im_new_popup.notify = im_new_popup;
	wl_signal_add(&im->events.new_popup_surface, &ime->im_new_popup);
	ime->im_destroy.notify = im_destroy;
	wl_signal_add(&im->events.destroy, &ime->im_destroy);

	if (ime->menu) {
		start_menu(ime);
		return;
	}
	/* it started after the program asked for input */
	struct text_input *ti = active_text_input(ime);
	if (ti) {
		wlr_input_method_v2_send_activate(im);
		send_state(ti);
	}
}

/* ---- keys -------------------------------------------------------------- */

static struct wlr_input_method_keyboard_grab_v2 *grab_for(struct server *server,
		struct wlr_keyboard *keyboard) {
	struct ime *ime = server->ime;
	if (!ime->input_method || !ime->input_method->keyboard_grab) {
		return NULL;
	}
	struct wlr_input_method_keyboard_grab_v2 *grab = ime->input_method->keyboard_grab;
	/* what the input method types itself is for the program */
	struct wlr_virtual_keyboard_v1 *virtual =
		wlr_input_device_get_virtual_keyboard(&keyboard->base);
	if (virtual && wl_resource_get_client(virtual->resource) ==
			wl_resource_get_client(grab->resource)) {
		return NULL;
	}
	return grab;
}

bool ime_handle_key(struct server *server, struct wlr_keyboard *keyboard,
		uint32_t time, uint32_t key, uint32_t state) {
	struct wlr_input_method_keyboard_grab_v2 *grab = grab_for(server, keyboard);
	if (!grab) {
		return false;
	}
	wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard);
	wlr_input_method_keyboard_grab_v2_send_key(grab, time, key, state);
	return true;
}

bool ime_handle_modifiers(struct server *server, struct wlr_keyboard *keyboard) {
	struct wlr_input_method_keyboard_grab_v2 *grab = grab_for(server, keyboard);
	if (!grab) {
		return false;
	}
	wlr_input_method_keyboard_grab_v2_set_keyboard(grab, keyboard);
	wlr_input_method_keyboard_grab_v2_send_modifiers(grab, &keyboard->modifiers);
	return true;
}

bool ime_owns_keyboard(struct server *server, struct wlr_keyboard *keyboard) {
	struct wlr_input_method_v2 *im = server->ime->input_method;
	struct wlr_virtual_keyboard_v1 *virtual =
		wlr_input_device_get_virtual_keyboard(&keyboard->base);
	return im && virtual && wl_resource_get_client(virtual->resource) ==
		wl_resource_get_client(im->resource);
}

/* for the tests: is an input method there, and is it being typed into */
void ime_dump(struct server *server, FILE *f) {
	struct ime *ime = server->ime;
	struct wlr_input_method_v2 *im = ime->input_method;
	fprintf(f, "ime input_method=%d grab=%d text_inputs=%d active=%d popups=%d\n",
		im != NULL, im && im->keyboard_grab, wl_list_length(&ime->text_inputs),
		ime->menu || active_text_input(ime) != NULL, wl_list_length(&ime->popups));
}

void ime_finish(struct server *server) {
	struct ime *ime = server->ime;
	wl_list_remove(&ime->new_text_input.link);
	wl_list_remove(&ime->new_input_method.link);
	wl_list_remove(&ime->keyboard_focus_change.link);
}

void ime_init(struct server *server) {
	struct ime *ime = calloc(1, sizeof(*ime));
	ime->server = server;
	server->ime = ime;
	wl_list_init(&ime->text_inputs);
	wl_list_init(&ime->popups);
	wl_list_init(&ime->grab_destroy.link);

	struct wlr_text_input_manager_v3 *text_input =
		wlr_text_input_manager_v3_create(server->wl_display);
	ime->new_text_input.notify = handle_new_text_input;
	wl_signal_add(&text_input->events.text_input, &ime->new_text_input);

	struct wlr_input_method_manager_v2 *input_method =
		wlr_input_method_manager_v2_create(server->wl_display);
	ime->new_input_method.notify = handle_new_input_method;
	wl_signal_add(&input_method->events.input_method, &ime->new_input_method);

	ime->keyboard_focus_change.notify = handle_keyboard_focus_change;
	wl_signal_add(&server->seat->keyboard_state.events.focus_change,
		&ime->keyboard_focus_change);
}
