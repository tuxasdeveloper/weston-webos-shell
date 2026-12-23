/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A client inside this process, for what libweston only does for clients: to
 * draw a picture, and to copy the picture of a display.
 *
 * It must never wait for the server, which would be itself.
 */
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-server.h>

#include <libweston/libweston.h>
#include <libweston/zalloc.h>

#include "client.h"
#include "shell.h"
#include "weston-output-capture-client-protocol.h"

struct client_output {
	struct wl_list link; /* webos_client::outputs */
	uint32_t name;
	struct wl_output *output;
};

static void
output_destroy(struct client_output *output)
{
	wl_list_remove(&output->link);
	wl_output_destroy(output->output);
	free(output);
}

static void
handle_global(void *data, struct wl_registry *registry, uint32_t name,
	      const char *interface, uint32_t version)
{
	struct webos_client *client = data;

	if (!strcmp(interface, wl_compositor_interface.name)) {
		client->compositor = wl_registry_bind(
			registry, name, &wl_compositor_interface, 1);
	} else if (!strcmp(interface, wl_shm_interface.name)) {
		client->shm =
			wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (!strcmp(interface, weston_capture_v1_interface.name)) {
		client->capture = wl_registry_bind(
			registry, name, &weston_capture_v1_interface, 1);
	} else if (!strcmp(interface, wl_output_interface.name)) {
		struct client_output *output = zalloc(sizeof *output);

		if (!output)
			return;
		output->name = name;
		output->output = wl_registry_bind(registry, name,
						  &wl_output_interface, 1);
		wl_list_insert(&client->outputs, &output->link);
	}
}

static void
handle_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
	struct webos_client *client = data;
	struct client_output *output, *next;

	wl_list_for_each_safe(output, next, &client->outputs, link)
		if (output->name == name)
			output_destroy(output);
}

static const struct wl_registry_listener registry_listener = {
	.global = handle_global,
	.global_remove = handle_global_remove,
};

static void
handle_globals_done(void *data, struct wl_callback *callback, uint32_t serial)
{
	struct webos_client *client = data;

	wl_callback_destroy(callback);
	webos_cursor_draw(client->shell);
}

static const struct wl_callback_listener globals_listener = {
	.done = handle_globals_done,
};

static int
handle_events(int fd, uint32_t mask, void *data)
{
	struct webos_client *client = data;

	if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR) ||
	    wl_display_dispatch(client->display) < 0) {
		weston_log("webos-shell: lost the internal client\n");
		wl_event_source_remove(client->source);
		client->source = NULL;
		return 0;
	}
	wl_display_flush(client->display);
	return 0;
}

static void
handle_destroy(struct wl_listener *listener, void *data)
{
	struct webos_client *client =
		wl_container_of(listener, client, destroy);

	client->client = NULL;
}

/* The proxy of a display, or NULL. */
struct wl_output *
webos_client_find_output(struct webos_client *client,
			 struct weston_output *weston_output)
{
	struct client_output *output;

	if (!client->client)
		return NULL;
	wl_list_for_each(output, &client->outputs, link) {
		struct wl_resource *resource = wl_client_get_object(
			client->client,
			wl_proxy_get_id((struct wl_proxy *)output->output));
		struct weston_head *head =
			resource ? weston_head_from_resource(resource) : NULL;

		if (head && weston_head_get_output(head) == weston_output)
			return output->output;
	}
	return NULL;
}

int
webos_client_init(struct webos_shell *shell)
{
	struct wl_display *server = shell->compositor->wl_display;
	struct webos_client *client = zalloc(sizeof *client);
	int fds[2];

	if (!client)
		return -1;
	client->shell = shell;
	wl_list_init(&client->outputs);
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) < 0) {
		free(client);
		return -1;
	}
	client->client = wl_client_create(server, fds[0]);
	client->display = wl_display_connect_to_fd(fds[1]);
	if (!client->client || !client->display) {
		free(client);
		return -1;
	}
	client->destroy.notify = handle_destroy;
	wl_client_add_destroy_listener(client->client, &client->destroy);
	client->registry = wl_display_get_registry(client->display);
	wl_registry_add_listener(client->registry, &registry_listener, client);
	wl_callback_add_listener(wl_display_sync(client->display),
				 &globals_listener, client);
	wl_display_flush(client->display);
	client->source = wl_event_loop_add_fd(
		wl_display_get_event_loop(server),
		wl_display_get_fd(client->display), WL_EVENT_READABLE,
		handle_events, client);
	shell->client = client;
	return 0;
}

void
webos_client_fini(struct webos_shell *shell)
{
	struct webos_client *client = shell->client;
	struct client_output *output, *next;

	if (client->source)
		wl_event_source_remove(client->source);
	if (client->client)
		wl_client_destroy(client->client);
	wl_list_for_each_safe(output, next, &client->outputs, link)
		output_destroy(output);
	if (client->capture)
		weston_capture_v1_destroy(client->capture);
	if (client->compositor)
		wl_compositor_destroy(client->compositor);
	if (client->shm)
		wl_shm_destroy(client->shm);
	wl_registry_destroy(client->registry);
	wl_display_disconnect(client->display);
	shell->client = NULL;
	free(client);
}
