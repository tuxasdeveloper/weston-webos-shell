/* SPDX-License-Identifier: Apache-2.0 */
/*
 * webOS shell for Weston.
 *
 * Weston loads this as its shell (weston --shell=webos-shell.so). It offers the
 * webOS Wayland protocols and places windows by the same rules as
 * luna-surfacemanager with the auto UX, so webOS apps run unchanged.
 */
#ifndef WEBOS_SHELL_H
#define WEBOS_SHELL_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <libweston/desktop.h>
#include <libweston/libweston.h>
#include <libweston/shell-utils.h>

/* Bottom to top, the same stacking order as WebOSAutoViewsRoot.qml. */
enum webos_view_id {
	WEBOS_VIEW_FULLSCREEN,
	WEBOS_VIEW_OVERLAY,
	WEBOS_VIEW_HOME,
	WEBOS_VIEW_POPUP,
	WEBOS_VIEW_STATUSBAR,
	WEBOS_VIEW_KEYBOARD,
	WEBOS_VIEW_VOICE,
	WEBOS_VIEW_NOTIFICATION,
	WEBOS_VIEW_COUNT,
	WEBOS_VIEW_NONE = WEBOS_VIEW_COUNT,
};

enum webos_window_type {
	WEBOS_TYPE_CARD,
	WEBOS_TYPE_OVERLAY,
	WEBOS_TYPE_POPUP,
	WEBOS_TYPE_SYSTEM_UI,
	WEBOS_TYPE_RESTRICTED,
	WEBOS_TYPE_KEYBOARD,
	WEBOS_TYPE_OTHER,
};

#define WEBOS_APP_HOME "com.webos.app.home"
#define WEBOS_APP_STATUSBAR "com.webos.app.statusbar"

#define ARRAY_LENGTH(a) (sizeof(a) / sizeof((a)[0]))

struct webos_shell;
struct webos_window;

/* One stacking level on one display. */
struct webos_view {
	/* webos_window::view_link, newest first */
	struct wl_list windows;
	/* The window that has the focus of this level, or NULL. */
	struct webos_window *current;
	/* A closed view keeps its windows but does not show them. */
	bool open;
};

struct webos_display {
	struct webos_shell *shell;
	struct wl_list link; /* webos_shell::displays */
	/* The number that apps use as displayAffinity. */
	int id;
	struct weston_output *output;
	struct wl_listener output_destroy;
	struct weston_curtain *background;
	struct webos_view views[WEBOS_VIEW_COUNT];
	/* Runs once things have settled, see check_home(). */
	struct wl_event_source *home_check;
};

struct webos_window {
	struct webos_shell *shell;
	struct wl_list link; /* webos_shell::windows */

	struct weston_surface *surface;
	struct weston_view *view;
	struct weston_transform scale;
	struct wl_listener surface_destroy;
	struct wl_listener surface_commit;

	/* Set for xdg-shell windows only. */
	struct weston_desktop_surface *desktop_surface;
	/* Set for wl_shell windows only. */
	struct wl_resource *wl_shell_surface;
	/* Set once the client asks for the webOS role. */
	struct wl_resource *webos_shell_surface;

	/* Has a buffer. Apps may only change state while this is set. */
	bool mapped;
	/* On screen, as far as its own view is concerned. */
	bool shown;
	/* A video inside the window of another app, see foreign.c. */
	bool imported;
	/* Where it is on its display, and how much it is enlarged. */
	double placed_x, placed_y, placed_scale;
	int32_t width, height;

	struct webos_display *display;
	enum webos_view_id view_id;
	struct wl_list view_link; /* webos_view::windows */

	/* What the app told us, see wl_webos_shell_surface.set_property. */
	char *app_id;
	char *type_name;
	enum webos_window_type type;
	char *title;
	char *subtitle;
	char *params;
	int window_class;
	int display_affinity;
	bool launch_prev_app;
	bool launch_last_input_app;

	uint32_t state;
	uint32_t location_hint;
	uint32_t key_mask;
};

/* A press that started on the top or bottom edge, see hotspot.c. */
struct webos_hotspot {
	bool active;
	bool top;
	/* Far enough from the edge already. */
	bool beyond;
	int display_id;
};

struct webos_seat {
	struct webos_shell *shell;
	struct wl_list link; /* webos_shell::seats */
	struct weston_seat *seat;
	struct wl_listener destroy;
	struct wl_listener caps;
	/* The xdg-shell window that was told it is active. */
	struct webos_window *activated;

	struct webos_hotspot pointer_edge;
	struct weston_pointer_grab pointer_grab;
	struct webos_hotspot touch_edge;
	int touch_edge_id;
	const struct weston_touch_grab_interface *touch_interface;

	/* The mouse that cursor.c listens to, if there is one. */
	struct weston_pointer *pointer;
	struct wl_listener pointer_focus;
	struct wl_listener pointer_motion;
	struct wl_listener pointer_destroy;
	struct wl_listener sprite_commit;
	struct wl_listener sprite_destroy;
	/* The arrow of the system on this seat. */
	struct weston_view *arrow;
};

struct webos_shell {
	struct weston_compositor *compositor;
	struct weston_desktop *desktop;

	struct wl_list displays; /* webos_display::link, by id */
	struct wl_list windows;  /* webos_window::link, newest first */
	struct wl_list seats;    /* webos_seat::link */

	struct weston_layer background_layer;
	struct weston_layer view_layers[WEBOS_VIEW_COUNT];

	struct wl_global *wl_shell;
	struct wl_global *webos_shell;
	struct wl_global *foreign;
	struct wl_list exported; /* webos_exported::link */
	struct wl_global *surface_group;
	struct wl_list groups; /* webos_group::link */
	struct wl_global *input_manager;
	struct wl_global *tablet;
	struct wl_global *text_factory;
	struct wl_global *input_method;
	struct wl_global *input_panel;
	struct wl_listener surface_created;
	struct wl_list frame_surfaces; /* webos_frame_surface::link */
	struct wl_list frame_pending;  /* webos_frame_surface::pending_link */
	struct wl_event_source *frame_timer;
	struct wl_event_source *ready;
	struct webos_luna *luna;
	struct webos_client *client;
	struct webos_cursor *cursor;
	struct wl_list captures; /* webos_capture::link */
	struct wl_listener capture_auth;
	struct wl_list methods;	    /* webos_method::link */
	struct wl_list text_models; /* text_model::link */
	uint32_t text_serial;

	struct wl_listener destroy;
	struct wl_listener output_created;
	struct wl_listener output_resized;
	struct wl_listener output_moved;
	struct wl_listener heads_changed;
	struct wl_listener seat_created;
	struct wl_listener session;

	/* The window that gets the keys. */
	struct webos_window *focus;
};

/* shell.c */
struct webos_window *
webos_window_from_surface(struct weston_surface *surface);
struct webos_window *
webos_window_get(struct webos_shell *shell, struct weston_surface *surface);
void
webos_window_set_property(struct webos_window *window, const char *name,
			  const char *value);
void
webos_window_request_fullscreen(struct webos_window *window);
void
webos_window_layout(struct webos_window *window);
void
webos_window_update(struct weston_surface *surface);
void
webos_window_close(struct webos_window *window);
void
webos_window_set_imported(struct weston_surface *surface);

struct webos_seat *
webos_seat_from_weston(struct weston_seat *seat);
bool
webos_display_allows_keyboard(struct webos_display *display);

/* webos-shell-protocol.c */
int
webos_shell_protocol_init(struct webos_shell *shell);
void
webos_window_send_state(struct webos_window *window, uint32_t state);
void
webos_window_send_close(struct webos_window *window);

/* wl-shell-protocol.c */
int
wl_shell_protocol_init(struct webos_shell *shell);

/* foreign.c */
int
webos_foreign_init(struct webos_shell *shell);
void
webos_foreign_fini(struct webos_shell *shell);
bool
webos_foreign_is_protected(struct webos_window *window,
			   bool (*is_protected)(struct weston_surface *surface));
void
webos_foreign_restack(struct webos_window *window);
void
webos_foreign_layout(struct webos_window *window);
void
webos_foreign_window_destroyed(struct webos_window *window);

/* frame.c */
int
webos_frame_init(struct webos_shell *shell);
void
webos_frame_fini(struct webos_shell *shell);

/* hotspot.c */
void
webos_hotspot_init(struct webos_shell *shell);
void
webos_hotspot_watch_touch(struct webos_seat *seat);
void
webos_hotspot_unwatch_touch(struct webos_seat *seat);

/* input.c */
int
webos_input_init(struct webos_shell *shell);
void
webos_input_fini(struct webos_shell *shell);

/* surface-group.c */
int
webos_group_init(struct webos_shell *shell);
void
webos_group_fini(struct webos_shell *shell);
bool
webos_group_has_member(struct weston_surface *surface);
bool
webos_group_has_root(struct weston_surface *surface);

/* text.c */
int
webos_text_init(struct webos_shell *shell);
void
webos_text_fini(struct webos_shell *shell);
bool
webos_text_panel_place(struct webos_display *display,
		       struct weston_geometry *rect);
void
webos_text_panel_changed(struct webos_display *display, bool shown,
			 const struct weston_geometry *rect);
void
webos_text_dismiss(struct webos_display *display);
void
webos_text_focus_changed(struct webos_shell *shell);
void
webos_text_seat_destroyed(struct webos_shell *shell, struct weston_seat *seat);

/* ready.c */
void
webos_ready_init(struct webos_shell *shell);
void
webos_ready_fini(struct webos_shell *shell);

/* client.c */
int
webos_client_init(struct webos_shell *shell);
void
webos_client_fini(struct webos_shell *shell);

/* capture.c */
int
webos_capture_init(struct webos_shell *shell);
void
webos_capture_fini(struct webos_shell *shell);

/* cursor.c */
void
webos_cursor_draw(struct webos_shell *shell);
int
webos_cursor_init(struct webos_shell *shell);
void
webos_cursor_fini(struct webos_shell *shell);
void
webos_cursor_watch(struct webos_seat *seat);
void
webos_cursor_unwatch(struct webos_seat *seat);
int
webos_cursor_set(struct webos_shell *shell, const char *name, bool over);

/* luna.c, or no-luna.c */
int
webos_luna_init(struct webos_shell *shell);
void
webos_luna_fini(struct webos_shell *shell);
void
webos_luna_foreground_changed(struct webos_shell *shell);
void
webos_system_launch(struct webos_shell *shell, const char *app_id,
		    int display_id);

#endif
