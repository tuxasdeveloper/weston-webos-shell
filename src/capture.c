/* SPDX-License-Identifier: Apache-2.0 */
/* Pictures of a window or of a whole display. */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <wayland-client.h>
#include <wayland-server.h>

#include <libweston/libweston.h>
#include <libweston/zalloc.h>

#include "capture.h"
#include "client.h"
#include "shell.h"
#include "weston-output-capture-client-protocol.h"

struct webos_capture {
	struct wl_list link; /* webos_shell::captures */
	struct webos_client *client;
	struct weston_capture_source_v1 *source;
	webos_capture_func_t done;
	void *data;

	uint32_t format; /* 0 until there is one that we can read */
	int width, height;
	struct wl_buffer *buffer;
	uint8_t *pixels;
	size_t size;
};

/* What this process must not read, or what must not be copied. */
static bool
is_protected(struct weston_surface *surface)
{
	struct weston_buffer *buffer = surface->buffer_ref.buffer;

	return (buffer && buffer->direct_display) ||
	       surface->desired_protection != WESTON_HDCP_DISABLE;
}

static bool
tree_is_protected(struct weston_surface *surface)
{
	struct weston_subsurface *sub;

	if (is_protected(surface))
		return true;
	wl_list_for_each(sub, &surface->subsurface_list, parent_link)
		if (sub->surface != surface && tree_is_protected(sub->surface))
			return true;
	return false;
}

/* For a window if there is one, or else for all that is on a display. */
bool
webos_capture_is_protected(struct webos_shell *shell,
			   struct webos_display *display,
			   struct webos_window *window)
{
	struct weston_view *view;

	if (window)
		return tree_is_protected(window->surface) ||
		       webos_foreign_is_protected(window, is_protected);
	wl_list_for_each(view, &shell->compositor->view_list, link)
		if (view->output == display->output &&
		    is_protected(view->surface))
			return true;
	return false;
}

void
webos_capture_window(struct webos_window *window, webos_capture_func_t done,
		     void *data)
{
	struct webos_image image = { 0 };
	size_t size;

	weston_surface_get_content_size(window->surface, &image.width,
					&image.height);
	size = (size_t)image.width * image.height * 4;
	image.pixels = size ? malloc(size) : NULL;
	if (image.pixels &&
	    weston_surface_copy_content(window->surface, image.pixels, size, 0,
					0, image.width, image.height) == 0)
		done(&image, data);
	else
		done(NULL, data);
	free(image.pixels);
}

static void
free_buffer(struct webos_capture *capture)
{
	if (capture->buffer)
		wl_buffer_destroy(capture->buffer);
	if (capture->pixels)
		munmap(capture->pixels, capture->size);
	capture->buffer = NULL;
	capture->pixels = NULL;
}

static void
finish(struct webos_capture *capture, struct webos_image *image)
{
	wl_list_remove(&capture->link);
	capture->done(image, capture->data);
	weston_capture_source_v1_destroy(capture->source);
	free_buffer(capture);
	free(capture);
}

static bool
start(struct webos_capture *capture)
{
	struct wl_shm_pool *pool;
	uint32_t format = capture->format;
	int fd;

	free_buffer(capture);
	capture->size = (size_t)capture->width * capture->height * 4;
	if (!capture->size || !format)
		return false;
	fd = memfd_create("webos-capture", MFD_CLOEXEC);
	if (fd < 0)
		return false;
	if (ftruncate(fd, capture->size) == 0)
		capture->pixels = mmap(NULL, capture->size,
				       PROT_READ | PROT_WRITE, MAP_SHARED, fd,
				       0);
	if (!capture->pixels || capture->pixels == MAP_FAILED) {
		capture->pixels = NULL;
		close(fd);
		return false;
	}

	/* The names of the first two formats differ. */
	if (format == DRM_FORMAT_ARGB8888)
		format = WL_SHM_FORMAT_ARGB8888;
	else if (format == DRM_FORMAT_XRGB8888)
		format = WL_SHM_FORMAT_XRGB8888;
	pool = wl_shm_create_pool(capture->client->shm, fd, capture->size);
	capture->buffer = wl_shm_pool_create_buffer(pool, 0, capture->width,
						    capture->height,
						    capture->width * 4, format);
	wl_shm_pool_destroy(pool);
	close(fd);
	weston_capture_source_v1_capture(capture->source, capture->buffer);
	return true;
}

static void
handle_format(void *data, struct weston_capture_source_v1 *source,
	      uint32_t format)
{
	struct webos_capture *capture = data;

	switch (format) {
	case DRM_FORMAT_ARGB8888:
	case DRM_FORMAT_XRGB8888:
	case DRM_FORMAT_ABGR8888:
	case DRM_FORMAT_XBGR8888:
		capture->format = format;
	}
}

/* Comes after the formats. */
static void
handle_size(void *data, struct weston_capture_source_v1 *source, int32_t width,
	    int32_t height)
{
	struct webos_capture *capture = data;

	capture->width = width;
	capture->height = height;
	if (!capture->buffer && !start(capture))
		finish(capture, NULL);
}

static void
handle_complete(void *data, struct weston_capture_source_v1 *source)
{
	struct webos_capture *capture = data;
	struct webos_image image = {
		.width = capture->width,
		.height = capture->height,
		.pixels = capture->pixels,
	};
	bool swap = capture->format == DRM_FORMAT_ARGB8888 ||
		    capture->format == DRM_FORMAT_XRGB8888;
	size_t i;

	for (i = 0; i < capture->size; i += 4) {
		uint8_t *pixel = image.pixels + i, first = pixel[0];

		if (swap) {
			pixel[0] = pixel[2];
			pixel[2] = first;
		}
		pixel[3] = 0xff;
	}
	finish(capture, &image);
}

static void
handle_retry(void *data, struct weston_capture_source_v1 *source)
{
	struct webos_capture *capture = data;

	if (!start(capture))
		finish(capture, NULL);
}

static void
handle_failed(void *data, struct weston_capture_source_v1 *source,
	      const char *message)
{
	weston_log("webos-shell: no picture of the display: %s\n",
		   message ? message : "unknown reason");
	finish(data, NULL);
}

static const struct weston_capture_source_v1_listener source_listener = {
	.format = handle_format,
	.size = handle_size,
	.complete = handle_complete,
	.retry = handle_retry,
	.failed = handle_failed,
};

void
webos_capture_display(struct webos_display *display, webos_capture_func_t done,
		      void *data)
{
	struct webos_shell *shell = display->shell;
	struct webos_client *client = shell->client;
	struct wl_output *output =
		webos_client_find_output(client, display->output);
	struct webos_capture *capture;

	capture = output && client->capture && client->shm ?
			  zalloc(sizeof *capture) :
			  NULL;
	if (!capture) {
		done(NULL, data);
		return;
	}
	capture->client = client;
	capture->done = done;
	capture->data = data;
	wl_list_insert(&shell->captures, &capture->link);
	capture->source = weston_capture_v1_create(
		client->capture, output,
		WESTON_CAPTURE_V1_SOURCE_FRAMEBUFFER);
	weston_capture_source_v1_add_listener(capture->source, &source_listener,
					      capture);
	wl_display_flush(client->display);
}

/* Weston lets nobody copy the screen by itself. */
static void
handle_auth(struct wl_listener *listener,
	    struct weston_output_capture_attempt *attempt)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, capture_auth);

	if (shell->client && attempt->who->client == shell->client->client)
		attempt->authorized = true;
}

int
webos_capture_init(struct webos_shell *shell)
{
	wl_list_init(&shell->captures);
	weston_compositor_add_screenshot_authority(
		shell->compositor, &shell->capture_auth, handle_auth);
	return 0;
}

/* To be called while the internal client is still there. */
void
webos_capture_fini(struct webos_shell *shell)
{
	struct webos_capture *capture, *next;

	wl_list_for_each_safe(capture, next, &shell->captures, link)
		finish(capture, NULL);
	wl_list_remove(&shell->capture_auth.link);
}
