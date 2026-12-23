/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wl_webos_input_manager and wl_webos_tablet.
 *
 * On webOS OSE nothing ever fills these in: luna-surfacemanager gets device
 * names and cursor changes from functions that only LG's own platform plugin
 * has. Apps still bind them and wait for the first events, so those are sent
 * just as luna-surfacemanager sends them there.
 */
#include <wayland-server.h>
#include <wayland-webos-input-manager-server-protocol.h>
#include <wayland-webos-tablet-server-protocol.h>

#include "shell.h"

/* No seat has sensors, so there is never any data to send. */
static void
handle_request_data(struct wl_client *client, struct wl_resource *resource,
		    uint32_t enabled)
{
}

static const struct wl_webos_gyroscope_interface gyroscope_impl = {
	.request_data = handle_request_data,
};

static const struct wl_webos_accelerometer_interface accelerometer_impl = {
	.request_data = handle_request_data,
};

static void
handle_get_gyroscope(struct wl_client *client, struct wl_resource *resource,
		     uint32_t id)
{
	struct wl_resource *sensor = wl_resource_create(
		client, &wl_webos_gyroscope_interface, 1, id);

	if (!sensor)
		wl_client_post_no_memory(client);
	else
		wl_resource_set_implementation(sensor, &gyroscope_impl, NULL,
					       NULL);
}

static void
handle_get_accelerometer(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id)
{
	struct wl_resource *sensor = wl_resource_create(
		client, &wl_webos_accelerometer_interface, 1, id);

	if (!sensor)
		wl_client_post_no_memory(client);
	else
		wl_resource_set_implementation(sensor, &accelerometer_impl,
					       NULL, NULL);
}

static const struct wl_webos_seat_interface seat_impl = {
	.get_gyroscope = handle_get_gyroscope,
	.get_accelerometer = handle_get_accelerometer,
};

static void
handle_get_webos_seat(struct wl_client *client, struct wl_resource *resource,
		      uint32_t id, struct wl_resource *seat)
{
	struct wl_resource *webos_seat =
		wl_resource_create(client, &wl_webos_seat_interface, 1, id);

	if (!webos_seat) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(webos_seat, &seat_impl, NULL, NULL);
	wl_webos_seat_send_info(webos_seat, 0, "", 0,
				WL_WEBOS_SEAT_CAPABILITY_DEFAULT);
}

static void
handle_set_cursor_visibility(struct wl_client *client,
			     struct wl_resource *resource, uint32_t visibility)
{
}

static const struct wl_webos_input_manager_interface input_manager_impl = {
	.get_webos_seat = handle_get_webos_seat,
	.set_cursor_visibility = handle_set_cursor_visibility,
};

static void
bind_input_manager(struct wl_client *client, void *data, uint32_t version,
		   uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &wl_webos_input_manager_interface, version, id);

	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &input_manager_impl, data,
				       NULL);
	wl_webos_input_manager_send_cursor_visibility(resource, 0, NULL);
}

static void
bind_tablet(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &wl_webos_tablet_interface, version, id);

	if (!resource)
		wl_client_post_no_memory(client);
	else
		wl_resource_set_implementation(resource, NULL, data, NULL);
}

int
webos_input_init(struct webos_shell *shell)
{
	struct wl_display *display = shell->compositor->wl_display;

	shell->input_manager =
		wl_global_create(display, &wl_webos_input_manager_interface, 1,
				 shell, bind_input_manager);
	shell->tablet = wl_global_create(display, &wl_webos_tablet_interface, 1,
					 shell, bind_tablet);
	return shell->input_manager && shell->tablet ? 0 : -1;
}

void
webos_input_fini(struct webos_shell *shell)
{
	wl_global_destroy(shell->input_manager);
	wl_global_destroy(shell->tablet);
}
