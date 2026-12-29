/*
 * vbar — a plain coloured strip on a layer-shell layer, for the tests.
 *
 *   vbar LAYER EDGE THICKNESS EXCLUSIVE [KEYBOARD]
 *
 *   LAYER      background | bottom | top | overlay
 *   EDGE       top | bottom | left | right   (stretched along that edge)
 *   THICKNESS  pixels
 *   EXCLUSIVE  pixels reserved (0: none)
 *   KEYBOARD   none (default) | exclusive | ondemand
 *
 * Stays until killed.
 */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct wl_surface *surface;
static bool closed;

static struct wl_buffer *make_buffer(int width, int height, uint32_t argb) {
	int stride = width * 4, size = stride * height;
	int fd = memfd_create("vbar", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0) {
		return NULL;
	}
	uint32_t *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	for (int i = 0; i < width * height; ++i) {
		data[i] = argb;
	}
	munmap(data, size);
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height,
		stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return buffer;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer,
		uint32_t serial, uint32_t width, uint32_t height) {
	zwlr_layer_surface_v1_ack_configure(layer, serial);
	if (width == 0 || height == 0) {
		return;
	}
	struct wl_buffer *buffer = make_buffer(width, height, 0xff806020);
	wl_surface_attach(surface, buffer, 0, 0);
	wl_surface_damage_buffer(surface, 0, 0, width, height);
	wl_surface_commit(surface);
	printf("configured %ux%u\n", width, height);
	fflush(stdout);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer) {
	closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

static void global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (!strcmp(interface, wl_compositor_interface.name)) {
		compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (!strcmp(interface, wl_shm_interface.name)) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (!strcmp(interface, zwlr_layer_shell_v1_interface.name)) {
		layer_shell = wl_registry_bind(registry, name,
			&zwlr_layer_shell_v1_interface, version < 4 ? version : 4);
	}
}

static void global_remove(void *data, struct wl_registry *registry, uint32_t name) {
}

static const struct wl_registry_listener registry_listener = {
	.global = global,
	.global_remove = global_remove,
};

int main(int argc, char **argv) {
	if (argc < 5) {
		fprintf(stderr, "usage: vbar LAYER EDGE THICKNESS EXCLUSIVE [KEYBOARD]\n");
		return 2;
	}
	uint32_t layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
	if (!strcmp(argv[1], "background")) layer = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
	else if (!strcmp(argv[1], "bottom")) layer = ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
	else if (!strcmp(argv[1], "overlay")) layer = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;

	const uint32_t T = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP,
		B = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM,
		L = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT,
		R = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
	int thickness = atoi(argv[3]);
	uint32_t anchor = T | L | R, width = 0, height = thickness;
	if (!strcmp(argv[2], "bottom")) {
		anchor = B | L | R;
	} else if (!strcmp(argv[2], "left")) {
		anchor = L | T | B;
		width = thickness;
		height = 0;
	} else if (!strcmp(argv[2], "right")) {
		anchor = R | T | B;
		width = thickness;
		height = 0;
	}
	uint32_t keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
	if (argc > 5 && !strcmp(argv[5], "exclusive")) {
		keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE;
	} else if (argc > 5 && !strcmp(argv[5], "ondemand")) {
		keyboard = ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND;
	}

	struct wl_display *display = wl_display_connect(NULL);
	if (!display) {
		fprintf(stderr, "vbar: no Wayland display\n");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!compositor || !shm || !layer_shell) {
		fprintf(stderr, "vbar: the compositor has no layer shell\n");
		return 1;
	}

	surface = wl_compositor_create_surface(compositor);
	struct zwlr_layer_surface_v1 *layer_surface =
		zwlr_layer_shell_v1_get_layer_surface(layer_shell, surface, NULL,
			layer, "vbar");
	zwlr_layer_surface_v1_add_listener(layer_surface, &layer_listener, NULL);
	zwlr_layer_surface_v1_set_size(layer_surface, width, height);
	zwlr_layer_surface_v1_set_anchor(layer_surface, anchor);
	zwlr_layer_surface_v1_set_exclusive_zone(layer_surface, atoi(argv[4]));
	zwlr_layer_surface_v1_set_keyboard_interactivity(layer_surface, keyboard);
	wl_surface_commit(surface);

	while (!closed && wl_display_dispatch(display) != -1) {
	}
	return 0;
}
