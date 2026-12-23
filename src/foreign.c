/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wl_webos_foreign: video windows.
 *
 * An app exports a rectangle of its window and gets a window id for it. It
 * hands the id to the media pipeline, which imports it from its own process
 * and attaches the surface with the video. The video is drawn directly below
 * the window of the app, which leaves that part transparent.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wayland-server.h>
#include <wayland-webos-foreign-server-protocol.h>

#include <libweston/zalloc.h>

#include "shell.h"

/*
 * Newer than the wl_webos_foreign 1 they come from. luna-surfacemanager does
 * the same, and clients rely on the events of version 2.
 */
#define EXPORTED_VERSION 2
#define IMPORTED_VERSION 2

struct rect {
	double x, y, width, height;
};

struct webos_exported {
	struct webos_shell *shell;
	struct wl_list link;        /* webos_shell::exported */
	struct wl_resource *resource;
	struct webos_window *window; /* NULL once the window is gone */
	struct wl_list imports;     /* webos_imported::link, newest first */
	char id[32];
	uint32_t type;

	struct rect original; /* the size of the whole video */
	struct rect source;   /* the part of the video to show */
	struct rect requested;
	struct rect destination; /* where it goes, in window coordinates */
	bool fullscreen;
	char *context_id; /* the attached punch-through, or NULL */
};

struct webos_imported {
	struct webos_shell *shell;
	struct wl_list link; /* webos_exported::imports */
	struct wl_resource *resource;
	struct webos_exported *exported; /* NULL once it is gone */
	uint32_t alignment;
	int32_t z_index;
	char *context_id;

	struct weston_surface *surface; /* the video, or NULL */
	struct weston_view *view;
	struct weston_transform scale;
	struct wl_listener surface_destroy;
	struct wl_listener surface_commit;
};

static bool
rect_valid(const struct rect *rect)
{
	return rect->width > 0 && rect->height > 0;
}

static struct rect
rect_from_region(struct wl_resource *resource)
{
	struct weston_region *region = wl_resource_get_user_data(resource);
	pixman_box32_t *box = pixman_region32_extents(&region->region);

	return (struct rect){ box->x1, box->y1, box->x2 - box->x1,
			      box->y2 - box->y1 };
}

static double
smaller(double a, double b)
{
	return a < b ? a : b;
}

/* Showing the video */

/* Where the whole video surface goes, in window coordinates. */
static struct rect
surface_rect(struct webos_imported *imported)
{
	const struct webos_exported *exported = imported->exported;
	const struct rect *source = &exported->source;
	const struct rect *original = &exported->original;
	struct rect dest = exported->destination;
	double sx, sy, ratio;

	if (!rect_valid(source))
		return dest;
	sx = dest.width / source->width;
	sy = dest.height / source->height;

	if (imported->alignment == WL_WEBOS_IMPORTED_SURFACE_ALIGNMENT_FIT) {
		ratio = smaller(sx, sy);
		dest.x += (dest.width - source->width * ratio) / 2;
		dest.y += (dest.height - source->height * ratio) / 2;
		dest.width = source->width * ratio;
		dest.height = source->height * ratio;
	} else if (imported->alignment ==
			   WL_WEBOS_IMPORTED_SURFACE_ALIGNMENT_CROP &&
		   rect_valid(original)) {
		dest.x += (original->x - source->x) * sx;
		dest.y += (original->y - source->y) * sy;
		dest.width = original->width * sx;
		dest.height = original->height * sy;
	}
	return dest;
}

static void
imported_layout(struct webos_imported *imported)
{
	struct webos_window *window = imported->exported->window;
	const struct rect *clip = &imported->exported->destination;
	struct weston_surface *surface = imported->surface;
	struct weston_coord_global pos;
	struct rect rect;
	double sx, sy;

	if (!surface || !window || !window->display || !surface->width ||
	    !surface->height || !rect_valid(clip))
		return;

	rect = surface_rect(imported);
	sx = rect.width / surface->width;
	sy = rect.height / surface->height;

	weston_view_remove_transform(imported->view, &imported->scale);
	weston_matrix_init(&imported->scale.matrix);
	weston_matrix_scale(&imported->scale.matrix, sx * window->placed_scale,
			    sy * window->placed_scale, 1);
	weston_view_add_transform(imported->view,
				  &imported->view->geometry.transformation_list,
				  &imported->scale);

	pos = weston_view_get_pos_offset_global(window->view);
	pos.c.x += rect.x * window->placed_scale;
	pos.c.y += rect.y * window->placed_scale;
	weston_view_set_position(imported->view, pos);

	/* Only a cropped video reaches beyond its window. */
	if (rect.x < clip->x || rect.y < clip->y ||
	    rect.x + rect.width > clip->x + clip->width ||
	    rect.y + rect.height > clip->y + clip->height)
		weston_view_set_mask(imported->view, (clip->x - rect.x) / sx,
				     (clip->y - rect.y) / sy, clip->width / sx,
				     clip->height / sy);
	else
		weston_view_set_mask_infinite(imported->view);
	weston_view_update_transform(imported->view);
}

/* Puts the videos of a window right below it, or hides them with it. */
void
webos_foreign_restack(struct webos_window *window)
{
	struct webos_exported *exported;
	struct webos_imported *imported;
	bool shown = window->shown;

	wl_list_for_each(exported, &window->shell->exported, link) {
		if (exported->window != window)
			continue;
		wl_list_for_each(imported, &exported->imports, link) {
			if (!imported->surface)
				continue;
			if (!weston_surface_has_content(imported->surface))
				continue;
			imported_layout(imported);
			if (!shown || !rect_valid(&exported->destination)) {
				weston_view_move_to_layer(imported->view, NULL);
				continue;
			}
			/* This entry is the window: it goes below it. */
			weston_view_move_to_layer(imported->view,
						  &window->view->layer_link);
		}
	}
}

void
webos_foreign_layout(struct webos_window *window)
{
	struct webos_exported *exported;
	struct webos_imported *imported;

	wl_list_for_each(exported, &window->shell->exported, link)
		if (exported->window == window)
			wl_list_for_each(imported, &exported->imports, link)
				imported_layout(imported);
}

static void
imported_release_surface(struct webos_imported *imported)
{
	if (!imported->surface)
		return;
	wl_list_remove(&imported->surface_destroy.link);
	wl_list_remove(&imported->surface_commit.link);
	weston_view_remove_transform(imported->view, &imported->scale);
	weston_view_destroy(imported->view);
	imported->view = NULL;
	imported->surface = NULL;
}

static void
handle_video_destroy(struct wl_listener *listener, void *data)
{
	struct webos_imported *imported =
		wl_container_of(listener, imported, surface_destroy);

	imported_release_surface(imported);
}

static void
handle_video_commit(struct wl_listener *listener, void *data)
{
	struct webos_imported *imported =
		wl_container_of(listener, imported, surface_commit);

	if (!weston_surface_has_content(imported->surface) ||
	    !imported->exported || !imported->exported->window)
		return;
	if (!weston_surface_is_mapped(imported->surface))
		weston_surface_map(imported->surface);
	if (!weston_view_is_mapped(imported->view))
		webos_foreign_restack(imported->exported->window);
	else
		imported_layout(imported);
}

/* Imported */

static void
detach_punchthrough(struct webos_imported *imported)
{
	struct webos_exported *exported = imported->exported;

	if (!exported || !exported->context_id || !imported->context_id)
		return;
	wl_webos_imported_send_punchthrough_detached(imported->resource,
						     imported->context_id);
	if (!strcmp(exported->context_id, imported->context_id)) {
		free(exported->context_id);
		exported->context_id = NULL;
	}
	free(imported->context_id);
	imported->context_id = NULL;
}

static void
detach_surface(struct webos_imported *imported)
{
	struct wl_resource *surface;

	if (!imported->surface)
		return;
	surface = imported->surface->resource;
	imported_release_surface(imported);
	if (surface)
		wl_webos_imported_send_surface_detached(imported->resource,
							surface);
}

static void
handle_imported_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
handle_set_surface_alignment(struct wl_client *client,
			     struct wl_resource *resource, uint32_t alignment)
{
	struct webos_imported *imported = wl_resource_get_user_data(resource);

	imported->alignment = alignment;
	if (imported->exported)
		imported_layout(imported);
}

/*
 * Punch-through is for a video that the hardware shows on its own plane, which
 * a service outside the compositor controls. The clients are answered, but
 * there is no such plane on the supported boards, so nothing is cut out.
 */
static void
handle_attach_punchthrough_with_context(struct wl_client *client,
					struct wl_resource *resource,
					const char *context_id)
{
	struct webos_imported *imported = wl_resource_get_user_data(resource);

	if (!imported->exported || !imported->exported->window)
		return;
	free(imported->context_id);
	free(imported->exported->context_id);
	imported->context_id = strdup(context_id);
	imported->exported->context_id = strdup(context_id);
	wl_webos_imported_send_punchthrough_attached(resource, context_id);
}

static void
handle_attach_punchthrough(struct wl_client *client,
			   struct wl_resource *resource)
{
	handle_attach_punchthrough_with_context(client, resource, "MAIN");
}

static void
handle_set_punchthrough(struct wl_client *client, struct wl_resource *resource,
			const char *context_id)
{
}

static void
handle_detach_punchthrough(struct wl_client *client,
			   struct wl_resource *resource)
{
	detach_punchthrough(wl_resource_get_user_data(resource));
}

static void
handle_attach_surface(struct wl_client *client, struct wl_resource *resource,
		      struct wl_resource *surface_resource)
{
	struct webos_imported *imported = wl_resource_get_user_data(resource);
	struct weston_surface *surface =
		wl_resource_get_user_data(surface_resource);

	if (!imported->exported || !imported->exported->window)
		return;

	if (imported->surface != surface) {
		imported_release_surface(imported);
		imported->view = weston_view_create(surface);
		if (!imported->view) {
			wl_client_post_no_memory(client);
			return;
		}
		imported->surface = surface;
		imported->surface_destroy.notify = handle_video_destroy;
		wl_signal_add(&surface->destroy_signal,
			      &imported->surface_destroy);
		imported->surface_commit.notify = handle_video_commit;
		wl_signal_add(&surface->commit_signal,
			      &imported->surface_commit);
		webos_window_set_imported(surface);
	}

	/* Usually there is a frame already. */
	handle_video_commit(&imported->surface_commit, surface);
	wl_webos_imported_send_surface_attached(resource, surface_resource);
}

static void
handle_detach_surface(struct wl_client *client, struct wl_resource *resource,
		      struct wl_resource *surface_resource)
{
	struct webos_imported *imported = wl_resource_get_user_data(resource);

	if (imported->surface &&
	    imported->surface == wl_resource_get_user_data(surface_resource))
		detach_surface(imported);
}

static void
handle_set_z_index(struct wl_client *client, struct wl_resource *resource,
		   int32_t z_index)
{
	struct webos_imported *imported = wl_resource_get_user_data(resource);

	/* As in luna-surfacemanager, for the next surface that is attached. */
	imported->z_index = z_index;
}

static const struct wl_webos_imported_interface imported_impl = {
	.set_surface_alignment = handle_set_surface_alignment,
	.destroy = handle_imported_destroy,
	.attach_punchthrough = handle_attach_punchthrough,
	.set_punchthrough = handle_set_punchthrough,
	.detach_punchthrough = handle_detach_punchthrough,
	.attach_surface = handle_attach_surface,
	.detach_surface = handle_detach_surface,
	.attach_punchthrough_with_context =
		handle_attach_punchthrough_with_context,
	.set_z_index = handle_set_z_index,
};

static void
imported_destroyed(struct wl_resource *resource)
{
	struct webos_imported *imported = wl_resource_get_user_data(resource);

	imported_release_surface(imported);
	if (imported->exported && imported->context_id &&
	    imported->exported->context_id &&
	    !strcmp(imported->exported->context_id, imported->context_id)) {
		free(imported->exported->context_id);
		imported->exported->context_id = NULL;
	}
	free(imported->context_id);
	wl_list_remove(&imported->link);
	free(imported);
}

/* Exported */

static void
exported_update(struct webos_exported *exported)
{
	struct webos_window *window = exported->window;
	struct webos_imported *imported;
	struct rect dest = exported->requested;
	double ratio, width, height;

	if (!window)
		return;

	if (exported->fullscreen && rect_valid(&exported->source) &&
	    rect_valid(&exported->original) && rect_valid(&dest)) {
		/* As large as fits, in the middle of the window. */
		ratio = smaller(exported->source.width / dest.width,
				exported->source.height / dest.height);
		width = exported->original.width / ratio;
		height = exported->original.height / ratio;
		dest = (struct rect){ (window->surface->width - width) / 2,
				      (window->surface->height - height) / 2,
				      width, height };
	}
	exported->destination = dest;

	webos_foreign_restack(window);
	wl_list_for_each(imported, &exported->imports, link)
		wl_webos_imported_send_destination_region_changed(
			imported->resource, dest.width, dest.height);
}

/* Cuts off what is outside of the window, in the video as well. */
static void
clip_to_window(struct webos_exported *exported)
{
	struct weston_surface *surface = exported->window->surface;
	struct rect *source = &exported->source;
	struct rect *dest = &exported->requested;
	double left, top, right, bottom, sx, sy;

	if (!rect_valid(source) || !rect_valid(dest) || !surface->width ||
	    !surface->height)
		return;
	left = dest->x < 0 ? -dest->x : 0;
	top = dest->y < 0 ? -dest->y : 0;
	right = dest->x + dest->width - surface->width;
	bottom = dest->y + dest->height - surface->height;
	right = right > 0 ? right : 0;
	bottom = bottom > 0 ? bottom : 0;
	sx = source->width / dest->width;
	sy = source->height / dest->height;

	source->x += left * sx;
	source->y += top * sy;
	source->width -= (left + right) * sx;
	source->height -= (top + bottom) * sy;
	dest->x += left;
	dest->y += top;
	dest->width -= left + right;
	dest->height -= top + bottom;
}

static void
handle_exported_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
handle_set_exported_window(struct wl_client *client,
			   struct wl_resource *resource,
			   struct wl_resource *source,
			   struct wl_resource *destination)
{
	struct webos_exported *exported = wl_resource_get_user_data(resource);

	exported->original = (struct rect){ 0 };
	exported->source = rect_from_region(source);
	exported->requested = rect_from_region(destination);
	exported_update(exported);
}

static void
handle_set_crop_region(struct wl_client *client, struct wl_resource *resource,
		       struct wl_resource *original, struct wl_resource *source,
		       struct wl_resource *destination)
{
	struct webos_exported *exported = wl_resource_get_user_data(resource);
	struct rect whole = rect_from_region(original);

	if (rect_valid(&whole))
		exported->original = whole;
	exported->source = rect_from_region(source);
	exported->requested = rect_from_region(destination);
	if (exported->window && !exported->fullscreen)
		clip_to_window(exported);
	exported_update(exported);
}

bool
webos_foreign_is_protected(struct webos_window *window,
			   bool (*is_protected)(struct weston_surface *surface))
{
	struct webos_exported *exported;
	struct webos_imported *imported;

	wl_list_for_each(exported, &window->shell->exported, link) {
		if (exported->window != window)
			continue;
		wl_list_for_each(imported, &exported->imports, link)
			if (imported->surface &&
			    is_protected(imported->surface))
				return true;
	}
	return false;
}

static void
handle_exported_set_property(struct wl_client *client,
			     struct wl_resource *resource, const char *name,
			     const char *value)
{
	struct webos_exported *exported = wl_resource_get_user_data(resource);

	/* The others are for the video plane of a TV, see punch-through. */
	if (!strcmp(name, "fullscreen"))
		exported->fullscreen = !strcmp(value, "true");
}

static const struct wl_webos_exported_interface exported_impl = {
	.destroy = handle_exported_destroy,
	.set_exported_window = handle_set_exported_window,
	.set_crop_region = handle_set_crop_region,
	.set_property = handle_exported_set_property,
};

static void
exported_destroyed(struct wl_resource *resource)
{
	struct webos_exported *exported = wl_resource_get_user_data(resource);
	struct webos_imported *imported, *next;

	/* The importer lives in another process and may not know yet. */
	wl_list_for_each_safe(imported, next, &exported->imports, link) {
		detach_punchthrough(imported);
		detach_surface(imported);
		imported->exported = NULL;
		wl_list_remove(&imported->link);
		wl_list_init(&imported->link);
	}
	wl_list_remove(&exported->link);
	free(exported->context_id);
	free(exported);
}

/* The app is closing its window while the video may still play. */
void
webos_foreign_window_destroyed(struct webos_window *window)
{
	struct webos_exported *exported;
	struct webos_imported *imported;

	wl_list_for_each(exported, &window->shell->exported, link) {
		if (exported->window != window)
			continue;
		wl_list_for_each(imported, &exported->imports, link)
			imported_release_surface(imported);
		exported->window = NULL;
	}
}

/* Foreign */

static void
handle_foreign_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
handle_export_element(struct wl_client *client, struct wl_resource *resource,
		      uint32_t id, struct wl_resource *surface_resource,
		      uint32_t type)
{
	static uint32_t count;
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface =
		wl_resource_get_user_data(surface_resource);
	struct webos_exported *exported = zalloc(sizeof *exported);

	if (!exported) {
		wl_client_post_no_memory(client);
		return;
	}
	exported->resource = wl_resource_create(client,
						&wl_webos_exported_interface,
						EXPORTED_VERSION, id);
	exported->window = webos_window_get(shell, surface);
	if (!exported->resource || !exported->window) {
		if (exported->resource)
			wl_resource_destroy(exported->resource);
		free(exported);
		wl_client_post_no_memory(client);
		return;
	}
	exported->shell = shell;
	exported->type = type;
	wl_list_init(&exported->imports);
	wl_list_insert(&shell->exported, &exported->link);
	wl_resource_set_implementation(exported->resource, &exported_impl,
				       exported, exported_destroyed);

	snprintf(exported->id, sizeof exported->id, "_Window_Id_%u", ++count);
	wl_webos_exported_send_window_id_assigned(exported->resource,
						  exported->id, type);
}

static void
handle_import_element(struct wl_client *client, struct wl_resource *resource,
		      uint32_t id, const char *window_id, uint32_t type)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct webos_exported *exported;
	struct webos_imported *imported;

	wl_list_for_each(exported, &shell->exported, link)
		if (!strcmp(exported->id, window_id))
			break;
	if (&exported->link == &shell->exported) {
		wl_resource_post_error(resource,
				       WL_DISPLAY_ERROR_INVALID_OBJECT,
				       "No matching WebOSExported.");
		return;
	}

	imported = zalloc(sizeof *imported);
	if (!imported) {
		wl_client_post_no_memory(client);
		return;
	}
	imported->resource = wl_resource_create(client,
						&wl_webos_imported_interface,
						IMPORTED_VERSION, id);
	if (!imported->resource) {
		free(imported);
		wl_client_post_no_memory(client);
		return;
	}
	imported->shell = shell;
	imported->exported = exported;
	imported->alignment = WL_WEBOS_IMPORTED_SURFACE_ALIGNMENT_STRETCH;
	wl_list_init(&imported->scale.link);
	wl_list_insert(&exported->imports, &imported->link);
	wl_resource_set_implementation(imported->resource, &imported_impl,
				       imported, imported_destroyed);
	wl_webos_imported_send_destination_region_changed(
		imported->resource, exported->destination.width,
		exported->destination.height);
}

static const struct wl_webos_foreign_interface foreign_impl = {
	.destroy = handle_foreign_destroy,
	.export_element = handle_export_element,
	.import_element = handle_import_element,
};

static void
bind_foreign(struct wl_client *client, void *data, uint32_t version,
	     uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &wl_webos_foreign_interface, version, id);

	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &foreign_impl, data, NULL);
}

/* Clients can outlive the shell, and then clean up what they still have. */
void
webos_foreign_fini(struct webos_shell *shell)
{
	struct webos_exported *exported, *next;

	wl_list_for_each_safe(exported, next, &shell->exported, link) {
		wl_list_remove(&exported->link);
		wl_list_init(&exported->link);
	}
	wl_global_destroy(shell->foreign);
}

int
webos_foreign_init(struct webos_shell *shell)
{
	wl_list_init(&shell->exported);
	shell->foreign = wl_global_create(shell->compositor->wl_display,
					  &wl_webos_foreign_interface, 1, shell,
					  bind_foreign);
	return shell->foreign ? 0 : -1;
}
