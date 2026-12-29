/*
 * Input that is not a mouse or a keyboard: touchpad gestures, touch screens
 * and pens.
 *
 * A client that knows touch or tablets gets the real thing.  Everywhere else
 * (the frames, the background, the menu, programs that only know a mouse) a
 * finger or a pen plays the left button.  A finger held still on the
 * background is the right button, which opens the menu.
 */
#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_tablet_tool.h>
#include <wlr/types/wlr_tablet_v2.h>
#include <wlr/types/wlr_touch.h>

#include "wm2tj-wl.h"

#define SWIPE_MIN 40            /* how far across, as wm2-swipe */
#define HOLD_TIME 500           /* ms: a finger held still */
#define HOLD_SLOP 12
#define TOUCH_MAX 16

struct tablet {
	struct wlr_tablet_v2_tablet *v2;
	struct wl_listener destroy;
};

struct tool {
	struct wl_list link;
	struct wlr_tablet_v2_tablet_tool *v2;
	double tilt_x, tilt_y;
	double origin_x, origin_y;      /* of the surface it is down on */
	bool emulating;                 /* down as the left button */
	struct wl_listener set_cursor;
	struct wl_listener destroy;
};

static struct {
	struct server *server;

	struct wlr_pointer_gestures_v1 *gestures;
	struct wl_listener swipe_begin, swipe_update, swipe_end;
	struct wl_listener pinch_begin, pinch_update, pinch_end;
	struct wl_listener hold_begin, hold_end;
	bool swiping;                   /* this swipe is ours */
	double swipe_x, swipe_y;

	struct wl_listener touch_down, touch_up, touch_motion, touch_cancel,
		touch_frame;
	struct { bool used; int32_t id; double ox, oy; } points[TOUCH_MAX];
	/* the finger that plays the pointer */
	struct {
		bool active, pressed, waiting, spent;
		int32_t id;
		double x, y;
		struct wl_event_source *hold;
	} finger;

	struct wlr_tablet_manager_v2 *tablets;
	struct wl_listener tool_axis, tool_proximity, tool_tip, tool_button;
	struct wl_list tools;
} in;

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- gestures ---------------------------------------------------------- */

/* what wm2-swipe does under X11: three fingers across, one desktop on */
static void swipe_begin(struct wl_listener *listener, void *data) {
	struct wlr_pointer_swipe_begin_event *event = data;
	struct server *server = in.server;
	session_activity(server);
	in.swiping = config.swipe_fingers > 0 &&
		(int)event->fingers == config.swipe_fingers &&
		server->desktop_count > 1 && !server->locked;
	in.swipe_x = in.swipe_y = 0;
	if (!in.swiping) {
		wlr_pointer_gestures_v1_send_swipe_begin(in.gestures, server->seat,
			event->time_msec, event->fingers);
	}
}

static void swipe_update(struct wl_listener *listener, void *data) {
	struct wlr_pointer_swipe_update_event *event = data;
	if (in.swiping) {
		in.swipe_x += event->dx;
		in.swipe_y += event->dy;
	} else {
		wlr_pointer_gestures_v1_send_swipe_update(in.gestures, in.server->seat,
			event->time_msec, event->dx, event->dy);
	}
}

static void swipe_end(struct wl_listener *listener, void *data) {
	struct wlr_pointer_swipe_end_event *event = data;
	struct server *server = in.server;
	if (!in.swiping) {
		wlr_pointer_gestures_v1_send_swipe_end(in.gestures, server->seat,
			event->time_msec, event->cancelled);
		return;
	}
	in.swiping = false;
	if (event->cancelled || server->locked || fabs(in.swipe_x) < SWIPE_MIN ||
			fabs(in.swipe_x) <= fabs(in.swipe_y)) {
		return;
	}
	int step = in.swipe_x > 0 ? 1 : -1;
	menu_close(server);
	desktop_switch(server, server->current_desktop +
		(config.swipe_reverse ? -step : step));
}

static void pinch_begin(struct wl_listener *listener, void *data) {
	struct wlr_pointer_pinch_begin_event *event = data;
	session_activity(in.server);
	wlr_pointer_gestures_v1_send_pinch_begin(in.gestures, in.server->seat,
		event->time_msec, event->fingers);
}

static void pinch_update(struct wl_listener *listener, void *data) {
	struct wlr_pointer_pinch_update_event *event = data;
	wlr_pointer_gestures_v1_send_pinch_update(in.gestures, in.server->seat,
		event->time_msec, event->dx, event->dy, event->scale, event->rotation);
}

static void pinch_end(struct wl_listener *listener, void *data) {
	struct wlr_pointer_pinch_end_event *event = data;
	wlr_pointer_gestures_v1_send_pinch_end(in.gestures, in.server->seat,
		event->time_msec, event->cancelled);
}

static void hold_begin(struct wl_listener *listener, void *data) {
	struct wlr_pointer_hold_begin_event *event = data;
	session_activity(in.server);
	wlr_pointer_gestures_v1_send_hold_begin(in.gestures, in.server->seat,
		event->time_msec, event->fingers);
}

static void hold_end(struct wl_listener *listener, void *data) {
	struct wlr_pointer_hold_end_event *event = data;
	wlr_pointer_gestures_v1_send_hold_end(in.gestures, in.server->seat,
		event->time_msec, event->cancelled);
}

/* ---- touch ------------------------------------------------------------- */

static int point_index(int32_t id) {
	for (int i = 0; i < TOUCH_MAX; ++i) {
		if (in.points[i].used && in.points[i].id == id) {
			return i;
		}
	}
	return -1;
}

static int finger_held(void *data) {
	struct server *server = data;
	if (in.finger.active && in.finger.waiting) {
		in.finger.waiting = false;
		in.finger.spent = true;         /* letting go picks nothing */
		server_button(server, now_ms(), BTN_RIGHT, true);
		server_button(server, now_ms(), BTN_RIGHT, false);
	}
	return 0;
}

static void finger_move(struct server *server, double lx, double ly, uint32_t time) {
	in.finger.x = lx;
	in.finger.y = ly;
	wlr_cursor_warp_closest(server->cursor, NULL, lx, ly);
	server_motion(server, time);
}

static void finger_down(struct server *server, int32_t id, double lx, double ly,
		uint32_t time, bool on_background) {
	if (in.finger.active) {
		return;                         /* one pointer, one finger */
	}
	in.finger.active = true;
	in.finger.id = id;
	in.finger.pressed = in.finger.waiting = in.finger.spent = false;
	finger_move(server, lx, ly, time);
	if (server->menu) {
		return;                         /* it picks when the finger lifts */
	}
	if (on_background) {
		in.finger.waiting = true;
		wl_event_source_timer_update(in.finger.hold, HOLD_TIME);
		return;
	}
	in.finger.pressed = true;
	server_button(server, time, BTN_LEFT, true);
}

static void finger_up(struct server *server, uint32_t time) {
	bool waiting = in.finger.waiting, pressed = in.finger.pressed;
	in.finger.active = in.finger.waiting = in.finger.pressed = false;
	wl_event_source_timer_update(in.finger.hold, 0);
	if (pressed) {
		server_button(server, time, BTN_LEFT, false);
	} else if (waiting || (server->menu && !in.finger.spent)) {
		server_button(server, time, BTN_LEFT, true);
		server_button(server, time, BTN_LEFT, false);
	}
	wlr_seat_pointer_notify_frame(server->seat);
}

static void touch_down(struct wl_listener *listener, void *data) {
	struct wlr_touch_down_event *event = data;
	struct server *server = in.server;
	double lx, ly, sx, sy;
	session_activity(server);
	wlr_cursor_absolute_to_layout_coords(server->cursor, &event->touch->base,
		event->x, event->y, &lx, &ly);

	struct wlr_surface *surface = NULL;
	struct view *view = NULL;
	struct layer_surface *layer = NULL;
	enum deco_part part = DECO_NONE;
	if (!server->menu) {
		view = server_view_at(server, lx, ly, &surface, &sx, &sy, &part, &layer);
	}
	if (surface && wlr_surface_accepts_touch(surface, server->seat)) {
		int i = 0;
		while (i < TOUCH_MAX && in.points[i].used) {
			++i;
		}
		if (i == TOUCH_MAX) {
			return;
		}
		server_press_client(server, view, layer);
		in.points[i].used = true;
		in.points[i].id = event->touch_id;
		in.points[i].ox = lx - sx;
		in.points[i].oy = ly - sy;
		wlr_seat_touch_notify_down(server->seat, surface, event->time_msec,
			event->touch_id, sx, sy);
		return;
	}
	finger_down(server, event->touch_id, lx, ly, event->time_msec,
		!surface && !view && !server->locked);
}

static void touch_motion(struct wl_listener *listener, void *data) {
	struct wlr_touch_motion_event *event = data;
	struct server *server = in.server;
	double lx, ly;
	session_activity(server);
	wlr_cursor_absolute_to_layout_coords(server->cursor, &event->touch->base,
		event->x, event->y, &lx, &ly);
	int i = point_index(event->touch_id);
	if (i >= 0) {
		wlr_seat_touch_notify_motion(server->seat, event->time_msec,
			event->touch_id, lx - in.points[i].ox, ly - in.points[i].oy);
	} else if (in.finger.active && in.finger.id == event->touch_id) {
		if (in.finger.waiting) {
			if (fabs(lx - in.finger.x) < HOLD_SLOP &&
					fabs(ly - in.finger.y) < HOLD_SLOP) {
				return;
			}
			/* a stroke across the background means nothing */
			in.finger.waiting = false;
			in.finger.spent = true;
			wl_event_source_timer_update(in.finger.hold, 0);
		}
		finger_move(server, lx, ly, event->time_msec);
	}
}

static void touch_up(struct wl_listener *listener, void *data) {
	struct wlr_touch_up_event *event = data;
	int i = point_index(event->touch_id);
	if (i >= 0) {
		in.points[i].used = false;
		wlr_seat_touch_notify_up(in.server->seat, event->time_msec, event->touch_id);
	} else if (in.finger.active && in.finger.id == event->touch_id) {
		finger_up(in.server, event->time_msec);
	}
}

static void cancel_points(struct server *server) {
	for (int i = 0; i < TOUCH_MAX; ++i) {
		if (!in.points[i].used) {
			continue;
		}
		in.points[i].used = false;
		struct wlr_touch_point *point =
			wlr_seat_touch_get_point(server->seat, in.points[i].id);
		if (point) {
			/* takes all the points of that client */
			wlr_seat_touch_notify_cancel(server->seat, point->client);
		}
	}
}

static void touch_cancel(struct wl_listener *listener, void *data) {
	cancel_points(in.server);
	if (in.finger.active) {
		in.finger.waiting = false;
		in.finger.spent = true;
		if (in.finger.pressed) {
			server_cancel_grab(in.server);
		}
		finger_up(in.server, now_ms());
	}
}

static void touch_frame(struct wl_listener *listener, void *data) {
	wlr_seat_touch_notify_frame(in.server->seat);
}

static void map_to_output(struct server *server, struct wlr_input_device *device,
		const char *name) {
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		if (name && !strcmp(output->wlr_output->name, name)) {
			wlr_cursor_map_input_to_output(server->cursor, device,
				output->wlr_output);
		}
	}
}

struct touch_device {
	struct wl_listener destroy;
};

static void touch_device_destroy(struct wl_listener *listener, void *data) {
	struct touch_device *t = wl_container_of(listener, t, destroy);
	wl_list_remove(&t->destroy.link);
	free(t);
	--in.server->touch_devices;
	server_update_capabilities(in.server);
}

void input_new_touch(struct server *server, struct wlr_input_device *device) {
	wlr_cursor_attach_input_device(server->cursor, device);
	map_to_output(server, device, wlr_touch_from_input_device(device)->output_name);
	struct touch_device *t = calloc(1, sizeof(*t));
	t->destroy.notify = touch_device_destroy;
	wl_signal_add(&device->events.destroy, &t->destroy);
	++server->touch_devices;
}

/* ---- pens -------------------------------------------------------------- */

static void tool_set_cursor(struct wl_listener *listener, void *data) {
	struct tool *tool = wl_container_of(listener, tool, set_cursor);
	struct wlr_tablet_v2_event_cursor *event = data;
	struct wlr_surface *focus = tool->v2->focused_surface;
	if (focus && in.server->cursor_mode == CURSOR_PASSTHROUGH &&
			event->seat_client && event->seat_client->client ==
			wl_resource_get_client(focus->resource)) {
		wlr_cursor_set_surface(in.server->cursor, event->surface,
			event->hotspot_x, event->hotspot_y);
	}
}

static void tool_destroy(struct wl_listener *listener, void *data) {
	struct tool *tool = wl_container_of(listener, tool, destroy);
	wl_list_remove(&tool->set_cursor.link);
	wl_list_remove(&tool->destroy.link);
	wl_list_remove(&tool->link);
	free(tool);
}

static struct tool *tool_for(struct wlr_tablet_tool *wlr) {
	if (wlr->data) {
		return wlr->data;
	}
	struct tool *tool = calloc(1, sizeof(*tool));
	tool->v2 = wlr_tablet_tool_create(in.tablets, in.server->seat, wlr);
	tool->set_cursor.notify = tool_set_cursor;
	wl_signal_add(&tool->v2->events.set_cursor, &tool->set_cursor);
	tool->destroy.notify = tool_destroy;
	wl_signal_add(&wlr->events.destroy, &tool->destroy);
	wlr->data = tool;
	wl_list_insert(&in.tools, &tool->link);
	return tool;
}

static void pen_leave(struct tool *tool) {
	if (tool->v2->focused_surface) {
		wlr_tablet_v2_tablet_tool_notify_proximity_out(tool->v2);
	}
}

/* the cursor has followed the pen: who hears about it? */
static void pen_motion(struct tool *tool, struct wlr_tablet *wlr_tablet,
		uint32_t time) {
	struct server *server = in.server;
	struct tablet *tablet = wlr_tablet->data;
	double lx = server->cursor->x, ly = server->cursor->y;

	if (tool->v2->is_down && tool->v2->focused_surface) {
		/* a stroke stays with the surface it began on */
		wlr_tablet_v2_tablet_tool_notify_motion(tool->v2,
			lx - tool->origin_x, ly - tool->origin_y);
		return;
	}
	if (!tool->emulating && !server->menu && tablet &&
			server->cursor_mode == CURSOR_PASSTHROUGH) {
		struct wlr_surface *surface;
		struct layer_surface *layer;
		enum deco_part part;
		double sx, sy;
		struct view *view = server_view_at(server, lx, ly, &surface, &sx, &sy,
			&part, &layer);
		if (surface && wlr_surface_accepts_tablet_v2(surface, tablet->v2)) {
			server_hover(server, view);
			wlr_seat_pointer_clear_focus(server->seat);
			tool->origin_x = lx - sx;
			tool->origin_y = ly - sy;
			if (tool->v2->focused_surface != surface) {
				wlr_tablet_v2_tablet_tool_notify_proximity_in(tool->v2,
					tablet->v2, surface);
			}
			wlr_tablet_v2_tablet_tool_notify_motion(tool->v2, sx, sy);
			return;
		}
	}
	pen_leave(tool);
	server_motion(server, time);
}

static void tool_axis(struct wl_listener *listener, void *data) {
	struct wlr_tablet_tool_axis_event *event = data;
	struct server *server = in.server;
	struct tool *tool = tool_for(event->tool);
	struct wlr_input_device *device = &event->tablet->base;
	uint32_t axes = event->updated_axes;
	session_activity(server);

	bool x = axes & WLR_TABLET_TOOL_AXIS_X, y = axes & WLR_TABLET_TOOL_AXIS_Y;
	if (x || y) {
		if (event->tool->type == WLR_TABLET_TOOL_TYPE_MOUSE) {
			wlr_cursor_move(server->cursor, device, event->dx, event->dy);
		} else {
			wlr_cursor_warp_absolute(server->cursor, device,
				x ? event->x : NAN, y ? event->y : NAN);
		}
		pen_motion(tool, event->tablet, event->time_msec);
	}
	if (!tool->v2->focused_surface) {
		return;
	}
	if (axes & WLR_TABLET_TOOL_AXIS_PRESSURE) {
		wlr_tablet_v2_tablet_tool_notify_pressure(tool->v2, event->pressure);
	}
	if (axes & WLR_TABLET_TOOL_AXIS_DISTANCE) {
		wlr_tablet_v2_tablet_tool_notify_distance(tool->v2, event->distance);
	}
	if (axes & (WLR_TABLET_TOOL_AXIS_TILT_X | WLR_TABLET_TOOL_AXIS_TILT_Y)) {
		if (axes & WLR_TABLET_TOOL_AXIS_TILT_X) tool->tilt_x = event->tilt_x;
		if (axes & WLR_TABLET_TOOL_AXIS_TILT_Y) tool->tilt_y = event->tilt_y;
		wlr_tablet_v2_tablet_tool_notify_tilt(tool->v2, tool->tilt_x, tool->tilt_y);
	}
	if (axes & WLR_TABLET_TOOL_AXIS_ROTATION) {
		wlr_tablet_v2_tablet_tool_notify_rotation(tool->v2, event->rotation);
	}
	if (axes & WLR_TABLET_TOOL_AXIS_SLIDER) {
		wlr_tablet_v2_tablet_tool_notify_slider(tool->v2, event->slider);
	}
	if (axes & WLR_TABLET_TOOL_AXIS_WHEEL) {
		wlr_tablet_v2_tablet_tool_notify_wheel(tool->v2, event->wheel_delta, 0);
	}
}

static void tool_proximity(struct wl_listener *listener, void *data) {
	struct wlr_tablet_tool_proximity_event *event = data;
	struct tool *tool = tool_for(event->tool);
	session_activity(in.server);
	if (event->state == WLR_TABLET_TOOL_PROXIMITY_OUT) {
		pen_leave(tool);
		return;
	}
	wlr_cursor_warp_absolute(in.server->cursor, &event->tablet->base,
		event->x, event->y);
	pen_motion(tool, event->tablet, event->time_msec);
}

static void tool_tip(struct wl_listener *listener, void *data) {
	struct wlr_tablet_tool_tip_event *event = data;
	struct server *server = in.server;
	struct tool *tool = tool_for(event->tool);
	session_activity(server);

	if (event->state == WLR_TABLET_TOOL_TIP_UP) {
		if (tool->emulating) {
			tool->emulating = false;
			server_button(server, event->time_msec, BTN_LEFT, false);
			wlr_seat_pointer_notify_frame(server->seat);
		} else if (tool->v2->is_down) {
			wlr_tablet_v2_tablet_tool_notify_up(tool->v2);
		}
		return;
	}
	if (tool->v2->focused_surface) {
		struct wlr_surface *surface;
		struct layer_surface *layer;
		enum deco_part part;
		double sx, sy;
		struct view *view = server_view_at(server, server->cursor->x,
			server->cursor->y, &surface, &sx, &sy, &part, &layer);
		server_press_client(server, view, layer);
		wlr_tablet_v2_tablet_tool_notify_down(tool->v2);
		wlr_tablet_tool_v2_start_implicit_grab(tool->v2);
		return;
	}
	tool->emulating = true;
	server_button(server, event->time_msec, BTN_LEFT, true);
	wlr_seat_pointer_notify_frame(server->seat);
}

static void tool_button(struct wl_listener *listener, void *data) {
	struct wlr_tablet_tool_button_event *event = data;
	struct tool *tool = tool_for(event->tool);
	bool pressed = event->state == WLR_BUTTON_PRESSED;
	session_activity(in.server);
	if (tool->v2->focused_surface) {
		wlr_tablet_v2_tablet_tool_notify_button(tool->v2, event->button, pressed ?
			ZWP_TABLET_PAD_V2_BUTTON_STATE_PRESSED :
			ZWP_TABLET_PAD_V2_BUTTON_STATE_RELEASED);
		return;
	}
	/* the lower button on the pen is the right one, the upper the middle */
	uint32_t button = event->button == BTN_STYLUS ? BTN_RIGHT :
		event->button == BTN_STYLUS2 ? BTN_MIDDLE : 0;
	if (button) {
		server_button(in.server, event->time_msec, button, pressed);
		wlr_seat_pointer_notify_frame(in.server->seat);
	}
}

static void tablet_destroy(struct wl_listener *listener, void *data) {
	struct tablet *tablet = wl_container_of(listener, tablet, destroy);
	wl_list_remove(&tablet->destroy.link);
	free(tablet);
}

void input_new_tablet(struct server *server, struct wlr_input_device *device) {
	struct tablet *tablet = calloc(1, sizeof(*tablet));
	tablet->v2 = wlr_tablet_create(in.tablets, server->seat, device);
	tablet->destroy.notify = tablet_destroy;
	wl_signal_add(&device->events.destroy, &tablet->destroy);
	wlr_tablet_from_input_device(device)->data = tablet;
	wlr_cursor_attach_input_device(server->cursor, device);
}

/* ---- setup ------------------------------------------------------------- */

void input_cancel(struct server *server) {
	in.swiping = false;
	cancel_points(server);
	in.finger.active = in.finger.waiting = in.finger.pressed = false;
	wl_event_source_timer_update(in.finger.hold, 0);
	struct tool *tool;
	wl_list_for_each(tool, &in.tools, link) {
		tool->emulating = false;
		if (tool->v2->focused_surface) {
			wlr_tablet_tool_v2_end_grab(tool->v2);
			wlr_send_tablet_v2_tablet_tool_proximity_out(tool->v2);
		}
	}
}

static void listen(struct wl_signal *signal, struct wl_listener *listener,
		wl_notify_func_t notify) {
	listener->notify = notify;
	wl_signal_add(signal, listener);
}

void input_init(struct server *server) {
	struct wlr_cursor *cursor = server->cursor;
	in.server = server;
	wl_list_init(&in.tools);
	in.finger.hold = wl_event_loop_add_timer(
		wl_display_get_event_loop(server->wl_display), finger_held, server);

	in.gestures = wlr_pointer_gestures_v1_create(server->wl_display);
	listen(&cursor->events.swipe_begin, &in.swipe_begin, swipe_begin);
	listen(&cursor->events.swipe_update, &in.swipe_update, swipe_update);
	listen(&cursor->events.swipe_end, &in.swipe_end, swipe_end);
	listen(&cursor->events.pinch_begin, &in.pinch_begin, pinch_begin);
	listen(&cursor->events.pinch_update, &in.pinch_update, pinch_update);
	listen(&cursor->events.pinch_end, &in.pinch_end, pinch_end);
	listen(&cursor->events.hold_begin, &in.hold_begin, hold_begin);
	listen(&cursor->events.hold_end, &in.hold_end, hold_end);

	listen(&cursor->events.touch_down, &in.touch_down, touch_down);
	listen(&cursor->events.touch_up, &in.touch_up, touch_up);
	listen(&cursor->events.touch_motion, &in.touch_motion, touch_motion);
	listen(&cursor->events.touch_cancel, &in.touch_cancel, touch_cancel);
	listen(&cursor->events.touch_frame, &in.touch_frame, touch_frame);

	in.tablets = wlr_tablet_v2_create(server->wl_display);
	listen(&cursor->events.tablet_tool_axis, &in.tool_axis, tool_axis);
	listen(&cursor->events.tablet_tool_proximity, &in.tool_proximity, tool_proximity);
	listen(&cursor->events.tablet_tool_tip, &in.tool_tip, tool_tip);
	listen(&cursor->events.tablet_tool_button, &in.tool_button, tool_button);
}

void input_finish(struct server *server) {
	struct wl_listener *const all[] = {
		&in.swipe_begin, &in.swipe_update, &in.swipe_end,
		&in.pinch_begin, &in.pinch_update, &in.pinch_end,
		&in.hold_begin, &in.hold_end,
		&in.touch_down, &in.touch_up, &in.touch_motion, &in.touch_cancel,
		&in.touch_frame,
		&in.tool_axis, &in.tool_proximity, &in.tool_tip, &in.tool_button,
	};
	for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); ++i) {
		wl_list_remove(&all[i]->link);
	}
	wl_event_source_remove(in.finger.hold);
}
