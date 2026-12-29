/*
 * Touch screens, pens and touchpad gestures for the tests: linked into
 * tests/wm2tj-wl-test only.  Reads commands from the FIFO named by
 * WM2TJ_FAKE_INPUT, one per line, coordinates in pixels of the layout:
 *
 *   touch-down ID X Y    touch-move ID X Y    touch-up ID
 *   pen-in X Y   pen-move X Y [PRESSURE]   pen-down   pen-up   pen-out
 *   swipe FINGERS DX DY [cancel]
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wlr/backend.h>
#include <wlr/interfaces/wlr_pointer.h>
#include <wlr/interfaces/wlr_tablet_tool.h>
#include <wlr/interfaces/wlr_touch.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/util/log.h>

#include "wm2tj-wl.h"

static struct server *srv;
static struct wlr_touch touch;
static struct wlr_tablet tablet;
static struct wlr_tablet_tool tool;
static struct wlr_pointer pad;
static const struct wlr_touch_impl touch_impl = { .name = "fake-touch" };
static const struct wlr_tablet_impl tablet_impl = { .name = "fake-tablet" };
static const struct wlr_pointer_impl pad_impl = { .name = "fake-pad" };
static char buf[4096];
static size_t have;

static uint32_t now(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void norm(double *x, double *y) {
	struct wlr_box box;
	wlr_output_layout_get_box(srv->output_layout, NULL, &box);
	*x = (*x - box.x) / box.width;
	*y = (*y - box.y) / box.height;
}

static void run(const char *line) {
	int id = 0, n = 0;
	double x = 0, y = 0, p = 0;
	if (sscanf(line, "touch-down %d %lf %lf", &id, &x, &y) == 3) {
		norm(&x, &y);
		struct wlr_touch_down_event e = { &touch, now(), id, x, y };
		wl_signal_emit_mutable(&touch.events.down, &e);
		wl_signal_emit_mutable(&touch.events.frame, NULL);
	} else if (sscanf(line, "touch-move %d %lf %lf", &id, &x, &y) == 3) {
		norm(&x, &y);
		struct wlr_touch_motion_event e = { &touch, now(), id, x, y };
		wl_signal_emit_mutable(&touch.events.motion, &e);
		wl_signal_emit_mutable(&touch.events.frame, NULL);
	} else if (sscanf(line, "touch-up %d", &id) == 1) {
		struct wlr_touch_up_event e = { &touch, now(), id };
		wl_signal_emit_mutable(&touch.events.up, &e);
		wl_signal_emit_mutable(&touch.events.frame, NULL);
	} else if (sscanf(line, "pen-in %lf %lf", &x, &y) == 2) {
		norm(&x, &y);
		struct wlr_tablet_tool_proximity_event e = { &tablet, &tool, now(), x, y,
			WLR_TABLET_TOOL_PROXIMITY_IN };
		wl_signal_emit_mutable(&tablet.events.proximity, &e);
	} else if ((n = sscanf(line, "pen-move %lf %lf %lf", &x, &y, &p)) >= 2) {
		norm(&x, &y);
		struct wlr_tablet_tool_axis_event e = { .tablet = &tablet, .tool = &tool,
			.time_msec = now(), .x = x, .y = y, .pressure = p,
			.updated_axes = WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y |
				(n == 3 ? WLR_TABLET_TOOL_AXIS_PRESSURE : 0) };
		wl_signal_emit_mutable(&tablet.events.axis, &e);
	} else if (!strcmp(line, "pen-down") || !strcmp(line, "pen-up")) {
		struct wlr_tablet_tool_tip_event e = { .tablet = &tablet, .tool = &tool,
			.time_msec = now(), .state = line[4] == 'd' ?
				WLR_TABLET_TOOL_TIP_DOWN : WLR_TABLET_TOOL_TIP_UP };
		wl_signal_emit_mutable(&tablet.events.tip, &e);
	} else if (!strcmp(line, "pen-out")) {
		struct wlr_tablet_tool_proximity_event e = { .tablet = &tablet,
			.tool = &tool, .time_msec = now(),
			.state = WLR_TABLET_TOOL_PROXIMITY_OUT };
		wl_signal_emit_mutable(&tablet.events.proximity, &e);
	} else if (sscanf(line, "swipe %d %lf %lf", &id, &x, &y) == 3) {
		struct wlr_pointer_swipe_begin_event b = { &pad, now(), id };
		wl_signal_emit_mutable(&pad.events.swipe_begin, &b);
		for (int i = 0; i < 4; ++i) {
			struct wlr_pointer_swipe_update_event u =
				{ &pad, now(), id, x / 4, y / 4 };
			wl_signal_emit_mutable(&pad.events.swipe_update, &u);
		}
		struct wlr_pointer_swipe_end_event e =
			{ &pad, now(), strstr(line, "cancel") != NULL };
		wl_signal_emit_mutable(&pad.events.swipe_end, &e);
	} else {
		wlr_log(WLR_ERROR, "fake input: bad line '%s'", line);
	}
}

static int readable(int fd, uint32_t mask, void *data) {
	ssize_t n = read(fd, buf + have, sizeof(buf) - 1 - have);
	if (n <= 0) {
		return 0;
	}
	have += n;
	buf[have] = 0;
	char *nl, *start = buf;
	while ((nl = strchr(start, '\n'))) {
		*nl = 0;
		run(start);
		start = nl + 1;
	}
	have = strlen(start);
	memmove(buf, start, have + 1);
	return 0;
}

void test_input_init(struct server *server);
void test_input_init(struct server *server) {
	const char *path = getenv("WM2TJ_FAKE_INPUT");
	srv = server;
	/* read and write, so that it stays open when a writer goes */
	int fd = path ? open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC) : -1;
	if (fd < 0) {
		return;
	}
	wlr_touch_init(&touch, &touch_impl, "fake touch");
	wlr_tablet_init(&tablet, &tablet_impl, "fake tablet");
	wlr_pointer_init(&pad, &pad_impl, "fake touchpad");
	tool.type = WLR_TABLET_TOOL_TYPE_PEN;
	tool.pressure = true;
	wl_signal_init(&tool.events.destroy);
	wl_signal_emit_mutable(&server->backend->events.new_input, &touch.base);
	wl_signal_emit_mutable(&server->backend->events.new_input, &tablet.base);
	wl_signal_emit_mutable(&server->backend->events.new_input, &pad.base);
	wl_event_loop_add_fd(wl_display_get_event_loop(server->wl_display), fd,
		WL_EVENT_READABLE, readable, NULL);
}
