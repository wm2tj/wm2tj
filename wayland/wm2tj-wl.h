/*
 * wm2tj-wl — wm2tj for Wayland (prototype).
 *
 * The server skeleton started from tinywl (wlroots, CC0).  The look and the
 * mouse rules follow wm2tj (X11), which is based on wm2 by Chris Cannam.
 */
#ifndef WM2TJ_WL_H
#define WM2TJ_WL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>

/* ---- config.c ---------------------------------------------------------- */

struct menu_entry {
	char *label;
	char *command;              /* NULL for a folder */
	struct menu_entry *children;
	int child_count;
};

/* an "output" line: how to set up a monitor (Wayland only; X has xrandr) */
struct output_config {
	char *name;                 /* connector ("eDP-1") or "make model serial" */
	bool off;
	double scale;               /* 0: leave it */
	int width, height;          /* 0: the preferred mode */
	double refresh;             /* Hz, 0: any */
	bool have_pos;
	int x, y;
	int transform;              /* enum wl_output_transform, -1: leave it */
};

struct config {
	char *font;                 /* Xft / fontconfig name, as in ~/.wm2rc */
	char *menu_font;
	char *new_window;           /* terminal command, "" = find one */
	char *new_label;            /* the menu's terminal row, "none" hides it */
	char *submenu_prefix;
	char *search_label;         /* "none": no search row */
	char *submenu_style;        /* "cascade", or "replace": in the menu's place */
	bool everything_on_root;    /* all windows on the menu, not just hidden */

	char *menu_foreground;
	char *menu_background;
	char *menu_borders;         /* "auto": the tab's colour */

	struct menu_entry *menu;    /* menu / submenu lines */
	int menu_count;

	bool click_to_focus;
	bool raise_on_focus;
	bool tap_to_click;          /* touchpads; Wayland only (X has xorg.conf) */
	bool natural_scroll;

	char *tab_foreground;
	char *tab_background;
	char *frame_background;
	char *button_background;
	char *borders;              /* colour or "none" */
	char *tab_gloss;            /* colour or "none" */
	char *left_line;            /* "auto", "none" or a colour */
	char *tab_gloss_shade;      /* deep side of a glossy tab: "auto", "none" or a colour */
	char *tab_texture;          /* flat tab only: none, marble, titanium, titanium_gold, glitter */
	char *tab_texture_colour;   /* the marble's veins */

	int frame_thickness;        /* "border" in ~/.wm2rc */
	int tab_length;             /* 0 = fit to the title */
	int tab_width;
	int double_click_time;      /* ms */
	int destroy_window_delay;   /* ms: the close button held this long kills */

	bool auto_raise;            /* focus and raise where the pointer rests */
	int auto_raise_delay, pointer_stopped_delay;    /* ms */

	int desktops;               /* 1..DESKTOPS_MAX */
	bool dynamic_desktops;      /* always one empty desktop at the end */
	int edge_flip_delay;        /* ms at the screen's edge, 0: off */
	int edge_flip_slide;        /* ms, 0: at once */

	/* Wayland only from here on (under X11 other programs do these) */
	int swipe_fingers;          /* touchpad swipe between desktops, 0: off */
	bool swipe_reverse;
	bool disable_while_typing;
	bool click_finger;          /* two fingers click right, three middle */
	double pointer_speed;       /* -1 .. 1 */
	char *lock_command;         /* Super+L, and when a locker died */
	struct output_config *outputs;
	int output_count;
};

#define DESKTOPS_MAX 16

extern struct config config;

void config_load(void);
bool config_reload_menu(void);
/* X11 colour names (#rgb, #rrggbb, grayNN, rgb.txt names) to 0..1 floats */
bool color_parse(const char *name, float rgba[4]);

/* ---- deco.c ------------------------------------------------------------ */

enum deco_part {
	DECO_NONE = 0,
	DECO_TAB,           /* tab and the strip along the top: move, double-click */
	DECO_BUTTON,        /* square at the top of the tab: close */
	DECO_FRAME,         /* frame of the active window: move */
	DECO_RESIZE_H,      /* top right of the frame: width */
	DECO_RESIZE_V,      /* bottom left of the frame: height */
	DECO_RESIZE,        /* triangle in the bottom right corner: both */
};

#define DECO_NRECTS 16

struct deco {
	struct wlr_scene_tree *tree;        /* origin = top left of the frame */
	struct wlr_scene_buffer *tab;
	struct wlr_scene_buffer *resize;    /* over the client, bottom right */
	struct wlr_scene_rect *rects[DECO_NRECTS];

	char *label;                        /* as drawn (title or fallback) */
	int tab_height;
	int w, h;                           /* client size it was laid out for */
	bool active, transient, shown;
	bool drawn_active;
	int drawn_tab_height;
	char *drawn_label;
	/* titanium tabs: the strip along the top and the left line shade
	 * from one end to the other (Border::frameTexture) */
	struct wlr_scene_buffer *strip_tex, *edge_tex;
	int drawn_strip_w, drawn_edge_h;
};

struct view;

void deco_init(void);                           /* after config_load() */
/* buffers (tabs, menus) are drawn this much finer than their size on the
 * layout: the largest scale of the monitors.  True if it changed. */
bool deco_set_scale(double scale);
double deco_scale(void);
void deco_create(struct view *view);
void deco_destroy(struct view *view);
/* lay the frame out again for the view's size, title and focus */
void deco_update(struct view *view);
/* the look changed (SIGHUP): draw everything again */
void deco_redraw(struct view *view);
/* where the client sits inside the frame */
int deco_x_indent(const struct view *view);
int deco_y_indent(const struct view *view);
/* fx, fy: relative to the top left of the frame */
enum deco_part deco_part_at(const struct view *view, int fx, int fy);
/* a press on the close button counts if it is let go this near it */
#define BUTTON_SLOP 8
bool deco_near_button(const struct view *view, int fx, int fy);

/* ---- wm2tj-wl.c -------------------------------------------------------- */

struct server;
struct layer_surface;
struct menu;
struct ime;
struct wlr_keyboard;
struct wlr_input_device;
struct wlr_output;

struct view;

/* What differs between an xdg-shell window (xdg.c) and an X11 one
 * (xwayland.c).  Everything else about a window is in wm2tj-wl.c. */
struct view_impl {
	const char *kind;                   /* "xdg" or "x11", for the state dump */
	const char *(*title)(const struct view *view);
	/* optional: the program (xdg app_id, X11 WM_CLASS), for the bar */
	const char *(*app_id)(const struct view *view);
	struct wlr_surface *(*surface)(const struct view *view);
	bool (*has_parent)(const struct view *view);
	/* is view a dialog of parent */
	bool (*is_child_of)(const struct view *view, const struct view *parent);
	/* 0 where the client sets no limit */
	void (*size_limits)(const struct view *view,
		int *min_w, int *min_h, int *max_w, int *max_h);
	void (*set_activated)(struct view *view, bool activated);
	/* ask the client for this size; view_resized() follows once it has drawn */
	void (*set_size)(struct view *view, int w, int h);
	/* view->maximized or view->fullscreen changed */
	void (*set_state)(struct view *view);
	void (*close)(struct view *view);
	/* the client does not answer: end it without asking */
	void (*kill)(struct view *view);
	/* optional: view->hidden or view->sticky changed */
	void (*set_hidden)(struct view *view);
	/* optional: the window was moved, came to the top */
	void (*moved)(struct view *view);
	void (*raised)(struct view *view);
	/* optional: round a size down to what the client can show (a terminal's
	 * whole character cells) */
	void (*snap_size)(const struct view *view, int *w, int *h);
};

struct view {
	struct wl_list link;                /* server.views, top first */
	struct server *server;
	const struct view_impl *impl;

	struct wlr_scene_tree *scene_tree;  /* at x, y */
	struct wlr_scene_tree *surface_tree;/* the client's surface, in scene_tree */
	struct deco deco;

	int x, y;                           /* layout coords of the client area */
	int w, h;                           /* client size (window geometry) */
	bool mapped;
	bool hidden;                        /* on the menu, not on the screen */
	int desktop;                        /* 0 .. server.desktop_count - 1 */
	bool sticky;                        /* on every desktop */
	int slide_from, slide_to;           /* desktop.c: while desktops slide */
	bool sliding;
	bool active;
	bool maximized, fullscreen;
	bool have_restore;
	struct wlr_box restore;
	struct toplevel *toplevel;          /* on the bar's list (taskbar.c) */
};

enum cursor_mode {
	CURSOR_PASSTHROUGH,
	CURSOR_TAB,         /* button down on a tab: a move once it travels */
	CURSOR_MOVE,
	CURSOR_RESIZE,
	CURSOR_BUTTON,      /* button down on the close button */
};

/* how far a press on the tab may wander and still count as a click */
#define DRAG_THRESHOLD 3

struct server {
	struct wl_display *wl_display;
	struct wlr_backend *backend;
	struct wlr_session *session;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;

	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	/* bottom to top.  layers[] are the four layer-shell layers. */
	struct wlr_scene_tree *layer_background;
	struct wlr_scene_tree *layers[4];       /* background and bottom go here, */
	struct wlr_scene_tree *layer_views;
	/* top and overlay here */
	struct wlr_scene_tree *layer_fullscreen;/* a fullscreen window covers bars */
	struct wlr_scene_tree *layer_unmanaged; /* X11 menus, tooltips, docks */
	struct wlr_scene_tree *layer_overlay;   /* drag icons, menus */
	struct wlr_scene_tree *layer_lock;      /* over it all, while locked */
	struct wlr_scene_rect *background;

	struct wlr_layer_shell_v1 *layer_shell;
	struct wl_listener new_layer_surface;
	struct wl_list layer_surfaces;
	struct layer_surface *focused_layer;    /* a bar or launcher has the keys */

	struct wlr_compositor *compositor;
	struct wlr_xdg_shell *xdg_shell;
	struct wl_listener new_xdg_toplevel;
	struct wl_listener new_xdg_popup;
	struct wl_listener new_xdg_decoration;
	struct wl_list views;                   /* top first */
	struct wl_list hidden;                  /* hidden windows, on the menu */
	int current_desktop, desktop_count;
	bool locked;                            /* session.c: only the lock shows */
	struct view *active_view;
	struct menu *menu;                      /* the menu, while it is up */

	struct wlr_xwayland *xwayland;          /* NULL: no X11 programs */
	struct wl_listener xwayland_ready;
	struct wl_listener new_xwayland_surface;
	/* an X11 window outside our management (dmenu and the like) that
	 * asked for the keys while it is up */
	struct wlr_surface *unmanaged_focus;
	struct ime *ime;                        /* input method relay */

	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *cursor_mgr;
	struct wl_listener cursor_motion;
	struct wl_listener cursor_motion_absolute;
	struct wl_listener cursor_button;
	struct wl_listener cursor_axis;
	struct wl_listener cursor_frame;
	struct wl_listener request_set_shape;

	struct wlr_seat *seat;
	struct wl_listener new_input;
	struct wl_listener new_virtual_keyboard;
	struct wl_listener new_virtual_pointer;
	struct wl_listener request_cursor;
	struct wl_listener request_set_selection;
	struct wl_listener request_set_primary_selection;
	struct wl_listener request_start_drag;
	struct wl_listener start_drag;
	struct wl_list keyboards;

	enum cursor_mode cursor_mode;
	struct view *grabbed_view;
	uint32_t grab_button;                   /* letting this one go ends it */
	double grab_x, grab_y;                  /* cursor at the press */
	struct wlr_box grab_box;                /* client area at the press */
	uint32_t resize_edges;
	bool moved;
	struct wl_event_source *button_timer;   /* the close button, held long */
	bool button_kill;
	struct wl_event_source *raise_timer;    /* auto_raise */
	struct view *raise_view;

	/* a button held down on a client keeps the pointer with that surface */
	bool press_locked;
	double press_origin_x, press_origin_y;  /* layout coords of the surface */

	struct view *last_tab_view;             /* double-click on the tab */
	uint32_t last_tab_time;

	struct wlr_scene_tree *drag_icon;
	struct wl_listener drag_destroy;

	struct wl_event_source *dump_signal;
	struct wl_event_source *reload_signal;  /* SIGHUP: read ~/.wm2rc again */
	struct wl_list pointers;                /* struct pointer, for SIGHUP */
	int touch_devices;
	struct wlr_foreign_toplevel_manager_v1 *toplevel_manager;

	struct wlr_output_layout *output_layout;
	struct wl_list outputs;
	struct wl_listener new_output;
	struct wl_listener layout_change;

	int placed;                             /* windows placed so far */
};

struct output {
	struct wl_list link;
	struct server *server;
	struct wlr_output *wlr_output;
	struct wlr_box usable;              /* what bars leave, layout coords */
	bool powered_off;                   /* wlr-output-power: dark, still there */
	bool lock_shown;                    /* the lock screen has been drawn */
	struct wl_listener frame;
	struct wl_listener bind;
	struct wl_listener request_state;
	struct wl_listener destroy;
};

void spawn(const char *command);
void spawn_terminal(void);

/* a window's life, called from xdg.c and xwayland.c */
void view_init(struct view *view, struct server *server,
	const struct view_impl *impl);
/* where a new window goes */
enum view_place {
	VIEW_PLACE_AUTO,        /* we choose */
	VIEW_PLACE_FRAME,       /* view->x, y: where the corner of the frame goes */
	VIEW_PLACE_CLIENT,      /* view->x, y: where the client area goes */
};

/* scene_tree, surface_tree and w, h are ready: put it on the screen */
void view_map(struct view *view, enum view_place place);
/* off the screen and off the lists; the scene nodes are the caller's */
void view_unmap(struct view *view);
/* the client's content now has this size */
void view_resized(struct view *view, int w, int h);
void view_set_position(struct view *view, int x, int y);
/* a program moves its own window (X11): let it, as long as the frame stays
 * within reach and out from under a bar.  x, y: the client area. */
void view_request_position(struct view *view, int x, int y);
/* the client asks (its own title bar was grabbed); a button must be down */
void view_begin_move(struct view *view);
void view_begin_resize(struct view *view, uint32_t edges);
void view_set_maximized(struct view *view, bool maximized);
void view_set_fullscreen(struct view *view, bool fullscreen);

void view_raise(struct view *view);
/* unhide, go to its desktop, raise and focus */
void view_bring_forward(struct view *view);
/* on the screen now: not hidden, and on this desktop */
bool view_shown(const struct view *view);
void view_hide(struct view *view);
void view_unhide(struct view *view);
/* work out again what is under the pointer */
void server_pointer_refresh(struct server *server);
void focus_view(struct view *view);
/* keyboard focus back to the active window (after a launcher goes away) */
void server_refocus(struct server *server);
/* the only way a surface gets the keyboard; refused while locked */
void server_keyboard_enter(struct server *server, struct wlr_surface *surface);
/* the active window is gone from the screen: the next one down */
void server_focus_top(struct server *server);
void server_deactivate(struct server *server);
/* the pointer's buttons, whatever device they come from */
void server_button(struct server *server, uint32_t time, uint32_t button,
	bool pressed);
void server_motion(struct server *server, uint32_t time);
void server_cancel_grab(struct server *server);
struct view *server_view_at(struct server *server, double lx, double ly,
	struct wlr_surface **surface, double *sx, double *sy,
	enum deco_part *part, struct layer_surface **layer);
/* the pointer (or a pen) is over this window: focus_follows, auto_raise */
void server_hover(struct server *server, struct view *view);
/* a press on a client's surface: raise, focus */
void server_press_client(struct server *server, struct view *view,
	struct layer_surface *layer);
void server_update_capabilities(struct server *server);
/* a bar came or went: maximized windows follow, none sits under it */
void server_usable_changed(struct server *server);
/* struck by the bars of the X side too (xwayland.c) */
struct output *output_at(struct server *server, double lx, double ly);
struct output *output_at_cursor(struct server *server);
/* the monitor at a point: all of it, or (usable) what the bars leave */
void server_output_box(struct server *server, int lx, int ly, bool usable,
	struct wlr_box *box);

const char *view_title(const struct view *view);
struct wlr_surface *view_surface(const struct view *view);
bool view_is_transient(const struct view *view);
bool view_is_fixed_size(const struct view *view);

/* ---- output.c ---------------------------------------------------------- */

void outputs_init(struct server *server);
void outputs_finish(struct server *server);
void outputs_reload(struct server *server);     /* SIGHUP */
/* somebody touched something: screens that were switched off come back */
void outputs_wake(struct server *server);
void outputs_dump(struct server *server, FILE *f);

/* ---- desktop.c --------------------------------------------------------- */

void desktops_init(struct server *server);
void desktops_finish(struct server *server);
void desktop_switch(struct server *server, int desktop);
/* a window (with its dialogs) to another desktop, without going there */
void view_to_desktop(struct view *view, int desktop);
/* windows came or went: with dynamic_desktops the count follows */
void desktops_update(struct server *server);
/* a window is being dragged; side: -1 / 1 held against that edge, 0 not */
void desktop_drag_edge(struct server *server, int side);
bool desktop_sliding(void);
void desktop_view_gone(struct view *view);

/* ---- workspace.c (ext-workspace-v1) ------------------------------------ */

void workspaces_init(struct server *server);
void workspaces_update(struct server *server);
void workspaces_output_bound(struct server *server,
	struct wlr_output *output, struct wl_resource *resource);

/* ---- session.c --------------------------------------------------------- */

void session_init(struct server *server);
void session_finish(struct server *server);
void session_activity(struct server *server);   /* a key, a button, a move */
void session_update_inhibit(struct server *server);
struct wlr_surface *session_lock_surface_at(struct server *server,
	double lx, double ly, double *sx, double *sy);
bool session_is_lock_surface(struct server *server, struct wlr_surface *surface);
/* the keyboard to the lock screen */
void session_refocus(struct server *server);
void session_outputs_changed(struct server *server);
void session_output_drawn(struct output *output);
void session_dump(struct server *server, FILE *f);

/* ---- input.c ----------------------------------------------------------- */

void input_init(struct server *server);
void input_finish(struct server *server);
void input_new_touch(struct server *server, struct wlr_input_device *device);
void input_new_tablet(struct server *server, struct wlr_input_device *device);
void input_cancel(struct server *server);       /* the screen was locked */

/* ---- xdg.c ------------------------------------------------------------- */

void xdg_init(struct server *server);
void xdg_finish(struct server *server);

/* ---- xwayland.c -------------------------------------------------------- */

void xwayland_init(struct server *server);      /* after the seat exists */
void xwayland_finish(struct server *server);
void xwayland_dump(struct server *server, FILE *f);
/* docks on the X side reserve room too */
void xwayland_apply_struts(struct server *server, const struct wlr_box *full,
	struct wlr_box *usable);
void xwayland_update_desktops(struct server *server);
void xwayland_update_workarea(struct server *server);

/* ---- menu.c ------------------------------------------------------------ */

void menu_init(void);                           /* after deco_init() */
void menu_open(struct server *server);          /* at the pointer */
void menu_close(struct server *server);
void menu_motion(struct server *server);
void menu_press(struct server *server);
void menu_key(struct server *server, uint32_t sym, const char *utf8);
void menu_view_gone(struct server *server, struct view *view);
/* the input method types into the search row */
bool menu_wants_text(struct server *server);
void menu_text(struct server *server, const char *text);
void menu_preedit(struct server *server, const char *text);
/* the text cursor in the search row, on the layout */
bool menu_cursor_box(struct server *server, struct wlr_box *box);
void menu_dump(struct server *server, FILE *f);

/* ---- ime.c ------------------------------------------------------------- */

void ime_init(struct server *server);           /* after the seat exists */
void ime_finish(struct server *server);
void ime_dump(struct server *server, FILE *f);
/* the menu's search row is being typed into, or no longer */
void ime_menu(struct server *server, bool on);
/* keys the input method sends on, already repeated by it */
bool ime_owns_keyboard(struct server *server, struct wlr_keyboard *keyboard);
/* true: the input method took it, the program must not see it */
bool ime_handle_key(struct server *server, struct wlr_keyboard *keyboard,
	uint32_t time, uint32_t key, uint32_t state);
bool ime_handle_modifiers(struct server *server, struct wlr_keyboard *keyboard);

/* ---- taskbar.c -------------------------------------------------------- */

void taskbar_init(struct server *server);
/* onto the bar's list (not dialogs), off it, and its title / state again */
void taskbar_add(struct view *view);
void taskbar_remove(struct view *view);
void taskbar_update(struct view *view);
/* which monitors' bars should list it: none while on another desktop */
void taskbar_update_outputs(struct view *view);

/* ---- layer.c ----------------------------------------------------------- */

void layers_init(struct server *server);
void layers_arrange(struct output *output);
void layers_output_destroyed(struct output *output);
/* the layer surface a wl_surface (or a popup of it) belongs to, or NULL */
struct layer_surface *layer_surface_from_surface(struct wlr_surface *surface);
struct wlr_scene_tree *layer_scene_tree(struct layer_surface *layer);
/* a click landed on (or off) a layer surface: who gets the keyboard */
/* the keys back to the bar or launcher that holds them */
void layers_refocus(struct server *server);
void layers_handle_click(struct server *server, struct layer_surface *layer);

#endif
