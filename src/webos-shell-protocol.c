/* SPDX-License-Identifier: Apache-2.0 */
/* wl_webos_shell: what an app tells the shell about its window, and back. */
#include <stdlib.h>
#include <string.h>

#include <wayland-server.h>
#include <wayland-webos-shell-server-protocol.h>

#include "shell.h"

static void
handle_set_location_hint(struct wl_client *client, struct wl_resource *resource,
			 uint32_t hint)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (!window || window->location_hint == hint)
		return;
	window->location_hint = hint;
	webos_window_layout(window);
}

static void
handle_set_state(struct wl_client *client, struct wl_resource *resource,
		 uint32_t state)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (!window)
		return;

	/* Apps launch by showing a buffer; asking earlier has no effect. */
	if (!window->mapped) {
		weston_log("webos-shell: %s: state %u ignored, not mapped yet\n",
			   window->app_id, state);
		return;
	}
	if (window->state == state)
		return;

	/* As in the auto UX, an app can only ask to come to the front. */
	if (state == WL_WEBOS_SHELL_SURFACE_STATE_FULLSCREEN)
		webos_window_request_fullscreen(window);
	else
		weston_log("webos-shell: %s: state %u not supported\n",
			   window->app_id, state);
}

static void
handle_set_property(struct wl_client *client, struct wl_resource *resource,
		    const char *name, const char *value)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (window)
		webos_window_set_property(window, name, value);
}

static void
handle_set_key_mask(struct wl_client *client, struct wl_resource *resource,
		    uint32_t webos_key)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (window)
		window->key_mask = webos_key;
}

static void
send_addon_status(struct webos_window *window, uint32_t status)
{
	if (wl_resource_get_version(window->webos_shell_surface) >=
	    WL_WEBOS_SHELL_SURFACE_ADDON_STATUS_CHANGED_SINCE_VERSION)
		wl_webos_shell_surface_send_addon_status_changed(
			window->webos_shell_surface, status);
}

/*
 * An add-on is a QML file that the Qt compositor loads into itself. There is
 * no Qt here, so every add-on is refused, which apps have to expect anyway.
 */
static void
handle_set_addon(struct wl_client *client, struct wl_resource *resource,
		 const char *path)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (window && path[0])
		send_addon_status(window,
				  WL_WEBOS_SHELL_SURFACE_ADDON_STATUS_DENIED);
}

static void
handle_reset_addon(struct wl_client *client, struct wl_resource *resource)
{
}

static const struct wl_webos_shell_surface_interface shell_surface_impl = {
	.set_location_hint = handle_set_location_hint,
	.set_state = handle_set_state,
	.set_property = handle_set_property,
	.set_key_mask = handle_set_key_mask,
	.set_addon = handle_set_addon,
	.reset_addon = handle_reset_addon,
};

static void
shell_surface_destroyed(struct wl_resource *resource)
{
	struct webos_window *window = wl_resource_get_user_data(resource);

	if (window && window->webos_shell_surface == resource)
		window->webos_shell_surface = NULL;
}

/* Deprecated and without effect, but old apps still send it. */
static void
handle_get_system_pip(struct wl_client *client, struct wl_resource *resource)
{
}

static void
handle_get_shell_surface(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id, struct wl_resource *surface_resource)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface =
		wl_resource_get_user_data(surface_resource);
	struct webos_window *window = webos_window_get(shell, surface);
	struct wl_resource *shell_surface;

	shell_surface = wl_resource_create(client,
					   &wl_webos_shell_surface_interface,
					   wl_resource_get_version(resource),
					   id);
	if (!window || !shell_surface) {
		wl_client_post_no_memory(client);
		return;
	}

	/* The newest shell surface wins; the old one stops working. */
	if (window->webos_shell_surface)
		wl_resource_set_user_data(window->webos_shell_surface, NULL);

	window->webos_shell_surface = shell_surface;
	window->state = WL_WEBOS_SHELL_SURFACE_STATE_DEFAULT;
	window->location_hint = WL_WEBOS_SHELL_SURFACE_LOCATION_HINT_CENTER;
	window->key_mask = WL_WEBOS_SHELL_SURFACE_WEBOS_KEY_DEFAULT;
	wl_resource_set_implementation(shell_surface, &shell_surface_impl,
				       window, shell_surface_destroyed);
}

static const struct wl_webos_shell_interface shell_impl = {
	.get_system_pip = handle_get_system_pip,
	.get_shell_surface = handle_get_shell_surface,
};

static void
bind_shell(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource =
		wl_resource_create(client, &wl_webos_shell_interface, version,
				   id);

	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &shell_impl, data, NULL);
}

void
webos_window_send_state(struct webos_window *window, uint32_t state)
{
	if (!window->webos_shell_surface || window->state == state)
		return;
	window->state = state;
	wl_webos_shell_surface_send_state_changed(window->webos_shell_surface,
						  state);
}

void
webos_window_send_close(struct webos_window *window)
{
	if (window->webos_shell_surface)
		wl_webos_shell_surface_send_close(window->webos_shell_surface);
}

int
webos_shell_protocol_init(struct webos_shell *shell)
{
	shell->webos_shell = wl_global_create(shell->compositor->wl_display,
					      &wl_webos_shell_interface, 2,
					      shell, bind_shell);
	return shell->webos_shell ? 0 : -1;
}
