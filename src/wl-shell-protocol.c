/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wl_shell, which Weston no longer has. webOS apps use it together with
 * wl_webos_shell. The placement of a window comes from its webOS properties
 * only, so like luna-surfacemanager this takes the wl_shell role and ignores
 * the geometry requests.
 */
#include <wayland-server.h>

#include "shell.h"

static void
handle_pong(struct wl_client *client, struct wl_resource *resource,
	    uint32_t serial)
{
}

static void
handle_move(struct wl_client *client, struct wl_resource *resource,
	    struct wl_resource *seat, uint32_t serial)
{
}

static void
handle_resize(struct wl_client *client, struct wl_resource *resource,
	      struct wl_resource *seat, uint32_t serial, uint32_t edges)
{
}

static void
handle_set_toplevel(struct wl_client *client, struct wl_resource *resource)
{
}

static void
handle_set_transient(struct wl_client *client, struct wl_resource *resource,
		     struct wl_resource *parent, int32_t x, int32_t y,
		     uint32_t flags)
{
}

static void
handle_set_fullscreen(struct wl_client *client, struct wl_resource *resource,
		      uint32_t method, uint32_t framerate,
		      struct wl_resource *output)
{
}

static void
handle_set_popup(struct wl_client *client, struct wl_resource *resource,
		 struct wl_resource *seat, uint32_t serial,
		 struct wl_resource *parent, int32_t x, int32_t y,
		 uint32_t flags)
{
}

static void
handle_set_maximized(struct wl_client *client, struct wl_resource *resource,
		     struct wl_resource *output)
{
}

static void
handle_set_title(struct wl_client *client, struct wl_resource *resource,
		 const char *title)
{
}

static void
handle_set_class(struct wl_client *client, struct wl_resource *resource,
		 const char *class_)
{
}

static const struct wl_shell_surface_interface shell_surface_impl = {
	.pong = handle_pong,
	.move = handle_move,
	.resize = handle_resize,
	.set_toplevel = handle_set_toplevel,
	.set_transient = handle_set_transient,
	.set_fullscreen = handle_set_fullscreen,
	.set_popup = handle_set_popup,
	.set_maximized = handle_set_maximized,
	.set_title = handle_set_title,
	.set_class = handle_set_class,
};

static void
shell_surface_destroyed(struct wl_resource *resource)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (window)
		window->wl_shell_surface = NULL;
}

static void
handle_get_shell_surface(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id, struct wl_resource *surface_resource)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface =
		wl_resource_get_user_data(surface_resource);
	struct webos_window *window;

	if (weston_surface_set_role(surface, "wl_shell_surface", resource,
				    WL_SHELL_ERROR_ROLE) < 0)
		return;

	window = webos_window_get(shell, surface);
	if (!window) {
		wl_client_post_no_memory(client);
		return;
	}
	if (window->wl_shell_surface) {
		wl_resource_post_error(resource, WL_SHELL_ERROR_ROLE,
				       "surface already has a wl_shell_surface");
		return;
	}

	window->wl_shell_surface =
		wl_resource_create(client, &wl_shell_surface_interface, 1, id);
	if (!window->wl_shell_surface) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(window->wl_shell_surface,
				       &shell_surface_impl, window,
				       shell_surface_destroyed);
}

static const struct wl_shell_interface shell_impl = {
	.get_shell_surface = handle_get_shell_surface,
};

static void
bind_shell(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource =
		wl_resource_create(client, &wl_shell_interface, version, id);

	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &shell_impl, data, NULL);
}

int
wl_shell_protocol_init(struct webos_shell *shell)
{
	shell->wl_shell = wl_global_create(shell->compositor->wl_display,
					   &wl_shell_interface, 1, shell,
					   bind_shell);
	return shell->wl_shell ? 0 : -1;
}
