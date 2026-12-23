/* SPDX-License-Identifier: Apache-2.0 */
#ifndef WEBOS_CLIENT_H
#define WEBOS_CLIENT_H

#include <wayland-server-core.h>

struct webos_shell;
struct weston_output;
struct wl_compositor;
struct wl_output;
struct weston_capture_v1;

/* The client inside this process, seen from both of its ends. */
struct webos_client {
	struct webos_shell *shell;

	struct wl_client *client;
	struct wl_listener destroy;

	struct wl_display *display;
	struct wl_event_source *source;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct weston_capture_v1 *capture;
	struct wl_list outputs; /* client_output::link */
};

struct wl_output *
webos_client_find_output(struct webos_client *client,
			 struct weston_output *weston_output);

#endif
