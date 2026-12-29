/*
 * vptr — moves a virtual pointer inside a Wayland compositor, for the tests.
 *
 *   vptr WIDTH HEIGHT command...
 *
 * WIDTH HEIGHT is the size of the whole layout, coordinates are pixels in it.
 *   move X Y        jump there
 *   drag X Y        go there in small steps (with a button held: a drag)
 *   down [BUTTON]   left (default), middle or right
 *   up [BUTTON]
 *   click [BUTTON]
 *   sleep MS
 */
#define _POSIX_C_SOURCE 200809L
#include <linux/input-event-codes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>

#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

static struct zwlr_virtual_pointer_manager_v1 *manager;
static struct wl_seat *seat;

static void global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (!strcmp(interface, zwlr_virtual_pointer_manager_v1_interface.name)) {
		manager = wl_registry_bind(registry, name,
			&zwlr_virtual_pointer_manager_v1_interface, 1);
	} else if (!strcmp(interface, wl_seat_interface.name) && !seat) {
		seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	}
}

static void global_remove(void *data, struct wl_registry *registry, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = global,
	.global_remove = global_remove,
};

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void pause_ms(int ms) {
	struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
	nanosleep(&ts, NULL);
}

static uint32_t button_code(const char *name) {
	if (name && !strcmp(name, "right")) return BTN_RIGHT;
	if (name && !strcmp(name, "middle")) return BTN_MIDDLE;
	return BTN_LEFT;
}

static bool is_button(const char *s) {
	return s && (!strcmp(s, "left") || !strcmp(s, "right") || !strcmp(s, "middle"));
}

int main(int argc, char **argv) {
	if (argc < 4) {
		fprintf(stderr, "usage: vptr WIDTH HEIGHT command...\n");
		return 2;
	}
	uint32_t width = atoi(argv[1]), height = atoi(argv[2]);

	struct wl_display *display = wl_display_connect(NULL);
	if (!display) {
		fprintf(stderr, "vptr: no Wayland display\n");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!manager) {
		fprintf(stderr, "vptr: the compositor has no virtual pointer\n");
		return 1;
	}
	struct zwlr_virtual_pointer_v1 *pointer =
		zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, seat);
	wl_display_roundtrip(display);

	int x = 0, y = 0;
	for (int i = 3; i < argc; ++i) {
		const char *cmd = argv[i];
		if (!strcmp(cmd, "move") && i + 2 < argc) {
			x = atoi(argv[++i]);
			y = atoi(argv[++i]);
			zwlr_virtual_pointer_v1_motion_absolute(pointer, now_ms(),
				x, y, width, height);
			zwlr_virtual_pointer_v1_frame(pointer);
		} else if (!strcmp(cmd, "drag") && i + 2 < argc) {
			int tx = atoi(argv[++i]), ty = atoi(argv[++i]);
			int steps = 12, sx = x, sy = y;
			for (int s = 1; s <= steps; ++s) {
				x = sx + (tx - sx) * s / steps;
				y = sy + (ty - sy) * s / steps;
				zwlr_virtual_pointer_v1_motion_absolute(pointer, now_ms(),
					x, y, width, height);
				zwlr_virtual_pointer_v1_frame(pointer);
				wl_display_roundtrip(display);
				pause_ms(15);
			}
		} else if (!strcmp(cmd, "down") || !strcmp(cmd, "up") ||
				!strcmp(cmd, "click")) {
			uint32_t button = button_code(i + 1 < argc ? argv[i + 1] : NULL);
			if (is_button(i + 1 < argc ? argv[i + 1] : NULL)) {
				++i;
			}
			if (strcmp(cmd, "up")) {
				zwlr_virtual_pointer_v1_button(pointer, now_ms(), button,
					WL_POINTER_BUTTON_STATE_PRESSED);
				zwlr_virtual_pointer_v1_frame(pointer);
				wl_display_roundtrip(display);
				pause_ms(30);
			}
			if (strcmp(cmd, "down")) {
				zwlr_virtual_pointer_v1_button(pointer, now_ms(), button,
					WL_POINTER_BUTTON_STATE_RELEASED);
				zwlr_virtual_pointer_v1_frame(pointer);
			}
		} else if (!strcmp(cmd, "sleep") && i + 1 < argc) {
			wl_display_roundtrip(display);
			pause_ms(atoi(argv[++i]));
		} else {
			fprintf(stderr, "vptr: bad command '%s'\n", cmd);
			return 2;
		}
		wl_display_roundtrip(display);
		pause_ms(30);
	}
	zwlr_virtual_pointer_v1_destroy(pointer);
	wl_display_roundtrip(display);
	wl_display_disconnect(display);
	return 0;
}
