/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The mouse cursor.
 *
 * webOS gives two hotspots of wl_pointer.set_cursor a meaning: (255, 255) asks
 * for the arrow of the system and (254, 254) for no cursor, whatever the
 * surface holds. An app that sets no cursor, or a null one, has the arrow too.
 *
 * libweston only draws what clients give it, so the arrow comes from the
 * client inside this process, see client.c.
 *
 * Another picture of the theme can take the place of the arrow (a setting), and
 * a picture can be shown for a while over every app, whatever cursor the app
 * set: a pointer that does not come from a mouse shows the user so. See
 * setCursor in luna.c.
 */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wayland-client.h>
#include <wayland-cursor.h>
#include <wayland-server.h>

#include <libweston/libweston.h>
#include <libweston/zalloc.h>

#include "client.h"
#include "shell.h"

#define CURSOR_THEME "webos"
#define CURSOR_SIZE 25
#define HOTSPOT_ARROW 255
#define HOTSPOT_BLANK 254

struct webos_cursor {
	struct webos_shell *shell;

	/* The picture, as the internal client has it */
	struct wl_cursor_theme *theme;
	struct wl_surface *client_surface;

	struct wl_listener surface_created;
	struct weston_surface *surface;
	struct wl_listener surface_commit;
	struct wl_listener surface_destroy;
	int hotspot_x, hotspot_y;
	/* The picture in place of the arrow, and the one over every app; NULL
	 * for the arrow and for none */
	char *base, *over;
	bool forced;

	struct wl_protocol_logger *logger;
	struct wl_event_source *idle;
};

static void
update_later(struct webos_cursor *cursor);

/* Puts a picture of the theme in the surface of the internal client. */
static int
attach_picture(struct webos_cursor *cursor, const char *name)
{
	struct webos_client *client = cursor->shell->client;
	struct wl_cursor *picture;
	struct wl_cursor_image *image;

	picture = cursor->theme ? wl_cursor_theme_get_cursor(cursor->theme, name) :
				  NULL;
	if (!picture || !cursor->client_surface)
		return -1;
	image = picture->images[0];
	cursor->hotspot_x = image->hotspot_x;
	cursor->hotspot_y = image->hotspot_y;
	wl_surface_attach(cursor->client_surface,
			  wl_cursor_image_get_buffer(image), 0, 0);
	wl_surface_damage(cursor->client_surface, 0, 0, image->width,
			  image->height);
	wl_surface_commit(cursor->client_surface);
	wl_display_flush(client->display);
	return 0;
}

/* To be called once the internal client has its globals. */
void
webos_cursor_draw(struct webos_shell *shell)
{
	struct webos_cursor *cursor = shell->cursor;
	struct webos_client *client = shell->client;
	struct wl_region *nothing;

	if (!cursor || !client->compositor || !client->shm)
		return;
	cursor->theme =
		wl_cursor_theme_load(CURSOR_THEME, CURSOR_SIZE, client->shm);
	if (!cursor->theme ||
	    !wl_cursor_theme_get_cursor(cursor->theme, "left_ptr")) {
		weston_log("webos-shell: no picture for the cursor\n");
		return;
	}
	cursor->client_surface =
		wl_compositor_create_surface(client->compositor);
	nothing = wl_compositor_create_region(client->compositor);
	wl_surface_set_input_region(cursor->client_surface, nothing);
	wl_region_destroy(nothing);
	attach_picture(cursor, "left_ptr");
}

static const char *
current_picture(struct webos_cursor *cursor)
{
	return cursor->over ? cursor->over :
	       cursor->base ? cursor->base : "left_ptr";
}

/*
 * over false: the picture of the theme, by its name, in place of the arrow
 * where apps have the arrow; NULL for the arrow again.
 * over true: the picture over every app, until it is set to NULL.
 * Returns -1 if the theme has no such picture.
 */
int
webos_cursor_set(struct webos_shell *shell, const char *name, bool over)
{
	struct webos_cursor *cursor = shell->cursor;
	char *copy = NULL;

	if (!cursor || !cursor->theme)
		return -1;
	if (name && (!wl_cursor_theme_get_cursor(cursor->theme, name) ||
		     !(copy = strdup(name))))
		return -1;
	if (over) {
		free(cursor->over);
		cursor->over = copy;
	} else {
		free(cursor->base);
		cursor->base = copy;
	}
	cursor->forced = cursor->over != NULL;
	attach_picture(cursor, current_picture(cursor));
	update_later(cursor);
	return 0;
}

static void
hide_arrow(struct webos_seat *seat)
{
	if (seat->arrow)
		weston_view_move_to_layer(seat->arrow, NULL);
}

static void
show_arrow(struct webos_cursor *cursor, struct webos_seat *seat,
	   struct weston_pointer *pointer)
{
	struct weston_coord_surface offset;

	if (!cursor->surface || !weston_surface_is_mapped(cursor->surface))
		return;
	if (!seat->arrow) {
		seat->arrow = weston_view_create(cursor->surface);
		if (!seat->arrow)
			return;
	}
	offset = weston_coord_surface(-cursor->hotspot_x, -cursor->hotspot_y,
				      cursor->surface);
	weston_view_set_position_with_offset(seat->arrow, pointer->pos, offset);
	weston_view_move_to_layer(
		seat->arrow,
		&cursor->shell->compositor->cursor_layer.view_list);
}

/* The listeners on the surface that an app gave as its cursor */
static void
unwatch_sprite(struct webos_seat *seat)
{
	wl_list_remove(&seat->sprite_commit.link);
	wl_list_init(&seat->sprite_commit.link);
	wl_list_remove(&seat->sprite_destroy.link);
	wl_list_init(&seat->sprite_destroy.link);
}

static void
update_pointer(struct webos_cursor *cursor, struct webos_seat *seat,
	       struct weston_pointer *pointer)
{
	struct weston_view *sprite = pointer->sprite;
	struct wl_client *focus = NULL;
	bool arrow = true;

	unwatch_sprite(seat);

	if (pointer->focus && pointer->focus->surface->resource)
		focus = wl_resource_get_client(
			pointer->focus->surface->resource);
	if (sprite) {
		bool own = sprite->surface->resource && focus &&
			   wl_resource_get_client(sprite->surface->resource) ==
				   focus;
		int x = pointer->hotspot.c.x, y = pointer->hotspot.c.y;
		bool blank = x == HOTSPOT_BLANK && y == HOTSPOT_BLANK;
		bool shown = own && !blank && !cursor->forced &&
			     !(x == HOTSPOT_ARROW && y == HOTSPOT_ARROW);

		arrow = cursor->forced || !own || !(blank || shown);
		if (!shown)
			weston_view_move_to_layer(sprite, NULL);
		else if (weston_surface_is_mapped(sprite->surface) &&
			 !weston_view_is_mapped(sprite))
			weston_view_move_to_layer(
				sprite, &cursor->shell->compositor->cursor_layer
						 .view_list);
		/* The first picture makes libweston show the surface. */
		wl_signal_add(&sprite->surface->commit_signal,
			      &seat->sprite_commit);
		wl_signal_add(&sprite->surface->destroy_signal,
			      &seat->sprite_destroy);
	}
	if (arrow)
		show_arrow(cursor, seat, pointer);
	else
		hide_arrow(seat);
}

static void
update(struct webos_cursor *cursor)
{
	struct webos_seat *seat;

	wl_list_for_each(seat, &cursor->shell->seats, link) {
		struct weston_pointer *pointer =
			weston_seat_get_pointer(seat->seat);

		if (pointer)
			update_pointer(cursor, seat, pointer);
		else
			hide_arrow(seat);
	}
}

static void
handle_idle(void *data)
{
	struct webos_cursor *cursor = data;

	cursor->idle = NULL;
	update(cursor);
}

static void
update_later(struct webos_cursor *cursor)
{
	if (cursor && !cursor->idle)
		cursor->idle = wl_event_loop_add_idle(
			wl_display_get_event_loop(
				cursor->shell->compositor->wl_display),
			handle_idle, cursor);
}

/* libweston has no signal for set_cursor. */
static void
handle_message(void *data, enum wl_protocol_logger_type direction,
	       const struct wl_protocol_logger_message *message)
{
	if (direction == WL_PROTOCOL_LOGGER_REQUEST &&
	    message->message_opcode == WL_POINTER_SET_CURSOR &&
	    !strcmp(wl_resource_get_class(message->resource),
		    wl_pointer_interface.name))
		update_later(data);
}

static void
handle_sprite_commit(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat =
		wl_container_of(listener, seat, sprite_commit);

	update_later(seat->shell->cursor);
}

/* The app left, or destroyed the surface: no listener may stay on it. */
static void
handle_sprite_destroy(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat =
		wl_container_of(listener, seat, sprite_destroy);

	unwatch_sprite(seat);
	update_later(seat->shell->cursor);
}

/*
 * Qt apps, the on-screen keyboard among them, take no notice of the position
 * that comes with the enter event, and would take a click for one at the place
 * where they last saw the pointer. The compositor of webOS sends a motion too.
 */
static void
send_position(struct weston_pointer *pointer)
{
	struct wl_resource *resource;
	struct timespec now;

	if (!pointer->focus_client)
		return;
	/* The clock of the input events */
	clock_gettime(CLOCK_MONOTONIC, &now);
	wl_resource_for_each(resource,
			     &pointer->focus_client->pointer_resources) {
		wl_pointer_send_motion(resource,
				       now.tv_sec * 1000 +
					       now.tv_nsec / 1000000,
				       pointer->sx, pointer->sy);
		if (wl_resource_get_version(resource) >=
		    WL_POINTER_FRAME_SINCE_VERSION)
			wl_pointer_send_frame(resource);
	}
}

static void
handle_focus(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat =
		wl_container_of(listener, seat, pointer_focus);

	send_position(data);

	update_later(seat->shell->cursor);
}

static void
handle_motion(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat =
		wl_container_of(listener, seat, pointer_motion);
	struct webos_cursor *cursor = seat->shell->cursor;
	struct weston_pointer *pointer = data;

	if (cursor && seat->arrow && weston_view_is_mapped(seat->arrow))
		show_arrow(cursor, seat, pointer);
}

static void
handle_pointer_destroy(struct wl_listener *listener, void *data)
{
	struct webos_seat *seat =
		wl_container_of(listener, seat, pointer_destroy);

	webos_cursor_unwatch(seat);
}

/* To be called whenever the devices of the seat changed. */
void
webos_cursor_watch(struct webos_seat *seat)
{
	struct weston_pointer *pointer = weston_seat_get_pointer(seat->seat);

	if (pointer && !seat->pointer) {
		seat->pointer = pointer;
		seat->sprite_commit.notify = handle_sprite_commit;
		wl_list_init(&seat->sprite_commit.link);
		seat->sprite_destroy.notify = handle_sprite_destroy;
		wl_list_init(&seat->sprite_destroy.link);
		seat->pointer_focus.notify = handle_focus;
		wl_signal_add(&pointer->focus_signal, &seat->pointer_focus);
		seat->pointer_motion.notify = handle_motion;
		wl_signal_add(&pointer->motion_signal, &seat->pointer_motion);
		seat->pointer_destroy.notify = handle_pointer_destroy;
		wl_signal_add(&pointer->destroy_signal,
			      &seat->pointer_destroy);
	}
	update_later(seat->shell->cursor);
}

void
webos_cursor_unwatch(struct webos_seat *seat)
{
	if (seat->pointer) {
		unwatch_sprite(seat);
		wl_list_remove(&seat->pointer_focus.link);
		wl_list_remove(&seat->pointer_motion.link);
		wl_list_remove(&seat->pointer_destroy.link);
		seat->pointer = NULL;
	}
	if (seat->arrow) {
		weston_view_destroy(seat->arrow);
		seat->arrow = NULL;
	}
}

static void
handle_arrow_commit(struct wl_listener *listener, void *data)
{
	struct webos_cursor *cursor =
		wl_container_of(listener, cursor, surface_commit);

	if (!weston_surface_has_content(cursor->surface))
		return;
	if (!weston_surface_is_mapped(cursor->surface))
		weston_surface_map(cursor->surface);
	update(cursor);
}

static void
handle_arrow_destroy(struct wl_listener *listener, void *data)
{
	struct webos_cursor *cursor =
		wl_container_of(listener, cursor, surface_destroy);
	struct webos_seat *seat;

	/* Its views go with it. */
	wl_list_for_each(seat, &cursor->shell->seats, link)
		seat->arrow = NULL;
	wl_list_remove(&cursor->surface_commit.link);
	wl_list_remove(&cursor->surface_destroy.link);
	cursor->surface = NULL;
}

static void
handle_surface_created(struct wl_listener *listener, void *data)
{
	struct webos_cursor *cursor =
		wl_container_of(listener, cursor, surface_created);
	struct weston_surface *surface = data;

	/* This client has only one. */
	if (!cursor->shell->client ||
	    wl_resource_get_client(surface->resource) !=
		    cursor->shell->client->client)
		return;
	cursor->surface = surface;
	cursor->surface_commit.notify = handle_arrow_commit;
	wl_signal_add(&surface->commit_signal, &cursor->surface_commit);
	cursor->surface_destroy.notify = handle_arrow_destroy;
	wl_signal_add(&surface->destroy_signal, &cursor->surface_destroy);
}

int
webos_cursor_init(struct webos_shell *shell)
{
	struct webos_cursor *cursor = zalloc(sizeof *cursor);

	if (!cursor)
		return -1;
	cursor->shell = shell;
	cursor->surface_created.notify = handle_surface_created;
	wl_signal_add(&shell->compositor->create_surface_signal,
		      &cursor->surface_created);
	cursor->logger = wl_display_add_protocol_logger(
		shell->compositor->wl_display, handle_message, cursor);
	shell->cursor = cursor;
	return 0;
}

/* To be called while the internal client is still there. */
void
webos_cursor_fini(struct webos_shell *shell)
{
	struct webos_cursor *cursor = shell->cursor;

	wl_protocol_logger_destroy(cursor->logger);
	wl_list_remove(&cursor->surface_created.link);
	if (cursor->surface)
		handle_arrow_destroy(&cursor->surface_destroy, NULL);
	if (cursor->idle)
		wl_event_source_remove(cursor->idle);
	if (cursor->theme)
		wl_cursor_theme_destroy(cursor->theme);
	if (cursor->client_surface)
		wl_surface_destroy(cursor->client_surface);
	free(cursor->base);
	free(cursor->over);
	shell->cursor = NULL;
	free(cursor);
}
