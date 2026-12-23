/* SPDX-License-Identifier: Apache-2.0 */
/* Windows, displays, stacking and focus. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <linux/input.h>
#include <wayland-server.h>
#include <wayland-webos-shell-server-protocol.h>

#include <libweston/zalloc.h>

#include "shell.h"

#define APP_VOICE "com.webos.app.alexaauto"
#define APP_NOTIFICATION "com.webos.app.notification"
#define APP_SETTINGS "com.palm.app.settings"

static void
update_focus(struct webos_shell *shell);

/* Displays */

static struct webos_display *
display_by_id(struct webos_shell *shell, int id)
{
	struct webos_display *display;

	wl_list_for_each(display, &shell->displays, link)
		if (display->id == id)
			return display;
	return NULL;
}

static struct webos_display *
display_by_output(struct webos_shell *shell, struct weston_output *output)
{
	struct webos_display *display;

	wl_list_for_each(display, &shell->displays, link)
		if (display->output == output)
			return display;
	return NULL;
}

/* The display that the pointer is on, as the Home key acts there. */
static struct webos_display *
display_with_pointer(struct webos_shell *shell, struct weston_seat *seat)
{
	struct weston_pointer *pointer = weston_seat_get_pointer(seat);
	struct webos_display *display;

	if (pointer) {
		wl_list_for_each(display, &shell->displays, link)
			if (weston_output_contains_coord(display->output,
							 pointer->pos))
				return display;
	}
	return display_by_id(shell, 0);
}

/* Window placement */

/* Rounds as Utils.center() in the Qt shell, so odd sizes land alike. */
static double
center(int parent, int size)
{
	return (parent + parent % 2) / 2 - (size + size % 2) / 2;
}

static void
place(struct webos_window *window, double x, double y, double scale)
{
	struct weston_coord_global pos;

	weston_view_remove_transform(window->view, &window->scale);
	if (scale != 1.0) {
		weston_matrix_init(&window->scale.matrix);
		weston_matrix_scale(&window->scale.matrix, scale, scale, 1);
		weston_view_add_transform(
			window->view,
			&window->view->geometry.transformation_list,
			&window->scale);
	}

	pos.c = weston_coord(x, y);
	pos = weston_coord_global_add(window->display->output->pos, pos);
	weston_view_set_position(window->view, pos);
	weston_view_update_transform(window->view);
	window->placed_x = x;
	window->placed_y = y;
	window->placed_scale = scale;
	webos_foreign_layout(window);
}

/* Popups and system windows keep their size and go where they ask to. */
static void
place_by_hint(struct webos_window *window)
{
	const uint32_t north = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_NORTH;
	const uint32_t west = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_WEST;
	const uint32_t south = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_SOUTH;
	const uint32_t east = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_EAST;
	const uint32_t middle = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_CENTER;
	uint32_t hint = window->location_hint;
	int width = window->display->output->width;
	int height = window->display->output->height;
	double x = 0, y = 0;

	if (hint & middle) {
		x = center(width, window->width);
		y = center(height, window->height);
	} else {
		if (hint & west)
			x = 0;
		else if (hint & east)
			x = width - window->width;
		else if (hint & (north | south))
			x = center(width, window->width);

		if (hint & north)
			y = 0;
		else if (hint & south)
			y = height - window->height;
		else if (hint & (west | east))
			y = center(height, window->height);
	}
	place(window, x, y, 1.0);
}

/* At the bottom, or where the app that types wants to have it. */
static void
keyboard_rect(struct webos_window *window, struct weston_geometry *rect)
{
	struct weston_output *output = window->display->output;

	if (webos_text_panel_place(window->display, rect))
		return;
	rect->x = 0;
	rect->y = output->height - window->height;
	rect->width = output->width;
	rect->height = window->height;
}

static void
place_keyboard(struct webos_window *window)
{
	struct weston_geometry rect;
	double scale;

	keyboard_rect(window, &rect);
	scale = (double)rect.width / window->width;
	if (scale > (double)rect.height / window->height)
		scale = (double)rect.height / window->height;
	place(window, rect.x + (rect.width - window->width * scale) / 2,
	      rect.y + (rect.height - window->height * scale) / 2, scale);
}

/* Tells apps whether the keyboard is up, and where. */
static void
report_keyboard(struct webos_display *display)
{
	struct webos_window *window =
		display->views[WEBOS_VIEW_KEYBOARD].current;
	struct weston_geometry rect = { 0 };

	if (window)
		keyboard_rect(window, &rect);
	webos_text_panel_changed(display, window != NULL, &rect);
}

void
webos_window_layout(struct webos_window *window)
{
	struct weston_output *output;
	double scale;

	if (!window->display || !window->mapped || !window->width ||
	    !window->height)
		return;

	output = window->display->output;
	switch (window->view_id) {
	case WEBOS_VIEW_FULLSCREEN:
	case WEBOS_VIEW_OVERLAY:
		scale = (double)output->width / window->width;
		if (scale > (double)output->height / window->height)
			scale = (double)output->height / window->height;
		place(window, (output->width - window->width * scale) / 2,
		      (output->height - window->height * scale) / 2, scale);
		break;
	case WEBOS_VIEW_KEYBOARD:
		place_keyboard(window);
		report_keyboard(window->display);
		break;
	default:
		place_by_hint(window);
		break;
	}
}

/* Shows the windows that belong on screen, in order, and hides the rest. */
static void
view_restack(struct webos_display *display, enum webos_view_id id)
{
	struct webos_shell *shell = display->shell;
	struct webos_view *view = &display->views[id];
	struct webos_window *window;

	wl_list_for_each_reverse(window, &view->windows, view_link) {
		bool one_at_a_time = id == WEBOS_VIEW_FULLSCREEN ||
				     id == WEBOS_VIEW_OVERLAY ||
				     id == WEBOS_VIEW_KEYBOARD;
		bool show = view->open && window->mapped &&
			    (!one_at_a_time || window == view->current);

		weston_view_move_to_layer(
			window->view,
			show ? &shell->view_layers[id].view_list : NULL);
		window->shown = show;
		webos_foreign_restack(window);
	}
	if (id == WEBOS_VIEW_KEYBOARD)
		report_keyboard(display);
	weston_compositor_schedule_repaint(shell->compositor);
}

/* What the Qt shell calls closeView(): gone at once, and told to close. */
static void
view_close(struct webos_display *display, enum webos_view_id id)
{
	struct webos_view *view = &display->views[id];
	struct webos_window *window;

	if (!view->open)
		return;
	view->open = false;
	/* The keyboard stays ready for the next app, so it is not closed. */
	if (id == WEBOS_VIEW_KEYBOARD)
		webos_text_dismiss(display);
	else
		wl_list_for_each(window, &view->windows, view_link)
			if (window->mapped)
				webos_window_send_close(window);
	view_restack(display, id);
}

/* What the Qt shell calls hide(): stays up until the app itself closes. */
static void
view_hide(struct webos_display *display, enum webos_view_id id)
{
	struct webos_view *view = &display->views[id];

	if (view->current)
		webos_window_send_close(view->current);
}

/* Opening one level puts others away, see WebOSAutoViewStateController.qml. */
static void
make_room(struct webos_display *display, enum webos_view_id id)
{
	switch (id) {
	case WEBOS_VIEW_FULLSCREEN:
	case WEBOS_VIEW_OVERLAY:
	case WEBOS_VIEW_HOME:
		view_close(display, WEBOS_VIEW_KEYBOARD);
		view_hide(display, WEBOS_VIEW_STATUSBAR);
		view_hide(display, WEBOS_VIEW_NOTIFICATION);
		view_close(display, WEBOS_VIEW_POPUP);
		if (id != WEBOS_VIEW_HOME)
			view_hide(display, WEBOS_VIEW_HOME);
		if (id != WEBOS_VIEW_OVERLAY)
			view_close(display, WEBOS_VIEW_OVERLAY);
		break;
	case WEBOS_VIEW_POPUP:
		view_close(display, WEBOS_VIEW_KEYBOARD);
		view_hide(display, WEBOS_VIEW_STATUSBAR);
		view_hide(display, WEBOS_VIEW_NOTIFICATION);
		break;
	default:
		break;
	}
}

static bool
has_app(struct webos_display *display)
{
	return display->views[WEBOS_VIEW_FULLSCREEN].current != NULL;
}

static void
show_home_if_empty(void *data)
{
	struct webos_display *display = data;

	display->home_check = NULL;
	if (has_app(display) ||
	    display->views[WEBOS_VIEW_HOME].open ||
	    display->views[WEBOS_VIEW_OVERLAY].open)
		return;
	webos_system_launch(display->shell, WEBOS_APP_HOME, display->id);
}

static void
check_home(struct webos_display *display)
{
	struct wl_event_loop *loop;

	/* Later, as another app may be about to take over. */
	if (display->home_check)
		return;
	loop = wl_display_get_event_loop(
		display->shell->compositor->wl_display);
	display->home_check =
		wl_event_loop_add_idle(loop, show_home_if_empty, display);
}

/* While a restricted app is up, nothing else may open. */
static bool
access_allowed(struct webos_display *display, enum webos_view_id id)
{
	struct webos_window *app =
		display->views[WEBOS_VIEW_FULLSCREEN].current;

	return id == WEBOS_VIEW_FULLSCREEN || !app ||
	       app->type != WEBOS_TYPE_RESTRICTED;
}

bool
webos_display_allows_keyboard(struct webos_display *display)
{
	return access_allowed(display, WEBOS_VIEW_KEYBOARD);
}

static void
view_add(struct webos_display *display, enum webos_view_id id,
	 struct webos_window *window)
{
	struct webos_view *view = &display->views[id];
	struct webos_window *previous = view->current;

	if (!access_allowed(display, id)) {
		weston_log("webos-shell: %s refused, a restricted app is up\n",
			   window->app_id);
		webos_window_send_close(window);
		if (id == WEBOS_VIEW_KEYBOARD)
			webos_text_dismiss(display);
		return;
	}

	if (id == WEBOS_VIEW_FULLSCREEN) {
		if (previous && previous != window)
			webos_window_send_state(
				previous,
				WL_WEBOS_SHELL_SURFACE_STATE_MINIMIZED);
		webos_window_send_state(
			window, WL_WEBOS_SHELL_SURFACE_STATE_FULLSCREEN);
	} else if (id == WEBOS_VIEW_OVERLAY && previous &&
		   previous != window) {
		webos_window_send_close(previous);
	}

	window->display = display;
	window->view_id = id;
	wl_list_remove(&window->view_link);
	wl_list_insert(&view->windows, &window->view_link);
	view->current = window;

	weston_log("webos-shell: show %s (%s), view %d, display %d\n",
		   window->app_id, window->type_name, id, display->id);

	/* Home only puts others away when it comes up, not while it is up. */
	if (id != WEBOS_VIEW_HOME || !view->open)
		make_room(display, id);
	view->open = true;

	webos_window_layout(window);
	view_restack(display, id);
	update_focus(display->shell);
}

static void
view_remove(struct webos_window *window)
{
	struct webos_display *display = window->display;
	enum webos_view_id id = window->view_id;
	struct webos_view *view;
	struct webos_window *other;

	if (id == WEBOS_VIEW_NONE)
		return;

	view = &display->views[id];
	wl_list_remove(&window->view_link);
	wl_list_init(&window->view_link);
	window->view_id = WEBOS_VIEW_NONE;
	window->display = NULL;

	/* Tell the app, in case it only took its buffer away. */
	if (id != WEBOS_VIEW_FULLSCREEN && id != WEBOS_VIEW_KEYBOARD)
		webos_window_send_close(window);

	if (view->current == window) {
		view->current = NULL;
		/*
		 * An app behind the closed one does not come back by itself:
		 * the application manager decides what is next.
		 */
		if (id != WEBOS_VIEW_FULLSCREEN && id != WEBOS_VIEW_OVERLAY) {
			wl_list_for_each(other, &view->windows, view_link) {
				view->current = other;
				break;
			}
		}
	}
	if (!view->current)
		view->open = false;

	weston_view_move_to_layer(window->view, NULL);
	window->shown = false;
	webos_foreign_restack(window);
	view_restack(display, id);

	if (id == WEBOS_VIEW_FULLSCREEN || id == WEBOS_VIEW_OVERLAY)
		check_home(display);
	update_focus(display->shell);
}

/* Which level a window belongs to, by its type and app. */
static enum webos_view_id
window_view(struct webos_window *window)
{
	static const struct {
		const char *app_id;
		enum webos_view_id id;
	} system_ui[] = {
		{ WEBOS_APP_HOME, WEBOS_VIEW_HOME },
		{ WEBOS_APP_STATUSBAR, WEBOS_VIEW_STATUSBAR },
		{ APP_VOICE, WEBOS_VIEW_VOICE },
		{ APP_NOTIFICATION, WEBOS_VIEW_NOTIFICATION },
	};
	size_t i;

	switch (window->type) {
	case WEBOS_TYPE_CARD:
	case WEBOS_TYPE_RESTRICTED:
		return WEBOS_VIEW_FULLSCREEN;
	case WEBOS_TYPE_OVERLAY:
		return WEBOS_VIEW_OVERLAY;
	case WEBOS_TYPE_POPUP:
		return WEBOS_VIEW_POPUP;
	case WEBOS_TYPE_KEYBOARD:
		return WEBOS_VIEW_KEYBOARD;
	case WEBOS_TYPE_SYSTEM_UI:
		for (i = 0; i < ARRAY_LENGTH(system_ui); i++)
			if (!strcmp(window->app_id, system_ui[i].app_id))
				return system_ui[i].id;
		return WEBOS_VIEW_NONE;
	case WEBOS_TYPE_OTHER:
		break;
	}
	return WEBOS_VIEW_NONE;
}

/* Puts a window where it belongs now, e.g. after its type has changed. */
static void
window_show(struct webos_window *window)
{
	struct webos_display *display =
		display_by_id(window->shell, window->display_affinity);
	enum webos_view_id id = window_view(window);

	if (!window->mapped || window->imported ||
	    webos_group_has_member(window->surface))
		return;
	if (window->view_id == id && (id == WEBOS_VIEW_NONE ||
				      window->display == display))
		return;

	view_remove(window);
	if (id == WEBOS_VIEW_NONE || !display) {
		weston_log("webos-shell: no view for %s (%s) on display %d\n",
			   window->app_id, window->type_name,
			   window->display_affinity);
		return;
	}
	view_add(display, id, window);
}

void
webos_window_request_fullscreen(struct webos_window *window)
{
	struct webos_display *display =
		display_by_id(window->shell, window->display_affinity);

	if (window_view(window) != WEBOS_VIEW_FULLSCREEN || !display) {
		weston_log("webos-shell: %s (%s) cannot be fullscreen\n",
			   window->app_id, window->type_name);
		return;
	}
	if (window->display && window->display != display)
		view_remove(window);
	if (display->views[WEBOS_VIEW_FULLSCREEN].current != window)
		view_add(display, WEBOS_VIEW_FULLSCREEN, window);
}

/* The surface is shown as a video from now on, not as a window. */
void
webos_window_set_imported(struct weston_surface *surface)
{
	struct webos_window *window = webos_window_from_surface(surface);

	if (!window)
		return;
	window->imported = true;
	view_remove(window);
}

/* The surface has joined or left a group: members are not on screen. */
void
webos_window_update(struct weston_surface *surface)
{
	struct webos_window *window = webos_window_from_surface(surface);

	if (!window)
		return;
	if (webos_group_has_member(surface))
		view_remove(window);
	else
		window_show(window);
}

void
webos_window_close(struct webos_window *window)
{
	if (window->webos_shell_surface)
		webos_window_send_close(window);
	else if (window->desktop_surface)
		weston_desktop_surface_close(window->desktop_surface);
}

/* Focus */

/* The topmost open level has the keys. */
static struct webos_window *
find_focus(struct webos_shell *shell)
{
	struct webos_display *display;
	int id;

	for (id = WEBOS_VIEW_COUNT - 1; id >= 0; id--) {
		/* The keyboard sends keys, it never receives them. */
		if (id == WEBOS_VIEW_KEYBOARD)
			continue;
		wl_list_for_each(display, &shell->displays, link)
			if (display->views[id].open &&
			    display->views[id].current)
				return display->views[id].current;
	}
	return NULL;
}

static void
seat_focus(struct webos_seat *seat, struct webos_window *window)
{
	if (window)
		weston_view_activate_input(window->view, seat->seat,
					   WESTON_ACTIVATE_FLAG_NONE);
	else
		weston_seat_set_keyboard_focus(seat->seat, NULL);

	if (seat->activated == window)
		return;
	if (seat->activated && seat->activated->desktop_surface)
		weston_desktop_surface_set_activated(
			seat->activated->desktop_surface, false);
	if (window && window->desktop_surface)
		weston_desktop_surface_set_activated(window->desktop_surface,
						     true);
	seat->activated = window;
}

static void
update_focus(struct webos_shell *shell)
{
	struct webos_window *window = find_focus(shell);
	struct webos_seat *seat;

	if (window != shell->focus)
		weston_log("webos-shell: focus %s\n",
			   window ? window->app_id : "none");
	shell->focus = window;
	wl_list_for_each(seat, &shell->seats, link)
		seat_focus(seat, window);
	webos_text_focus_changed(shell);
	webos_luna_foreground_changed(shell);
}

/* Windows */

static enum webos_window_type
type_from_name(const char *name)
{
	static const struct {
		const char *name;
		enum webos_window_type type;
	} types[] = {
		{ "_WEBOS_WINDOW_TYPE_CARD", WEBOS_TYPE_CARD },
		{ "_WEBOS_WINDOW_TYPE_OVERLAY", WEBOS_TYPE_OVERLAY },
		{ "_WEBOS_WINDOW_TYPE_POPUP", WEBOS_TYPE_POPUP },
		{ "_WEBOS_WINDOW_TYPE_SYSTEM_UI", WEBOS_TYPE_SYSTEM_UI },
		{ "_WEBOS_WINDOW_TYPE_RESTRICTED", WEBOS_TYPE_RESTRICTED },
		{ "_WEBOS_WINDOW_TYPE_KEYBOARD", WEBOS_TYPE_KEYBOARD },
	};
	size_t i;

	for (i = 0; i < ARRAY_LENGTH(types); i++)
		if (!strcmp(name, types[i].name))
			return types[i].type;
	return WEBOS_TYPE_OTHER;
}

/* The same values count as false as with Qt's string conversion. */
static bool
to_bool(const char *value)
{
	return value[0] && strcmp(value, "0") && strcasecmp(value, "false");
}

static bool
replace(char **field, const char *value)
{
	char *copy;

	if (!strcmp(*field, value))
		return false;
	copy = strdup(value);
	if (!copy)
		return false;
	free(*field);
	*field = copy;
	return true;
}

void
webos_window_set_property(struct webos_window *window, const char *name,
			  const char *value)
{
	if (!strcmp(name, "appId")) {
		if (replace(&window->app_id, value)) {
			window_show(window);
			webos_luna_foreground_changed(window->shell);
		}
	} else if (!strcmp(name, "_WEBOS_WINDOW_TYPE")) {
		if (replace(&window->type_name, value)) {
			window->type = type_from_name(value);
			window_show(window);
		}
	} else if (!strcmp(name, "displayAffinity")) {
		window->display_affinity = atoi(value);
		window_show(window);
	} else if (!strcmp(name, "title")) {
		replace(&window->title, value);
	} else if (!strcmp(name, "subtitle")) {
		replace(&window->subtitle, value);
	} else if (!strcmp(name, "params")) {
		replace(&window->params, value);
	} else if (!strcmp(name, "_WEBOS_WINDOW_CLASS")) {
		window->window_class = atoi(value);
	} else if (!strcmp(name, "_WEBOS_LAUNCH_PREV_APP_AFTER_CLOSING")) {
		window->launch_prev_app = to_bool(value);
	} else if (!strcmp(name,
			   "_WEBOS_LAUNCH_LAST_INPUT_APP_AFTER_CLOSING")) {
		window->launch_last_input_app = to_bool(value);
	}
}

static void
window_unmapped(struct webos_window *window)
{
	window->mapped = false;
	view_remove(window);
}

static void
handle_surface_commit(struct wl_listener *listener, void *data)
{
	struct webos_window *window =
		wl_container_of(listener, window, surface_commit);
	struct weston_surface *surface = window->surface;
	bool has_content = weston_surface_has_content(surface);
	bool resized;

	if (!has_content) {
		if (window->mapped)
			window_unmapped(window);
		return;
	}

	resized = surface->width != window->width ||
		  surface->height != window->height;
	window->width = surface->width;
	window->height = surface->height;

	if (!window->mapped) {
		window->mapped = true;
		weston_surface_map(surface);
		window_show(window);
	} else if (resized) {
		webos_window_layout(window);
	}
}

static void
window_destroy(struct webos_window *window)
{
	struct webos_seat *seat;

	window->mapped = false;
	view_remove(window);
	webos_foreign_window_destroyed(window);

	wl_list_for_each(seat, &window->shell->seats, link)
		if (seat->activated == window)
			seat->activated = NULL;
	if (window->shell->focus == window)
		window->shell->focus = NULL;

	if (window->wl_shell_surface)
		wl_resource_set_user_data(window->wl_shell_surface, NULL);
	if (window->webos_shell_surface)
		wl_resource_set_user_data(window->webos_shell_surface, NULL);

	wl_list_remove(&window->surface_destroy.link);
	wl_list_remove(&window->surface_commit.link);
	wl_list_remove(&window->link);
	weston_view_remove_transform(window->view, &window->scale);
	if (window->desktop_surface) {
		weston_desktop_surface_set_user_data(window->desktop_surface,
						     NULL);
		weston_desktop_surface_unlink_view(window->view);
	}
	weston_view_destroy(window->view);
	free(window->app_id);
	free(window->type_name);
	free(window->title);
	free(window->subtitle);
	free(window->params);
	free(window);
}

static void
handle_surface_destroy(struct wl_listener *listener, void *data)
{
	struct webos_window *window =
		wl_container_of(listener, window, surface_destroy);

	window_destroy(window);
}

struct webos_window *
webos_window_from_surface(struct weston_surface *surface)
{
	struct wl_listener *listener =
		wl_signal_get(&surface->destroy_signal, handle_surface_destroy);
	struct webos_window *window;

	return listener ? wl_container_of(listener, window, surface_destroy) :
			  NULL;
}

static int
window_label(struct weston_surface *surface, char *buf, size_t len)
{
	struct webos_window *window = webos_window_from_surface(surface);

	return snprintf(buf, len, "webOS window %s",
			window ? window->app_id : "");
}

static struct webos_window *
window_create(struct webos_shell *shell, struct weston_surface *surface,
	      struct weston_view *view)
{
	struct webos_window *window = zalloc(sizeof *window);

	if (!window)
		return NULL;

	window->shell = shell;
	window->surface = surface;
	window->view = view;
	window->app_id = strdup("");
	window->type_name = strdup("_WEBOS_WINDOW_TYPE_CARD");
	window->type = WEBOS_TYPE_CARD;
	window->title = strdup("");
	window->subtitle = strdup("");
	window->params = strdup("");
	if (!window->app_id || !window->type_name || !window->title ||
	    !window->subtitle || !window->params) {
		free(window->app_id);
		free(window->type_name);
		free(window->title);
		free(window->subtitle);
		free(window->params);
		free(window);
		return NULL;
	}
	window->placed_scale = 1.0;
	window->view_id = WEBOS_VIEW_NONE;
	window->location_hint = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_CENTER;
	window->key_mask = WL_WEBOS_SHELL_SURFACE_WEBOS_KEY_DEFAULT;
	wl_list_init(&window->view_link);
	wl_list_init(&window->scale.link);

	window->surface_destroy.notify = handle_surface_destroy;
	wl_signal_add(&surface->destroy_signal, &window->surface_destroy);
	window->surface_commit.notify = handle_surface_commit;
	wl_signal_add(&surface->commit_signal, &window->surface_commit);
	weston_surface_set_label_func(surface, window_label);
	wl_list_insert(&shell->windows, &window->link);
	return window;
}

struct webos_window *
webos_window_get(struct webos_shell *shell, struct weston_surface *surface)
{
	struct webos_window *window = webos_window_from_surface(surface);
	struct weston_view *view;

	if (window)
		return window;

	view = weston_view_create(surface);
	if (!view)
		return NULL;
	window = window_create(shell, surface, view);
	if (!window)
		weston_view_destroy(view);
	return window;
}

/* xdg-shell windows, through libweston-desktop */

static void
desktop_surface_added(struct weston_desktop_surface *desktop_surface,
		      void *data)
{
	struct webos_shell *shell = data;
	struct weston_surface *surface =
		weston_desktop_surface_get_surface(desktop_surface);
	struct webos_window *window = webos_window_from_surface(surface);
	struct webos_display *display = display_by_id(shell, 0);
	struct weston_view *view =
		weston_desktop_surface_create_view(desktop_surface);

	if (!view)
		return;
	if (window) {
		/* The webOS role came first: use the view that has popups. */
		weston_view_destroy(window->view);
		window->view = view;
	} else {
		window = window_create(shell, surface, view);
		if (!window) {
			weston_desktop_surface_unlink_view(view);
			weston_view_destroy(view);
			return;
		}
	}
	window->desktop_surface = desktop_surface;
	weston_desktop_surface_set_user_data(desktop_surface, window);

	if (display) {
		weston_desktop_surface_set_fullscreen(desktop_surface, true);
		weston_desktop_surface_set_size(desktop_surface,
						display->output->width,
						display->output->height);
	}
}

static void
desktop_surface_removed(struct weston_desktop_surface *desktop_surface,
			void *data)
{
	struct webos_window *window =
		weston_desktop_surface_get_user_data(desktop_surface);

	if (window)
		window_destroy(window);
}

static void
desktop_surface_committed(struct weston_desktop_surface *desktop_surface,
			  struct weston_coord_surface offset, void *data)
{
	struct webos_window *window =
		weston_desktop_surface_get_user_data(desktop_surface);
	const char *app_id = weston_desktop_surface_get_app_id(desktop_surface);

	/* Apps without the webOS role still have a name in xdg-shell. */
	if (window && !window->webos_shell_surface && app_id)
		webos_window_set_property(window, "appId", app_id);
}

static void
desktop_fullscreen_requested(struct weston_desktop_surface *desktop_surface,
			     bool fullscreen, struct weston_output *output,
			     void *data)
{
	weston_desktop_surface_set_fullscreen(desktop_surface, true);
}

static void
desktop_maximized_requested(struct weston_desktop_surface *desktop_surface,
			    bool maximized, void *data)
{
	weston_desktop_surface_set_fullscreen(desktop_surface, true);
}

static const struct weston_desktop_api desktop_api = {
	.struct_size = sizeof(struct weston_desktop_api),
	.surface_added = desktop_surface_added,
	.surface_removed = desktop_surface_removed,
	.committed = desktop_surface_committed,
	.fullscreen_requested = desktop_fullscreen_requested,
	.maximized_requested = desktop_maximized_requested,
};

/* Keys that belong to the system */

static void
handle_home_key(struct weston_keyboard *keyboard, const struct timespec *time,
		uint32_t key, void *data)
{
	struct webos_shell *shell = data;
	struct webos_display *display =
		display_with_pointer(shell, keyboard->seat);

	if (!display)
		return;
	if (!display->views[WEBOS_VIEW_HOME].open)
		webos_system_launch(shell, WEBOS_APP_HOME, display->id);
	else if (has_app(display))
		view_hide(display, WEBOS_VIEW_HOME);
}

static void
handle_settings_key(struct weston_keyboard *keyboard,
		    const struct timespec *time, uint32_t key, void *data)
{
	struct webos_shell *shell = data;
	struct webos_display *display =
		display_with_pointer(shell, keyboard->seat);
	struct webos_window *overlay;

	if (!display)
		return;
	overlay = display->views[WEBOS_VIEW_OVERLAY].current;
	if (overlay && !strcmp(overlay->app_id, APP_SETTINGS)) {
		view_close(display, WEBOS_VIEW_OVERLAY);
		update_focus(shell);
		check_home(display);
	} else {
		webos_system_launch(shell, APP_SETTINGS, display->id);
	}
}

/* Seats */

static void
seat_destroy(struct webos_seat *seat)
{
	webos_text_seat_destroyed(seat->shell, seat->seat);
	webos_hotspot_unwatch_touch(seat);
	webos_cursor_unwatch(seat);
	wl_list_remove(&seat->destroy.link);
	wl_list_remove(&seat->caps.link);
	wl_list_remove(&seat->link);
	free(seat);
}

static void
handle_seat_destroy(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat = wl_container_of(listener, seat, destroy);

	seat_destroy(seat);
}

/* A keyboard that is plugged in later needs to be told the focus. */
static void
handle_seat_caps(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat = wl_container_of(listener, seat, caps);

	seat_focus(seat, seat->shell->focus);
	webos_hotspot_watch_touch(seat);
	webos_cursor_watch(seat);
}

struct webos_seat *
webos_seat_from_weston(struct weston_seat *weston_seat)
{
	struct wl_listener *listener = wl_signal_get(
		&weston_seat->destroy_signal, handle_seat_destroy);
	struct webos_seat *seat;

	return wl_container_of(listener, seat, destroy);
}

static void
seat_create(struct webos_shell *shell, struct weston_seat *weston_seat)
{
	struct webos_seat *seat = zalloc(sizeof *seat);

	if (!seat)
		return;
	seat->shell = shell;
	seat->seat = weston_seat;
	seat->destroy.notify = handle_seat_destroy;
	wl_signal_add(&weston_seat->destroy_signal, &seat->destroy);
	seat->caps.notify = handle_seat_caps;
	wl_signal_add(&weston_seat->updated_caps_signal, &seat->caps);
	wl_list_insert(&shell->seats, &seat->link);
	seat_focus(seat, shell->focus);
	webos_hotspot_watch_touch(seat);
	webos_cursor_watch(seat);
}

static void
handle_seat_created(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, seat_created);

	seat_create(shell, data);
}

/* Focus is lost while another virtual terminal is active. */
static void
handle_session(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell = wl_container_of(listener, shell, session);

	if (shell->compositor->session_active)
		update_focus(shell);
}

/* Outputs */

static int
background_label(struct weston_surface *surface, char *buf, size_t len)
{
	return snprintf(buf, len, "webOS background");
}

static void
display_update_background(struct webos_display *display)
{
	struct webos_shell *shell = display->shell;
	struct weston_output *output = display->output;
	struct weston_curtain_params params = {
		.get_label = background_label,
		.a = 1.0,
		.pos = output->pos,
		.width = output->width,
		.height = output->height,
		.capture_input = true,
	};

	if (display->background)
		weston_shell_utils_curtain_destroy(display->background);
	display->background =
		weston_shell_utils_curtain_create(shell->compositor, &params);
	if (!display->background)
		return;
	weston_surface_set_role(display->background->view->surface,
				"webos-shell-background", NULL, 0);
	weston_view_move_to_layer(display->background->view,
				  &shell->background_layer.view_list);
	weston_view_set_output(display->background->view, output);
}

static void
display_layout(struct webos_display *display)
{
	struct webos_window *window;

	display_update_background(display);
	wl_list_for_each(window, &display->shell->windows, link) {
		if (window->display != display)
			continue;
		if (window->desktop_surface)
			weston_desktop_surface_set_size(
				window->desktop_surface,
				display->output->width,
				display->output->height);
		webos_window_layout(window);
	}
}

static void
display_destroy(struct webos_display *display)
{
	struct webos_window *window;

	wl_list_for_each(window, &display->shell->windows, link)
		if (window->display == display)
			view_remove(window);
	if (display->background)
		weston_shell_utils_curtain_destroy(display->background);
	wl_list_remove(&display->output_destroy.link);
	wl_list_remove(&display->link);
	if (display->home_check)
		wl_event_source_remove(display->home_check);
	free(display);
}

static void
handle_output_destroy(struct wl_listener *listener, void *data)
{
	struct webos_display *display =
		wl_container_of(listener, display, output_destroy);

	display_destroy(display);
}

/*
 * webOS apps read the number and the name of a display from the "model" of its
 * wl_output, and look there for the number that they got in DISPLAY_ID.
 */
static void
display_describe(struct webos_display *display)
{
	struct weston_head *head;
	char *model;

	wl_list_for_each(head, &display->output->head_list, output_link) {
		if (asprintf(&model, "display_id=%d&name=%s", display->id,
			     display->output->name) < 0)
			return;
		free(head->model);
		head->model = model;
	}
}

/* The backend may have put the name of the monitor there again. */
static void
handle_heads_changed(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, heads_changed);
	struct webos_display *display;

	wl_list_for_each(display, &shell->displays, link)
		display_describe(display);
}

static void
display_create(struct webos_shell *shell, struct weston_output *output)
{
	struct webos_display *display = zalloc(sizeof *display);
	struct webos_window *window;
	int id;

	if (!display)
		return;
	display->shell = shell;
	display->output = output;
	while (display_by_id(shell, display->id))
		display->id++;
	for (id = 0; id < WEBOS_VIEW_COUNT; id++)
		wl_list_init(&display->views[id].windows);
	display->output_destroy.notify = handle_output_destroy;
	wl_signal_add(&output->destroy_signal, &display->output_destroy);
	wl_list_insert(shell->displays.prev, &display->link);

	display_describe(display);
	display_update_background(display);
	weston_output_set_ready(output);
	weston_log("webos-shell: display %d is %s, %dx%d\n", display->id,
		   output->name, output->width, output->height);

	/* Windows that asked for this display before it was there. */
	wl_list_for_each_reverse(window, &shell->windows, link)
		if (!window->display && window->display_affinity == display->id)
			window_show(window);
}

static void
handle_output_created(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, output_created);

	display_create(shell, data);
}

static void
handle_output_changed(struct webos_shell *shell, struct weston_output *output)
{
	struct webos_display *display = display_by_output(shell, output);

	if (display)
		display_layout(display);
}

static void
handle_output_resized(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, output_resized);

	handle_output_changed(shell, data);
}

static void
handle_output_moved(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, output_moved);

	handle_output_changed(shell, data);
}

/* Start and stop */

static void
handle_destroy(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell = wl_container_of(listener, shell, destroy);
	struct webos_window *window, *next_window;
	struct webos_display *display, *next_display;
	struct webos_seat *seat, *next_seat;
	int id;

	wl_list_for_each_safe(window, next_window, &shell->windows, link)
		window_destroy(window);
	wl_list_for_each_safe(display, next_display, &shell->displays, link)
		display_destroy(display);
	wl_list_for_each_safe(seat, next_seat, &shell->seats, link)
		seat_destroy(seat);

	wl_list_remove(&shell->destroy.link);
	wl_list_remove(&shell->output_created.link);
	wl_list_remove(&shell->output_resized.link);
	wl_list_remove(&shell->output_moved.link);
	wl_list_remove(&shell->heads_changed.link);
	wl_list_remove(&shell->seat_created.link);
	wl_list_remove(&shell->session.link);

	webos_ready_fini(shell);
	webos_capture_fini(shell);
	webos_luna_fini(shell);
	webos_cursor_fini(shell);
	webos_client_fini(shell);
	webos_frame_fini(shell);
	webos_text_fini(shell);
	webos_input_fini(shell);
	webos_group_fini(shell);
	webos_foreign_fini(shell);
	wl_global_destroy(shell->webos_shell);
	wl_global_destroy(shell->wl_shell);
	weston_desktop_destroy(shell->desktop);
	for (id = 0; id < WEBOS_VIEW_COUNT; id++)
		weston_layer_fini(&shell->view_layers[id]);
	weston_layer_fini(&shell->background_layer);
	free(shell);
}

static void
init_layer(struct webos_shell *shell, struct weston_layer *layer,
	   enum weston_layer_position position)
{
	weston_layer_init(layer, shell->compositor);
	weston_layer_set_position(layer, position);
}

WL_EXPORT int
wet_shell_init(struct weston_compositor *compositor, int *argc, char *argv[])
{
	struct webos_shell *shell = zalloc(sizeof *shell);
	struct weston_seat *seat;
	struct weston_output *output;
	int id;

	if (!shell)
		return -1;
	shell->compositor = compositor;
	wl_list_init(&shell->displays);
	wl_list_init(&shell->windows);
	wl_list_init(&shell->seats);
	wl_list_init(&shell->methods);
	wl_list_init(&shell->text_models);

	/* Loaded already. */
	if (!weston_compositor_add_destroy_listener_once(
		    compositor, &shell->destroy, handle_destroy)) {
		free(shell);
		return 0;
	}

	init_layer(shell, &shell->background_layer,
		   WESTON_LAYER_POSITION_BACKGROUND);
	for (id = 0; id < WEBOS_VIEW_COUNT; id++)
		init_layer(shell, &shell->view_layers[id],
			   WESTON_LAYER_POSITION_NORMAL + id);

	shell->output_created.notify = handle_output_created;
	wl_signal_add(&compositor->output_created_signal,
		      &shell->output_created);
	shell->output_resized.notify = handle_output_resized;
	wl_signal_add(&compositor->output_resized_signal,
		      &shell->output_resized);
	shell->output_moved.notify = handle_output_moved;
	wl_signal_add(&compositor->output_moved_signal, &shell->output_moved);
	shell->heads_changed.notify = handle_heads_changed;
	weston_compositor_add_heads_changed_listener(compositor,
						     &shell->heads_changed);
	shell->seat_created.notify = handle_seat_created;
	wl_signal_add(&compositor->seat_created_signal, &shell->seat_created);
	shell->session.notify = handle_session;
	wl_signal_add(&compositor->session_signal, &shell->session);

	shell->desktop = weston_desktop_create(compositor, &desktop_api, shell);
	if (!shell->desktop || wl_shell_protocol_init(shell) < 0 ||
	    webos_shell_protocol_init(shell) < 0 ||
	    webos_foreign_init(shell) < 0 || webos_group_init(shell) < 0 ||
	    webos_input_init(shell) < 0 || webos_text_init(shell) < 0 ||
	    webos_frame_init(shell) < 0 || webos_cursor_init(shell) < 0 ||
	    webos_client_init(shell) < 0 || webos_capture_init(shell) < 0 ||
	    webos_luna_init(shell) < 0) {
		weston_log("webos-shell: cannot offer the shell protocols\n");
		return -1;
	}

	wl_list_for_each(seat, &compositor->seat_list, link)
		seat_create(shell, seat);
	wl_list_for_each(output, &compositor->output_list, link)
		display_create(shell, output);
	webos_ready_init(shell);

	weston_compositor_add_key_binding(compositor, KEY_LEFTMETA, 0,
					  handle_home_key, shell);
	weston_compositor_add_key_binding(compositor, KEY_F1, 0,
					  handle_settings_key, shell);
	webos_hotspot_init(shell);
	return 0;
}
