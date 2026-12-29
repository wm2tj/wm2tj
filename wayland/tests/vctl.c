/*
 * vctl — a client for the tests that asks a compositor what a bar or an
 * idle daemon would ask it.
 *
 *   vctl workspaces          "1 2* 3" (the active one has the star)
 *   vctl activate N          go to desktop N (from 1)
 *   vctl power on|off        every output (wlr-output-power-management)
 *   vctl idle MS SECONDS     prints idled / resumed (ext-idle-notify)
 *   vctl windows             "title on|off" per window: is it on an output
 *   vctl touch MS            a window that prints touch and pen events; with
 *                            STUBBORN set it does not close when asked
 */
#define _GNU_SOURCE
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-idle-notify-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "tablet-v2-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "wlr-output-power-management-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

static struct ext_workspace_manager_v1 *workspaces;
static struct zwlr_output_power_manager_v1 *power;
static struct ext_idle_notifier_v1 *idle;
static struct zwlr_foreign_toplevel_manager_v1 *toplevels;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm_base;
static struct zwp_tablet_manager_v2 *tablets;
static struct wl_seat *seat;
static struct wl_output *outputs[8];
static int noutputs;

static uint32_t seat_caps;
static void s_caps(void *d, struct wl_seat *s, uint32_t caps) { seat_caps = caps; }
static void nothing() { }
#define N (void *)nothing

/* ---- workspaces ---- */
static struct { struct ext_workspace_handle_v1 *h; char name[32]; bool active, gone; } ws[32];
static int nws;
static int ws_of(struct ext_workspace_handle_v1 *h) {
	for (int i = 0; i < nws; ++i) if (ws[i].h == h) return i;
	return 0;
}
static void ws_name(void *d, struct ext_workspace_handle_v1 *h, const char *name) {
	snprintf(ws[ws_of(h)].name, 32, "%s", name);
}
static void ws_state(void *d, struct ext_workspace_handle_v1 *h, uint32_t state) {
	ws[ws_of(h)].active = state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
}
static void ws_removed(void *d, struct ext_workspace_handle_v1 *h) {
	ws[ws_of(h)].gone = true;
}
static const struct ext_workspace_handle_v1_listener ws_listener = {
	.id = N, .name = ws_name, .coordinates = N, .state = ws_state,
	.capabilities = N, .removed = ws_removed,
};
static int group_outputs;
static void group_enter(void *d, struct ext_workspace_group_handle_v1 *g, struct wl_output *o) {
	++group_outputs;
}
static const struct ext_workspace_group_handle_v1_listener group_listener = {
	N, group_enter, N, N, N, N,
};
static void on_group(void *d, struct ext_workspace_manager_v1 *m,
		struct ext_workspace_group_handle_v1 *g) {
	ext_workspace_group_handle_v1_add_listener(g, &group_listener, NULL);
}
static void on_workspace(void *d, struct ext_workspace_manager_v1 *m,
		struct ext_workspace_handle_v1 *h) {
	ws[nws++].h = h;
	ext_workspace_handle_v1_add_listener(h, &ws_listener, NULL);
}
static const struct ext_workspace_manager_v1_listener wsm_listener = {
	on_group, on_workspace, N, N,
};

/* ---- idle ---- */
static void idled(void *d, struct ext_idle_notification_v1 *n) { puts("idled"); fflush(stdout); }
static void resumed(void *d, struct ext_idle_notification_v1 *n) { puts("resumed"); fflush(stdout); }
static const struct ext_idle_notification_v1_listener idle_listener = { idled, resumed };

/* ---- toplevels ---- */
static struct { struct zwlr_foreign_toplevel_handle_v1 *h; char title[128]; int on; } tl[64];
static int ntl;
static int tl_of(struct zwlr_foreign_toplevel_handle_v1 *h) {
	for (int i = 0; i < ntl; ++i) if (tl[i].h == h) return i;
	return 0;
}
static void tl_title(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *t) {
	snprintf(tl[tl_of(h)].title, 128, "%s", t);
}
static void tl_enter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {
	++tl[tl_of(h)].on;
}
static void tl_leave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o) {
	--tl[tl_of(h)].on;
}
static const struct zwlr_foreign_toplevel_handle_v1_listener tl_listener = {
	.title = tl_title, .app_id = N, .output_enter = tl_enter, .output_leave = tl_leave,
	.state = N, .done = N, .closed = N, .parent = N,
};
static void on_toplevel(void *d, struct zwlr_foreign_toplevel_manager_v1 *m,
		struct zwlr_foreign_toplevel_handle_v1 *h) {
	tl[ntl++].h = h;
	zwlr_foreign_toplevel_handle_v1_add_listener(h, &tl_listener, NULL);
}
static const struct zwlr_foreign_toplevel_manager_v1_listener tlm_listener = { on_toplevel, N };

/* ---- touch and pen ---- */
static void t_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time,
		struct wl_surface *s, int32_t id, wl_fixed_t x, wl_fixed_t y) {
	printf("touch down %d %d %d\n", id, wl_fixed_to_int(x), wl_fixed_to_int(y));
	fflush(stdout);
}
static void t_up(void *d, struct wl_touch *t, uint32_t serial, uint32_t time, int32_t id) {
	printf("touch up %d\n", id); fflush(stdout);
}
static void t_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id,
		wl_fixed_t x, wl_fixed_t y) {
	printf("touch move %d %d %d\n", id, wl_fixed_to_int(x), wl_fixed_to_int(y));
	fflush(stdout);
}
static void t_cancel(void *d, struct wl_touch *t) { puts("touch cancel"); fflush(stdout); }
static const struct wl_touch_listener touch_listener = {
	.down = t_down, .up = t_up, .motion = t_motion, .frame = N, .cancel = t_cancel,
	.shape = N, .orientation = N,
};
static void p_in(void *d, struct zwp_tablet_tool_v2 *t, uint32_t serial,
		struct zwp_tablet_v2 *tab, struct wl_surface *s) { puts("pen in"); fflush(stdout); }
static void p_out(void *d, struct zwp_tablet_tool_v2 *t) { puts("pen out"); fflush(stdout); }
static void p_down(void *d, struct zwp_tablet_tool_v2 *t, uint32_t serial) { puts("pen down"); fflush(stdout); }
static void p_up(void *d, struct zwp_tablet_tool_v2 *t) { puts("pen up"); fflush(stdout); }
static void p_motion(void *d, struct zwp_tablet_tool_v2 *t, wl_fixed_t x, wl_fixed_t y) {
	printf("pen move %d %d\n", wl_fixed_to_int(x), wl_fixed_to_int(y)); fflush(stdout);
}
static void p_pressure(void *d, struct zwp_tablet_tool_v2 *t, uint32_t p) {
	printf("pen pressure %u\n", p); fflush(stdout);
}
static const struct zwp_tablet_tool_v2_listener tool_listener = {
	.type = N, .hardware_serial = N, .hardware_id_wacom = N, .capability = N, .done = N,
	.removed = N, .proximity_in = p_in, .proximity_out = p_out, .down = p_down,
	.up = p_up, .motion = p_motion, .pressure = p_pressure, .distance = N, .tilt = N,
	.rotation = N, .slider = N, .wheel = N, .button = N, .frame = N,
};
static const struct zwp_tablet_v2_listener tablet_listener = {
	.name = N, .id = N, .path = N, .done = N, .removed = N,
};
static void s_tablet(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_v2 *t) {
	zwp_tablet_v2_add_listener(t, &tablet_listener, NULL);
}
static void s_tool(void *d, struct zwp_tablet_seat_v2 *s, struct zwp_tablet_tool_v2 *t) {
	zwp_tablet_tool_v2_add_listener(t, &tool_listener, NULL);
}
static const struct zwp_tablet_seat_v2_listener tseat_listener = { s_tablet, s_tool, N };
static void base_ping(void *d, struct xdg_wm_base *b, uint32_t serial) { xdg_wm_base_pong(b, serial); }
static const struct xdg_wm_base_listener base_listener = { base_ping };
static struct wl_surface *surface;
static void xs_configure(void *d, struct xdg_surface *xs, uint32_t serial) {
	static struct wl_buffer *buffer;
	xdg_surface_ack_configure(xs, serial);
	if (!buffer) {
		int w = 400, h = 300, fd = memfd_create("vctl", 0);
		if (ftruncate(fd, w * h * 4)) exit(1);
		uint32_t *p = mmap(NULL, w * h * 4, PROT_WRITE, MAP_SHARED, fd, 0);
		for (int i = 0; i < w * h; ++i) p[i] = 0xff336633;
		struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, w * h * 4);
		buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
	}
	wl_surface_attach(surface, buffer, 0, 0);
	wl_surface_damage(surface, 0, 0, 400, 300);
	wl_surface_commit(surface);
}
static const struct xdg_surface_listener xs_listener = { xs_configure };
static void tl_close(void *d, struct xdg_toplevel *t) {
	if (!getenv("STUBBORN")) exit(0);
	puts("close asked"); fflush(stdout);
}
static const struct xdg_toplevel_listener xt_listener = { N, tl_close, N, N };

static const struct wl_seat_listener seat_listener = { s_caps, N };

/* ---- */
static void global(void *d, struct wl_registry *r, uint32_t name, const char *i, uint32_t v) {
#define BIND(var, type, ver) if (!strcmp(i, type##_interface.name)) \
		var = wl_registry_bind(r, name, &type##_interface, ver)
	BIND(workspaces, ext_workspace_manager_v1, 1);
	BIND(power, zwlr_output_power_manager_v1, 1);
	BIND(idle, ext_idle_notifier_v1, 1);
	BIND(toplevels, zwlr_foreign_toplevel_manager_v1, 3);
	BIND(compositor, wl_compositor, 4);
	BIND(shm, wl_shm, 1);
	BIND(wm_base, xdg_wm_base, 1);
	BIND(tablets, zwp_tablet_manager_v2, 1);
	BIND(seat, wl_seat, 5);
	if (!strcmp(i, "wl_seat")) wl_seat_add_listener(seat, &seat_listener, NULL);
	if (!strcmp(i, "wl_output")) outputs[noutputs++] = wl_registry_bind(r, name, &wl_output_interface, 1);
	if (workspaces && !strcmp(i, "ext_workspace_manager_v1"))
		ext_workspace_manager_v1_add_listener(workspaces, &wsm_listener, NULL);
	if (toplevels && !strcmp(i, "zwlr_foreign_toplevel_manager_v1"))
		zwlr_foreign_toplevel_manager_v1_add_listener(toplevels, &tlm_listener, NULL);
}
static const struct wl_registry_listener reg_listener = { global, N };

static void run_for(struct wl_display *display, double seconds) {
	struct timespec a, b;
	clock_gettime(CLOCK_MONOTONIC, &a);
	for (;;) {
		wl_display_dispatch_pending(display);
		wl_display_flush(display);
		clock_gettime(CLOCK_MONOTONIC, &b);
		double left = seconds - (b.tv_sec - a.tv_sec) - (b.tv_nsec - a.tv_nsec) / 1e9;
		struct pollfd p = { wl_display_get_fd(display), POLLIN, 0 };
		if (left <= 0) return;
		if (poll(&p, 1, (int)(left * 1000) + 1) > 0 && wl_display_dispatch(display) < 0) exit(1);
	}
}

int main(int argc, char **argv) {
	const char *cmd = argc > 1 ? argv[1] : "", *arg = argc > 2 ? argv[2] : "";
	struct wl_display *display = wl_display_connect(NULL);
	if (!display) return 1;
	wl_registry_add_listener(wl_display_get_registry(display), &reg_listener, NULL);
	wl_display_roundtrip(display);
	wl_display_roundtrip(display);
	wl_display_roundtrip(display);

	if (!strcmp(cmd, "workspaces")) {
		for (int i = 0, first = 1; i < nws; ++i) {
			if (ws[i].gone) continue;
			printf("%s%s%s", first ? "" : " ", ws[i].name, ws[i].active ? "*" : "");
			first = 0;
		}
		printf(" outputs=%d\n", group_outputs);
	} else if (!strcmp(cmd, "activate")) {
		int n = atoi(arg) - 1;
		if (n < 0 || n >= nws) return 1;
		ext_workspace_handle_v1_activate(ws[n].h);
		ext_workspace_manager_v1_commit(workspaces);
		wl_display_roundtrip(display);
	} else if (!strcmp(cmd, "power")) {
		for (int i = 0; i < noutputs; ++i) {
			struct zwlr_output_power_v1 *p =
				zwlr_output_power_manager_v1_get_output_power(power, outputs[i]);
			zwlr_output_power_v1_set_mode(p, !strcmp(arg, "on"));
		}
		wl_display_roundtrip(display);
	} else if (!strcmp(cmd, "idle")) {
		ext_idle_notification_v1_add_listener(ext_idle_notifier_v1_get_idle_notification(
			idle, atoi(arg), seat), &idle_listener, NULL);
		run_for(display, argc > 3 ? atof(argv[3]) : 5);
	} else if (!strcmp(cmd, "windows")) {
		for (int i = 0; i < ntl; ++i)
			printf("%s %s\n", tl[i].title, tl[i].on > 0 ? "on" : "off");
	} else if (!strcmp(cmd, "touch")) {
		if (seat_caps & WL_SEAT_CAPABILITY_TOUCH)
			wl_touch_add_listener(wl_seat_get_touch(seat), &touch_listener, NULL);
		zwp_tablet_seat_v2_add_listener(zwp_tablet_manager_v2_get_tablet_seat(tablets, seat),
			&tseat_listener, NULL);
		xdg_wm_base_add_listener(wm_base, &base_listener, NULL);
		surface = wl_compositor_create_surface(compositor);
		struct xdg_surface *xs = xdg_wm_base_get_xdg_surface(wm_base, surface);
		xdg_surface_add_listener(xs, &xs_listener, NULL);
		struct xdg_toplevel *t = xdg_surface_get_toplevel(xs);
		xdg_toplevel_add_listener(t, &xt_listener, NULL);
		xdg_toplevel_set_title(t, "touchy");
		wl_surface_commit(surface);
		run_for(display, atof(arg) / 1000);
	} else {
		fprintf(stderr, "vctl: bad command\n");
		return 2;
	}
	wl_display_disconnect(display);
	return 0;
}
