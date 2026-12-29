/*
 * Reads the settings and the menu from ~/.wm2rc, the same file and the same
 * keys as wm2tj (X11).  Keys this version does not know are skipped without
 * complaint.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wm2tj-wl.h"

struct config config;

/* the file as last read: the menu is read again when this changes */
static char rc_path[1024];
static struct stat rc_stat;

static void set_str(char **slot, const char *value) {
	free(*slot);
	*slot = strdup(value);
}

static void free_menu(struct menu_entry *items, int count) {
	for (int i = 0; i < count; ++i) {
		free(items[i].label);
		free(items[i].command);
		free_menu(items[i].children, items[i].child_count);
	}
	free(items);
}

static int append_entry(struct menu_entry **list, int *count,
		const char *label, const char *command) {
	*list = realloc(*list, (*count + 1) * sizeof(**list));
	struct menu_entry *entry = &(*list)[*count];
	entry->label = strdup(label);
	entry->command = command ? strdup(command) : NULL;
	entry->children = NULL;
	entry->child_count = 0;
	return (*count)++;
}

/* what config_reload_menu() reads again; same defaults as wm/Config.C */
static void set_menu_defaults(void) {
	set_str(&config.new_window, "");
	set_str(&config.new_label, "Terminal");
	set_str(&config.submenu_prefix, "");
	set_str(&config.search_label, "Search...");
	set_str(&config.submenu_style, "cascade");
	config.everything_on_root = false;
}

static void set_defaults(void) {
	/* same defaults as wm/Config.C */
	set_str(&config.font, "Noto Sans CJK JP:style=Bold:pixelsize=13");
	set_str(&config.menu_font, "Hack-11");
	set_menu_defaults();
	set_str(&config.menu_foreground, "black");
	set_str(&config.menu_background, "gray80");
	set_str(&config.menu_borders, "auto");
	config.click_to_focus = false;
	config.raise_on_focus = false;
	config.tap_to_click = true;
	config.natural_scroll = false;
	set_str(&config.tab_foreground, "white");
	set_str(&config.tab_background, "gray80");
	set_str(&config.frame_background, "black");
	set_str(&config.button_background, "#1a4f9c");
	set_str(&config.borders, "black");
	set_str(&config.tab_gloss, "#2a7de1");
	set_str(&config.left_line, "auto");
	set_str(&config.tab_gloss_shade, "auto");
	set_str(&config.tab_texture, "none");
	set_str(&config.tab_texture_colour, "#25272b");
	config.frame_thickness = 7;
	config.tab_length = 300;
	config.tab_width = 32;
	config.double_click_time = 1300;
	config.destroy_window_delay = 1500;
	config.auto_raise = false;
	config.auto_raise_delay = 400;
	config.pointer_stopped_delay = 80;
	config.desktops = 1;
	config.dynamic_desktops = false;
	config.edge_flip_delay = 500;
	config.edge_flip_slide = 200;
	config.swipe_fingers = 3;
	config.swipe_reverse = false;
	config.disable_while_typing = true;
	config.click_finger = false;
	config.pointer_speed = 0;
	set_str(&config.lock_command, "swaylock -f");
	for (int i = 0; i < config.output_count; ++i) {
		free(config.outputs[i].name);
	}
	free(config.outputs);
	config.outputs = NULL;
	config.output_count = 0;
}

static char *skip_ws(char *p) {
	while (*p && isspace((unsigned char)*p)) {
		++p;
	}
	return p;
}

/* a bare word or a "quoted string"; NULL at the end of the line */
static char *read_token(char *p, char **out) {
	p = skip_ws(p);
	if (!*p || *p == '#') {
		*out = NULL;
		return p;
	}
	if (*p == '"') {
		*out = ++p;
		while (*p && *p != '"') {
			++p;
		}
	} else {
		*out = p;
		while (*p && !isspace((unsigned char)*p)) {
			++p;
		}
	}
	if (*p) {
		*p++ = '\0';
	}
	return p;
}

/* the rest of the line as it is, quotes included: a menu command */
static char *read_rest(char *p) {
	p = skip_ws(p);
	if (*p == '#') {
		*p = '\0';
	}
	char *end = p + strlen(p);
	while (end > p && isspace((unsigned char)end[-1])) {
		*--end = '\0';
	}
	return p;
}

/* the rest of the line for new_window and lock_command: a " # comment"
 * outside quotes is dropped, and a value that is one "quoted" string loses
 * its quotes (readCommand in wm/Config.C) */
static char *read_command(char *p) {
	p = read_rest(p);
	char quote = 0;
	for (char *s = p; *s; ++s) {
		if (quote) {
			if (*s == quote) {
				quote = 0;
			}
		} else if (*s == '"' || *s == '\'') {
			quote = *s;
		} else if (*s == '#' && s > p && isspace((unsigned char)s[-1])) {
			*s = '\0';
			break;
		}
	}
	size_t n = strlen(p);
	while (n > 0 && isspace((unsigned char)p[n - 1])) {
		p[--n] = '\0';
	}
	if (n >= 2 && p[0] == '"' && p[n - 1] == '"' && !memchr(p + 1, '"', n - 2)) {
		p[n - 1] = '\0';
		++p;
	}
	return p;
}

static bool parse_bool(const char *v) {
	return !strcasecmp(v, "true") || !strcasecmp(v, "yes") ||
		!strcasecmp(v, "on") || !strcmp(v, "1");
}

/* output "eDP-1" scale 1.5 mode 2560x1600@60 pos 0,0 transform 90 */
static bool parse_output(char *p) {
	char *name, *word, *arg;
	p = read_token(p, &name);
	if (!name) {
		return false;
	}
	struct output_config o = { .name = name, .transform = -1 };
	for (;;) {
		p = read_token(p, &word);
		if (!word) {
			break;
		}
		if (!strcmp(word, "off")) {
			o.off = true;
			continue;
		}
		p = read_token(p, &arg);
		if (!arg) {
			return false;
		}
		if (!strcmp(word, "scale")) {
			o.scale = strtod(arg, NULL);
			if (!(o.scale >= 0.5 && o.scale <= 8)) {
				return false;
			}
		} else if (!strcmp(word, "mode")) {
			if (sscanf(arg, "%dx%d@%lf", &o.width, &o.height, &o.refresh) < 2 ||
					o.width <= 0 || o.height <= 0) {
				return false;
			}
		} else if (!strcmp(word, "pos")) {
			if (sscanf(arg, "%d,%d", &o.x, &o.y) != 2) {
				return false;
			}
			o.have_pos = true;
		} else if (!strcmp(word, "transform")) {
			/* in the order of enum wl_output_transform */
			static const char *const names[] = { "normal", "90", "180", "270",
				"flipped", "flipped-90", "flipped-180", "flipped-270" };
			for (int i = 0; i < 8; ++i) {
				if (!strcmp(arg, names[i])) {
					o.transform = i;
				}
			}
			if (o.transform < 0) {
				return false;
			}
		} else {
			return false;
		}
	}
	o.name = strdup(name);
	config.outputs = realloc(config.outputs,
		(config.output_count + 1) * sizeof(o));
	config.outputs[config.output_count++] = o;
	return true;
}

static int clamp_int(int v, int lo, int hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

/* the settings that are only looked at when the menu opens; true if key is one */
static bool menu_setting(const char *key, const char *val) {
	if (!strcmp(key, "new_label")) set_str(&config.new_label, val);
	else if (!strcmp(key, "submenu_prefix")) set_str(&config.submenu_prefix, val);
	else if (!strcmp(key, "search_label")) set_str(&config.search_label, val);
	else if (!strcmp(key, "submenu_style")) set_str(&config.submenu_style, val);
	else if (!strcmp(key, "everything_on_root")) config.everything_on_root = parse_bool(val);
	else return false;
	return true;
}

/* menu_only: the file was rewritten (wm2-menu-gen, wm2tj-favorites); take the
 * menu and the settings it is made with, keep everything else */
static bool load_file(const char *path, bool menu_only) {
	FILE *f = fopen(path, "r");
	if (!f) {
		return false;
	}
	struct stat st;
	/* from before the reading: a file still being written differs from this
	 * by the next menu, and is read again then */
	if (fstat(fileno(f), &st) == 0) {
		rc_stat = st;
	}
	snprintf(rc_path, sizeof(rc_path), "%s", path);

	free_menu(config.menu, config.menu_count);
	config.menu = NULL;
	config.menu_count = 0;
	struct { struct menu_entry **list; int *count; } stack[16];
	int top = 0;
	stack[0].list = &config.menu;
	stack[0].count = &config.menu_count;

	char line[2048];
	int lineno = 0;
	while (fgets(line, sizeof(line), f)) {
		char *key, *val;
		++lineno;
		char *p = read_token(line, &key);
		if (!key) {
			continue;
		}

		/* menu "Label" command ...   submenu "Label" {   } */
		if (!strcmp(key, "menu") || !strcmp(key, "submenu")) {
			bool folder = key[0] == 's';
			char *label;
			p = read_token(p, &label);
			char *rest = label ? read_rest(p) : NULL;
			if (!label || !*rest || (folder && strcmp(rest, "{"))) {
				fprintf(stderr, "wm2tj-wl: %s:%d: bad '%s' line\n",
					path, lineno, key);
				continue;
			}
			int at = append_entry(stack[top].list, stack[top].count,
				label, folder ? NULL : rest);
			if (folder && top + 1 < 16) {
				struct menu_entry *parent = &(*stack[top].list)[at];
				++top;
				stack[top].list = &parent->children;
				stack[top].count = &parent->child_count;
			}
			continue;
		}
		if (!strcmp(key, "}")) {
			if (top > 0) {
				--top;
			}
			continue;
		}
		if (!strcmp(key, "new_window")) {
			set_str(&config.new_window, read_command(p));
			continue;
		}
		if (menu_only) {
			read_token(p, &val);
			if (val) {
				menu_setting(key, val);
			}
			continue;
		}

		if (!strcmp(key, "output")) {
			if (!parse_output(p)) {
				fprintf(stderr, "wm2tj-wl: %s:%d: bad 'output' line\n",
					path, lineno);
			}
			continue;
		}
		if (!strcmp(key, "lock_command")) {
			set_str(&config.lock_command, read_command(p));
			continue;
		}
		read_token(p, &val);
		if (!val) {
			continue;
		}
		if (menu_setting(key, val)) continue;
		else if (!strcmp(key, "font")) set_str(&config.font, val);
		else if (!strcmp(key, "menufont")) set_str(&config.menu_font, val);
		else if (!strcmp(key, "menu_foreground")) set_str(&config.menu_foreground, val);
		else if (!strcmp(key, "menu_background")) set_str(&config.menu_background, val);
		else if (!strcmp(key, "menu_borders")) set_str(&config.menu_borders, val);
		else if (!strcmp(key, "click_to_focus")) config.click_to_focus = parse_bool(val);
		else if (!strcmp(key, "raise_on_focus")) config.raise_on_focus = parse_bool(val);
		else if (!strcmp(key, "tap_to_click")) config.tap_to_click = parse_bool(val);
		else if (!strcmp(key, "natural_scroll")) config.natural_scroll = parse_bool(val);
		else if (!strcmp(key, "tab_foreground")) set_str(&config.tab_foreground, val);
		else if (!strcmp(key, "tab_background")) set_str(&config.tab_background, val);
		else if (!strcmp(key, "frame_background")) set_str(&config.frame_background, val);
		else if (!strcmp(key, "button_background")) set_str(&config.button_background, val);
		else if (!strcmp(key, "borders")) set_str(&config.borders, val);
		else if (!strcmp(key, "tab_gloss")) set_str(&config.tab_gloss, val);
		else if (!strcmp(key, "left_line")) set_str(&config.left_line, val);
		else if (!strcmp(key, "tab_gloss_shade")) set_str(&config.tab_gloss_shade, val);
		else if (!strcmp(key, "tab_texture")) set_str(&config.tab_texture, val);
		else if (!strcmp(key, "tab_texture_colour")) set_str(&config.tab_texture_colour, val);
		else if (!strcmp(key, "border")) {
			int n = atoi(val);
			config.frame_thickness = n < 4 ? 4 : n;
		}
		else if (!strcmp(key, "tab_length")) config.tab_length = atoi(val);
		else if (!strcmp(key, "tab_width")) config.tab_width = atoi(val);
		else if (!strcmp(key, "double_click_time")) config.double_click_time = atoi(val);
		else if (!strcmp(key, "destroy_window_delay")) config.destroy_window_delay = atoi(val);
		else if (!strcmp(key, "auto_raise")) config.auto_raise = parse_bool(val);
		else if (!strcmp(key, "auto_raise_delay")) config.auto_raise_delay = clamp_int(atoi(val), 1, 60000);
		else if (!strcmp(key, "pointer_stopped_delay")) config.pointer_stopped_delay = clamp_int(atoi(val), 1, 60000);
		else if (!strcmp(key, "desktops")) config.desktops = clamp_int(atoi(val), 1, DESKTOPS_MAX);
		else if (!strcmp(key, "dynamic_desktops")) config.dynamic_desktops = parse_bool(val);
		else if (!strcmp(key, "edge_flip_delay")) config.edge_flip_delay = clamp_int(atoi(val), 0, 60000);
		else if (!strcmp(key, "edge_flip_slide")) config.edge_flip_slide = clamp_int(atoi(val), 0, 5000);
		else if (!strcmp(key, "swipe_fingers")) config.swipe_fingers = clamp_int(atoi(val), 0, 5);
		else if (!strcmp(key, "swipe_reverse")) config.swipe_reverse = parse_bool(val);
		else if (!strcmp(key, "disable_while_typing")) config.disable_while_typing = parse_bool(val);
		else if (!strcmp(key, "click_finger")) config.click_finger = parse_bool(val);
		else if (!strcmp(key, "pointer_speed")) {
			double v = strtod(val, NULL);
			config.pointer_speed = v < -1 ? -1 : v > 1 ? 1 : v;
		}
		/* prod_shape works round an X server; there is no shape here */
	}
	fclose(f);
	/* the three ways to focus exclude each other, as in wm/Config.C */
	if (config.click_to_focus || config.raise_on_focus) {
		config.auto_raise = false;
	}
	return true;
}

/* the file to read: WM2TJ_RC (for tests), ~/.wm2rc, the system's */
static bool find_rc(char *path, size_t size) {
	const char *rc = getenv("WM2TJ_RC");
	if (rc && *rc) {
		snprintf(path, size, "%s", rc);
		return access(path, R_OK) == 0;
	}
	const char *home = getenv("HOME");
	if (home) {
		snprintf(path, size, "%s/.wm2rc", home);
		if (access(path, R_OK) == 0) {
			return true;
		}
	}
	snprintf(path, size, "/etc/xdg/wm2tj/wm2rc");
	return access(path, R_OK) == 0;
}

void config_load(void) {
	char path[1024];
	set_defaults();
	if (find_rc(path, sizeof(path))) {
		load_file(path, false);
	}
}

/* wm2ReloadMenu: at menu open, take a rewritten file's menu (no restart).
 * The file is looked for again: wm2-menu-gen may just have made it. */
bool config_reload_menu(void) {
	char path[1024];
	struct stat st;
	if (!find_rc(path, sizeof(path)) || stat(path, &st) != 0) {
		return false;
	}
	if (!strcmp(path, rc_path) && st.st_ino == rc_stat.st_ino &&
			st.st_size == rc_stat.st_size &&
			st.st_mtim.tv_sec == rc_stat.st_mtim.tv_sec &&
			st.st_mtim.tv_nsec == rc_stat.st_mtim.tv_nsec) {
		return false;
	}
	/* a line taken out of the file goes back to its default */
	set_menu_defaults();
	return load_file(path, true);
}

/* ---- colours ----------------------------------------------------------- */

static int hex_digit(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	c = tolower((unsigned char)c);
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

static void set_rgb(float rgba[4], double r, double g, double b) {
	rgba[0] = r;
	rgba[1] = g;
	rgba[2] = b;
	rgba[3] = 1.0f;
}

/* "gray 80" and "Gray80" are the same name in rgb.txt */
static bool same_name(const char *a, const char *b) {
	for (;;) {
		while (*a == ' ') ++a;
		while (*b == ' ') ++b;
		if (!*a || !*b) {
			return !*a && !*b;
		}
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
			return false;
		}
		++a;
		++b;
	}
}

static bool rgb_txt(const char *name, float rgba[4]) {
	static const char *const files[] = {
		"/usr/share/X11/rgb.txt", "/etc/X11/rgb.txt",
		"/usr/share/emacs/etc/rgb.txt", NULL,
	};
	for (int i = 0; files[i]; ++i) {
		FILE *f = fopen(files[i], "r");
		if (!f) {
			continue;
		}
		char line[256];
		bool found = false;
		while (!found && fgets(line, sizeof(line), f)) {
			int r, g, b, n = 0;
			if (sscanf(line, "%d %d %d %n", &r, &g, &b, &n) < 3 || !n) {
				continue;
			}
			line[strcspn(line, "\r\n")] = '\0';
			if (same_name(line + n, name)) {
				set_rgb(rgba, r / 255.0, g / 255.0, b / 255.0);
				found = true;
			}
		}
		fclose(f);
		if (found) {
			return true;
		}
	}
	return false;
}

bool color_parse(const char *name, float rgba[4]) {
	if (!name || !*name) {
		return false;
	}
	if (*name == '#') {
		size_t len = strlen(name + 1);
		if (len != 3 && len != 6 && len != 12) {
			return false;
		}
		size_t per = len / 3;
		double c[3];
		for (int i = 0; i < 3; ++i) {
			unsigned v = 0, max = 0;
			for (size_t k = 0; k < per; ++k) {
				int d = hex_digit(name[1 + i * per + k]);
				if (d < 0) {
					return false;
				}
				v = v * 16 + d;
				max = max * 16 + 15;
			}
			c[i] = (double)v / max;
		}
		set_rgb(rgba, c[0], c[1], c[2]);
		return true;
	}
	if (rgb_txt(name, rgba)) {
		return true;
	}

	/* no rgb.txt on this machine: the names the themes use */
	static const struct { const char *name; unsigned rgb; } basic[] = {
		{"black", 0x000000}, {"white", 0xffffff}, {"red", 0xff0000},
		{"green", 0x00ff00}, {"blue", 0x0000ff}, {"yellow", 0xffff00},
		{"cyan", 0x00ffff}, {"magenta", 0xff00ff}, {"gray", 0xbebebe},
		{"grey", 0xbebebe}, {"orange", 0xffa500}, {"navy", 0x000080},
	};
	for (size_t i = 0; i < sizeof(basic) / sizeof(basic[0]); ++i) {
		if (same_name(basic[i].name, name)) {
			set_rgb(rgba, ((basic[i].rgb >> 16) & 255) / 255.0,
				((basic[i].rgb >> 8) & 255) / 255.0,
				(basic[i].rgb & 255) / 255.0);
			return true;
		}
	}
	if ((!strncasecmp(name, "gray", 4) || !strncasecmp(name, "grey", 4)) &&
			isdigit((unsigned char)name[4])) {
		int n = atoi(name + 4);
		if (n < 0 || n > 100) {
			return false;
		}
		/* as rgb.txt rounds them */
		double v = (int)(n * 255 / 100.0 + 0.5) / 255.0;
		set_rgb(rgba, v, v, v);
		return true;
	}
	return false;
}
