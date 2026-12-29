/*
 * vkey — types on a virtual keyboard inside a Wayland compositor, for the
 * tests.
 *
 *   vkey command...
 *
 *   type TEXT       press and release the keys for TEXT (ASCII)
 *   key NAME        press and release one key, by keysym name (Return, Escape,
 *                   Left, a, ...)
 *   down NAME       press and hold (Control_L, Shift_L, ...)
 *   up NAME
 *   sleep MS
 *
 * Unlike wtype this does not make up a keymap of its own: it uses the same
 * default layout as the compositor (XKB_DEFAULT_LAYOUT and friends), as a
 * real keyboard would.  Xwayland takes a moment to follow a changed keymap,
 * and keys typed meanwhile come out as other keys.
 */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "virtual-keyboard-unstable-v1-client-protocol.h"

static struct zwp_virtual_keyboard_manager_v1 *manager;
static struct wl_seat *seat;
static struct wl_display *display;
static struct zwp_virtual_keyboard_v1 *keyboard;
static struct xkb_keymap *keymap;
static struct xkb_state *state;

static void global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (!strcmp(interface, zwp_virtual_keyboard_manager_v1_interface.name)) {
		manager = wl_registry_bind(registry, name,
			&zwp_virtual_keyboard_manager_v1_interface, 1);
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

/* the key (xkb keycode) and shift level that give a keysym */
static bool find_key(xkb_keysym_t sym, xkb_keycode_t *code, int *level) {
	xkb_keycode_t min = xkb_keymap_min_keycode(keymap);
	xkb_keycode_t max = xkb_keymap_max_keycode(keymap);
	for (int want = 0; want < 2; ++want) {
		for (xkb_keycode_t k = min; k <= max; ++k) {
			if ((int)xkb_keymap_num_levels_for_key(keymap, k, 0) <= want) {
				continue;
			}
			const xkb_keysym_t *syms;
			int n = xkb_keymap_key_get_syms_by_level(keymap, k, 0, want, &syms);
			if (n == 1 && syms[0] == sym) {
				*code = k;
				*level = want;
				return true;
			}
		}
	}
	return false;
}

/* the compositor does not work out modifiers for a virtual keyboard */
static void send_key(xkb_keycode_t code, bool down) {
	zwp_virtual_keyboard_v1_key(keyboard, now_ms(), code - 8,
		down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
	enum xkb_state_component changed = xkb_state_update_key(state, code,
		down ? XKB_KEY_DOWN : XKB_KEY_UP);
	if (changed) {
		zwp_virtual_keyboard_v1_modifiers(keyboard,
			xkb_state_serialize_mods(state, XKB_STATE_MODS_DEPRESSED),
			xkb_state_serialize_mods(state, XKB_STATE_MODS_LATCHED),
			xkb_state_serialize_mods(state, XKB_STATE_MODS_LOCKED),
			xkb_state_serialize_layout(state, XKB_STATE_LAYOUT_EFFECTIVE));
	}
	wl_display_roundtrip(display);
	pause_ms(12);
}

static bool tap(xkb_keysym_t sym) {
	xkb_keycode_t code, shift;
	int level, unused;
	if (!find_key(sym, &code, &level)) {
		return false;
	}
	bool shifted = level == 1 && find_key(XKB_KEY_Shift_L, &shift, &unused);
	if (shifted) {
		send_key(shift, true);
	}
	send_key(code, true);
	send_key(code, false);
	if (shifted) {
		send_key(shift, false);
	}
	return true;
}

static bool hold(const char *name, bool down) {
	xkb_keysym_t sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
	xkb_keycode_t code;
	int level;
	if (sym == XKB_KEY_NoSymbol || !find_key(sym, &code, &level)) {
		return false;
	}
	send_key(code, down);
	return true;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: vkey command...\n");
		return 2;
	}
	display = wl_display_connect(NULL);
	if (!display) {
		fprintf(stderr, "vkey: no Wayland display\n");
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!manager || !seat) {
		fprintf(stderr, "vkey: the compositor has no virtual keyboard\n");
		return 1;
	}

	struct xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	keymap = xkb_keymap_new_from_names(context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
	if (!keymap) {
		fprintf(stderr, "vkey: no keymap\n");
		return 1;
	}
	state = xkb_state_new(keymap);
	char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
	size_t size = strlen(text) + 1;
	int fd = memfd_create("vkey-keymap", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, size) < 0) {
		return 1;
	}
	void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	memcpy(map, text, size);
	munmap(map, size);
	free(text);

	keyboard = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(manager, seat);
	zwp_virtual_keyboard_v1_keymap(keyboard, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
		fd, size);
	close(fd);
	wl_display_roundtrip(display);
	pause_ms(50);

	for (int i = 1; i < argc; ++i) {
		const char *cmd = argv[i];
		const char *arg = i + 1 < argc ? argv[i + 1] : NULL;
		bool ok = true;
		if (!strcmp(cmd, "type") && arg) {
			for (const char *p = arg; *p; ++p) {
				/* Latin-1 keysyms have the character's own code */
				xkb_keysym_t sym = (unsigned char)*p;
				if (*p == '\n') sym = XKB_KEY_Return;
				if (*p == '\t') sym = XKB_KEY_Tab;
				if (!tap(sym)) {
					fprintf(stderr, "vkey: no key for '%c'\n", *p);
				}
			}
			++i;
		} else if (!strcmp(cmd, "key") && arg) {
			xkb_keysym_t sym = xkb_keysym_from_name(arg, XKB_KEYSYM_NO_FLAGS);
			ok = sym != XKB_KEY_NoSymbol && tap(sym);
			++i;
		} else if (!strcmp(cmd, "down") && arg) {
			ok = hold(arg, true);
			++i;
		} else if (!strcmp(cmd, "up") && arg) {
			ok = hold(arg, false);
			++i;
		} else if (!strcmp(cmd, "sleep") && arg) {
			wl_display_roundtrip(display);
			pause_ms(atoi(arg));
			++i;
		} else {
			fprintf(stderr, "vkey: bad command '%s'\n", cmd);
			return 2;
		}
		if (!ok) {
			fprintf(stderr, "vkey: no such key '%s'\n", arg);
			return 2;
		}
	}
	wl_display_roundtrip(display);
	pause_ms(30);
	zwp_virtual_keyboard_v1_destroy(keyboard);
	wl_display_roundtrip(display);
	wl_display_disconnect(display);
	return 0;
}
