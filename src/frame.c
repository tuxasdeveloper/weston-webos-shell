/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Frame callbacks for surfaces that are not visible.
 *
 * Weston only tells visible surfaces when to draw the next frame. An app that
 * draws with EGL waits for that inside eglSwapBuffers(), so once another app
 * covers it, it would hang there and not answer the rest of webOS either.
 * luna-surfacemanager calls back every surface, and apps count on it. So here
 * each callback that no repaint has sent in time is sent after all.
 */
#include <stdlib.h>
#include <time.h>

#include <wayland-server.h>

#include <libweston/zalloc.h>

#include "shell.h"

/* Two frames at 60 Hz: visible surfaces always get theirs before that. */
#define LATE_MS 34

struct webos_frame_surface {
	struct webos_shell *shell;
	struct wl_list link;	     /* webos_shell::frame_surfaces */
	struct wl_list pending_link; /* webos_shell::frame_pending, by age */
	int64_t since;
	struct weston_surface *surface;
	struct wl_listener commit;
	struct wl_listener destroy;
};

static int64_t
now_ms(struct webos_shell *shell)
{
	struct timespec now;

	/* The clock that Weston takes the time of its own callbacks from. */
	clock_gettime(shell->compositor->presentation_clock, &now);
	return now.tv_sec * 1000LL + now.tv_nsec / 1000000;
}

static void
send_callbacks(struct weston_surface *surface, uint32_t time)
{
	struct wl_resource *callback, *next;

	wl_resource_for_each_safe(callback, next,
				  &surface->frame_callback_list) {
		wl_callback_send_done(callback, time);
		wl_resource_destroy(callback);
	}
}

static int
handle_timer(void *data)
{
	struct webos_shell *shell = data;
	struct webos_frame_surface *frame, *next;
	int64_t now = now_ms(shell);

	wl_list_for_each_safe(frame, next, &shell->frame_pending,
			      pending_link) {
		if (now - frame->since < LATE_MS) {
			wl_event_source_timer_update(
				shell->frame_timer,
				LATE_MS - (now - frame->since));
			break;
		}
		wl_list_remove(&frame->pending_link);
		wl_list_init(&frame->pending_link);
		send_callbacks(frame->surface, now);
	}
	return 0;
}

static void
handle_commit(struct wl_listener *listener, void *data)
{
	struct webos_frame_surface *frame =
		wl_container_of(listener, frame, commit);
	struct webos_shell *shell = frame->shell;

	/* A new frame means that the last one was called back. */
	wl_list_remove(&frame->pending_link);
	wl_list_init(&frame->pending_link);
	if (wl_list_empty(&frame->surface->frame_callback_list))
		return;

	if (wl_list_empty(&shell->frame_pending))
		wl_event_source_timer_update(shell->frame_timer, LATE_MS);
	frame->since = now_ms(shell);
	wl_list_insert(shell->frame_pending.prev, &frame->pending_link);
}

static void
frame_destroy(struct webos_frame_surface *frame)
{
	wl_list_remove(&frame->commit.link);
	wl_list_remove(&frame->destroy.link);
	wl_list_remove(&frame->pending_link);
	wl_list_remove(&frame->link);
	free(frame);
}

static void
handle_destroy(struct wl_listener *listener, void *data)
{
	struct webos_frame_surface *frame =
		wl_container_of(listener, frame, destroy);

	frame_destroy(frame);
}

static void
handle_surface_created(struct wl_listener *listener, void *data)
{
	struct webos_shell *shell =
		wl_container_of(listener, shell, surface_created);
	struct weston_surface *surface = data;
	struct webos_frame_surface *frame = zalloc(sizeof *frame);

	if (!frame)
		return;
	frame->shell = shell;
	frame->surface = surface;
	wl_list_init(&frame->pending_link);
	wl_list_insert(&shell->frame_surfaces, &frame->link);
	frame->commit.notify = handle_commit;
	wl_signal_add(&surface->commit_signal, &frame->commit);
	frame->destroy.notify = handle_destroy;
	wl_signal_add(&surface->destroy_signal, &frame->destroy);
}

int
webos_frame_init(struct webos_shell *shell)
{
	wl_list_init(&shell->frame_surfaces);
	wl_list_init(&shell->frame_pending);
	shell->surface_created.notify = handle_surface_created;
	wl_signal_add(&shell->compositor->create_surface_signal,
		      &shell->surface_created);
	shell->frame_timer = wl_event_loop_add_timer(
		wl_display_get_event_loop(shell->compositor->wl_display),
		handle_timer, shell);
	return shell->frame_timer ? 0 : -1;
}

void
webos_frame_fini(struct webos_shell *shell)
{
	struct webos_frame_surface *frame, *next;

	wl_list_for_each_safe(frame, next, &shell->frame_surfaces, link)
		frame_destroy(frame);
	wl_list_remove(&shell->surface_created.link);
	wl_event_source_remove(shell->frame_timer);
}
