/*
 * Monitors: setting them up (the "output" lines of ~/.wm2rc, wlr-randr and
 * kanshi through wlr-output-management), switching them off and on again
 * (wlr-output-power-management, for swayidle), and drawing.
 */
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <wlr/backend.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>
#include <wlr/types/wlr_output_power_management_v1.h>

#include "wm2tj-wl.h"

static struct {
	struct server *server;
	struct wlr_output_manager_v1 *manager;
	struct wl_listener apply, test;
	struct wlr_output_power_manager_v1 *power;
	struct wl_listener set_power;
	int64_t off_since;              /* ms, when a screen was switched off */
	bool busy;                      /* several changes: tell the world once */
} out;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool in_layout(struct output *output) {
	return wlr_output_layout_get(output->server->output_layout,
		output->wlr_output) != NULL;
}

/* ---- telling the clients ----------------------------------------------- */

/* what wlr-randr and kanshi see */
static void publish(struct server *server) {
	if (!out.manager || out.busy) {
		return;
	}
	struct wlr_output_configuration_v1 *conf = wlr_output_configuration_v1_create();
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct wlr_output_configuration_head_v1 *head =
			wlr_output_configuration_head_v1_create(conf, output->wlr_output);
		struct wlr_output_layout_output *l =
			wlr_output_layout_get(server->output_layout, output->wlr_output);
		/* a screen that is only dark is still part of the desktop */
		head->state.enabled = l != NULL;
		if (l) {
			head->state.x = l->x;
			head->state.y = l->y;
		}
	}
	wlr_output_manager_v1_set_configuration(out.manager, conf);
}

/* the frames and the menu are drawn for the finest monitor */
static void update_scale(struct server *server) {
	double scale = 1;
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (in_layout(output) && output->wlr_output->scale > scale) {
			scale = output->wlr_output->scale;
		}
	}
	if (!deco_set_scale(scale)) {
		return;
	}
	struct view *view;
	wl_list_for_each(view, &server->views, link) {
		deco_redraw(view);
	}
	wl_list_for_each(view, &server->hidden, link) {
		deco_redraw(view);
	}
}

static void layout_changed(struct server *server) {
	if (out.busy) {
		return;
	}
	struct wlr_box box;
	wlr_output_layout_get_box(server->output_layout, NULL, &box);
	wlr_scene_node_set_position(&server->background->node, box.x, box.y);
	wlr_scene_rect_set_size(server->background, box.width, box.height);

	menu_close(server);             /* it was laid out for the old screen */
	update_scale(server);
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (in_layout(output)) {
			layers_arrange(output);
		}
	}
	session_outputs_changed(server);
	xwayland_update_workarea(server);
	/* a window left where there is no monitor any more is brought back */
	server_usable_changed(server);
	publish(server);
}

static void handle_layout_change(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, layout_change);
	layout_changed(server);
}

/* ---- setting up -------------------------------------------------------- */

static const struct output_config *config_for(struct wlr_output *o) {
	char desc[512];
	snprintf(desc, sizeof(desc), "%s %s %s", o->make ? o->make : "Unknown",
		o->model ? o->model : "Unknown", o->serial ? o->serial : "Unknown");
	const struct output_config *found = NULL;
	for (int i = 0; i < config.output_count; ++i) {
		const struct output_config *c = &config.outputs[i];
		if (!strcmp(c->name, o->name) || !strcasecmp(c->name, desc)) {
			found = c;              /* the last line wins */
		}
	}
	return found;
}

static struct wlr_output_mode *find_mode(struct wlr_output *o, int w, int h,
		double hz) {
	struct wlr_output_mode *mode, *best = NULL;
	wl_list_for_each(mode, &o->modes, link) {
		if (mode->width != w || mode->height != h) {
			continue;
		}
		if (hz > 0) {
			if (abs(mode->refresh - (int)(hz * 1000)) < 500) {
				return mode;
			}
		} else if (!best || mode->preferred || mode->refresh > best->refresh) {
			best = mode;
			if (mode->preferred) {
				return mode;
			}
		}
	}
	return hz > 0 ? NULL : best;
}

/* the mode, scale and rotation a config line asks for */
static void fill_state(struct wlr_output *o, const struct output_config *c,
		struct wlr_output_state *state, bool first) {
	wlr_output_state_set_enabled(state, true);
	struct wlr_output_mode *mode = NULL;
	if (c && c->width > 0) {
		mode = find_mode(o, c->width, c->height, c->refresh);
		if (!mode && wl_list_empty(&o->modes)) {
			wlr_output_state_set_custom_mode(state, c->width, c->height,
				(int)(c->refresh * 1000));
		} else if (!mode) {
			wlr_log(WLR_ERROR, "%s has no mode %dx%d@%g", o->name,
				c->width, c->height, c->refresh);
		}
	}
	if (!mode && first) {
		mode = wlr_output_preferred_mode(o);
	}
	if (mode) {
		wlr_output_state_set_mode(state, mode);
	}
	if (c && c->scale > 0) {
		wlr_output_state_set_scale(state, c->scale);
	}
	if (c && c->transform >= 0) {
		wlr_output_state_set_transform(state, c->transform);
	}
}

static void add_to_layout(struct output *output, const struct output_config *c) {
	struct server *server = output->server;
	struct wlr_output_layout_output *l = c && c->have_pos ?
		wlr_output_layout_add(server->output_layout, output->wlr_output, c->x, c->y) :
		wlr_output_layout_add_auto(server->output_layout, output->wlr_output);
	struct wlr_scene_output *scene_output =
		wlr_scene_get_scene_output(server->scene, output->wlr_output);
	if (!scene_output) {
		scene_output = wlr_scene_output_create(server->scene, output->wlr_output);
		wlr_scene_output_layout_add_output(server->scene_layout, l, scene_output);
	}
}

/* off for good: its bars go, its windows move over */
static void take_out(struct output *output) {
	struct server *server = output->server;
	if (!in_layout(output)) {
		return;
	}
	layers_output_destroyed(output);
	output->usable = (struct wlr_box){ 0 };
	output->powered_off = false;
	/* the scene output goes with the layout output */
	wlr_output_layout_remove(server->output_layout, output->wlr_output);
}

static bool commit_state(struct wlr_output *o, struct wlr_output_state *state) {
	bool ok = wlr_output_commit_state(o, state);
	wlr_output_state_finish(state);
	return ok;
}

static bool switch_off(struct output *output) {
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, false);
	return commit_state(output->wlr_output, &state);
}

/* ---- wlr-output-management --------------------------------------------- */

/* one screen at a time: wlr_output_commit_state() sees to the buffer a mode
 * change needs */
static bool try_head(const struct wlr_output_configuration_head_v1 *head,
		bool test_only) {
	struct wlr_output *o = head->state.output;
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_head_v1_state_apply(&head->state, &state);
	bool ok = test_only ? wlr_output_test_state(o, &state) :
		wlr_output_commit_state(o, &state);
	wlr_output_state_finish(&state);
	return ok;
}

static bool try_config(struct server *server,
		struct wlr_output_configuration_v1 *conf, bool test_only) {
	struct wlr_output_configuration_head_v1 *head;
	/* at least one screen has to stay on */
	bool any = false, ok = true;
	wl_list_for_each(head, &conf->heads, link) {
		any = any || head->state.enabled;
		ok = ok && try_head(head, true);
	}
	if (!any || !ok || test_only) {
		return any && ok;
	}

	out.busy = true;
	/* off first: it may free what the others need */
	for (int on = 0; on < 2; ++on) {
		wl_list_for_each(head, &conf->heads, link) {
			struct output *output = head->state.output->data;
			if (!output || head->state.enabled != (on == 1)) {
				continue;
			}
			if (!on) {
				take_out(output);
				ok = try_head(head, false) && ok;
				continue;
			}
			if (!try_head(head, false)) {
				ok = false;
				continue;
			}
			struct output_config at = { .have_pos = true,
				.x = head->state.x, .y = head->state.y };
			/* switched on without a word about where: that reads as 0,0,
			 * which is on top of another screen.  Beside them, then. */
			if (!in_layout(output) && !at.x && !at.y &&
					wlr_output_layout_output_at(server->output_layout, 0, 0)) {
				at.have_pos = false;
			}
			output->powered_off = false;
			add_to_layout(output, &at);
		}
	}
	out.busy = false;
	layout_changed(server);
	return ok;
}

static void answer(struct wlr_output_configuration_v1 *conf, bool ok) {
	if (ok) {
		wlr_output_configuration_v1_send_succeeded(conf);
	} else {
		wlr_output_configuration_v1_send_failed(conf);
	}
	wlr_output_configuration_v1_destroy(conf);
}

static void handle_apply(struct wl_listener *listener, void *data) {
	answer(data, try_config(out.server, data, false));
}

static void handle_test(struct wl_listener *listener, void *data) {
	answer(data, try_config(out.server, data, true));
}

/* ---- switching screens off and on -------------------------------------- */

static void set_power(struct output *output, bool on) {
	struct wlr_output *o = output->wlr_output;
	if (!in_layout(output) || o->enabled == on) {
		return;
	}
	bool ok;
	if (on) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state, true);
		if (!o->current_mode && !wl_list_empty(&o->modes)) {
			wlr_output_state_set_mode(&state, wlr_output_preferred_mode(o));
		}
		ok = commit_state(o, &state);
	} else {
		ok = switch_off(output);
	}
	if (!ok) {
		wlr_log(WLR_ERROR, "%s: could not switch %s", o->name, on ? "on" : "off");
		return;
	}
	output->powered_off = !on;
	if (on) {
		wlr_output_schedule_frame(o);
	} else {
		out.off_since = now_ms();
	}
	session_outputs_changed(output->server);
}

static void handle_set_power(struct wl_listener *listener, void *data) {
	struct wlr_output_power_v1_set_mode_event *event = data;
	if (event->output->data) {
		set_power(event->output->data, event->mode == ZWLR_OUTPUT_POWER_V1_MODE_ON);
	}
}

/*
 * Whatever switched the screens off is meant to switch them on again, but if
 * it has died that leaves a black machine.  So a key or the pointer does it
 * too; not within the first second, which is somebody letting go of the key
 * that switched them off.
 */
void outputs_wake(struct server *server) {
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (output->powered_off && now_ms() - out.off_since > 1000) {
			set_power(output, true);
		}
	}
}

/* ---- an output's life -------------------------------------------------- */

static void output_frame(struct wl_listener *listener, void *data) {
	struct output *output = wl_container_of(listener, output, frame);
	struct wlr_scene_output *scene_output = wlr_scene_get_scene_output(
		output->server->scene, output->wlr_output);
	if (!scene_output) {
		return;
	}
	if (wlr_scene_output_commit(scene_output, NULL)) {
		session_output_drawn(output);
	}

	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(scene_output, &now);
}

static void output_request_state(struct wl_listener *listener, void *data) {
	struct output *output = wl_container_of(listener, output, request_state);
	const struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(output->wlr_output, event->state);
}

static void output_bind(struct wl_listener *listener, void *data) {
	struct output *output = wl_container_of(listener, output, bind);
	struct wlr_output_event_bind *event = data;
	workspaces_output_bound(output->server, event->output, event->resource);
}

static void output_destroy(struct wl_listener *listener, void *data) {
	struct output *output = wl_container_of(listener, output, destroy);
	struct server *server = output->server;
	layers_output_destroyed(output);
	output->wlr_output->data = NULL;
	wl_list_remove(&output->frame.link);
	wl_list_remove(&output->bind.link);
	wl_list_remove(&output->request_state.link);
	wl_list_remove(&output->destroy.link);
	wl_list_remove(&output->link);
	free(output);
	session_outputs_changed(server);
}

static void handle_new_output(struct wl_listener *listener, void *data) {
	struct server *server = wl_container_of(listener, server, new_output);
	struct wlr_output *wlr_output = data;

	wlr_output_init_render(wlr_output, server->allocator, server->renderer);

	struct output *output = calloc(1, sizeof(*output));
	output->wlr_output = wlr_output;
	output->server = server;
	wlr_output->data = output;
	output->frame.notify = output_frame;
	wl_signal_add(&wlr_output->events.frame, &output->frame);
	output->bind.notify = output_bind;
	wl_signal_add(&wlr_output->events.bind, &output->bind);
	output->request_state.notify = output_request_state;
	wl_signal_add(&wlr_output->events.request_state, &output->request_state);
	output->destroy.notify = output_destroy;
	wl_signal_add(&wlr_output->events.destroy, &output->destroy);
	wl_list_insert(&server->outputs, &output->link);

	const struct output_config *c = config_for(wlr_output);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (c && c->off) {
		wlr_output_state_finish(&state);
		publish(server);
		return;
	}
	fill_state(wlr_output, c, &state, true);
	if (!commit_state(wlr_output, &state) && c) {
		/* a line that does not fit this monitor: as if it were not there */
		wlr_log(WLR_ERROR, "%s: its output line does not work, using the "
			"preferred mode", wlr_output->name);
		wlr_output_state_init(&state);
		fill_state(wlr_output, NULL, &state, true);
		commit_state(wlr_output, &state);
	}
	add_to_layout(output, c);
}

/* SIGHUP: the output lines again.  Monitors without a line stay as they
 * are (kanshi or wlr-randr may have placed them). */
void outputs_reload(struct server *server) {
	struct output *output;
	int on = 0;
	wl_list_for_each(output, &server->outputs, link) {
		const struct output_config *c = config_for(output->wlr_output);
		on += c ? !c->off : in_layout(output);
	}
	out.busy = true;
	wl_list_for_each(output, &server->outputs, link) {
		const struct output_config *c = config_for(output->wlr_output);
		if (!c) {
			continue;
		}
		if (c->off) {
			if (on > 0 && in_layout(output)) {
				take_out(output);
				switch_off(output);
			}
			continue;
		}
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		fill_state(output->wlr_output, c, &state, !output->wlr_output->enabled);
		if (commit_state(output->wlr_output, &state) &&
				(c->have_pos || !in_layout(output))) {
			output->powered_off = false;
			add_to_layout(output, c);
		}
	}
	out.busy = false;
	layout_changed(server);
}

void outputs_dump(struct server *server, FILE *f) {
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct wlr_box box = { 0 };
		wlr_output_layout_get_box(server->output_layout, output->wlr_output, &box);
		fprintf(f, "output name=%s x=%d y=%d w=%d h=%d scale=%g on=%d in_layout=%d "
			"usable=%d,%d,%d,%d\n", output->wlr_output->name,
			box.x, box.y, box.width, box.height, output->wlr_output->scale,
			output->wlr_output->enabled, in_layout(output),
			output->usable.x, output->usable.y,
			output->usable.width, output->usable.height);
	}
}

void outputs_init(struct server *server) {
	out.server = server;
	wl_list_init(&server->outputs);
	server->new_output.notify = handle_new_output;
	wl_signal_add(&server->backend->events.new_output, &server->new_output);
	server->layout_change.notify = handle_layout_change;
	wl_signal_add(&server->output_layout->events.change, &server->layout_change);

	out.manager = wlr_output_manager_v1_create(server->wl_display);
	out.apply.notify = handle_apply;
	wl_signal_add(&out.manager->events.apply, &out.apply);
	out.test.notify = handle_test;
	wl_signal_add(&out.manager->events.test, &out.test);

	out.power = wlr_output_power_manager_v1_create(server->wl_display);
	out.set_power.notify = handle_set_power;
	wl_signal_add(&out.power->events.set_mode, &out.set_power);
}

void outputs_finish(struct server *server) {
	wl_list_remove(&server->new_output.link);
	wl_list_remove(&server->layout_change.link);
	wl_list_remove(&out.apply.link);
	wl_list_remove(&out.test.link);
	wl_list_remove(&out.set_power.link);
	out.manager = NULL;
}
