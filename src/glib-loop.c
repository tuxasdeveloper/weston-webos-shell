/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Runs a GLib main context, which the Luna library needs, from the event loop
 * of Weston, so that all of the shell stays in one thread.
 */
#include <stdbool.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <unistd.h>

#include <wayland-server.h>

#include <libweston/zalloc.h>

#include "glib-loop.h"

struct webos_glib_loop {
	GMainContext *context;
	struct wl_event_loop *loop;
	/* Holds what GLib wants to poll, and is itself polled by Weston. */
	int epoll_fd;
	struct wl_event_source *epoll_source;
	struct wl_event_source *timer;
	struct wl_event_source *idle;
	GPollFD *fds;
	int n_fds;
	int max_fds;
};

static uint32_t
to_epoll(gushort events)
{
	return (events & G_IO_IN ? EPOLLIN : 0) |
	       (events & G_IO_OUT ? EPOLLOUT : 0) |
	       (events & G_IO_PRI ? EPOLLPRI : 0);
}

/* Polls for what the sources of the context want now. */
static void
update(struct webos_glib_loop *glue)
{
	gint priority, timeout;
	bool ready;
	int i, n;

	for (i = 0; i < glue->n_fds; i++)
		epoll_ctl(glue->epoll_fd, EPOLL_CTL_DEL, glue->fds[i].fd, NULL);
	glue->n_fds = 0;

	ready = g_main_context_prepare(glue->context, &priority);
	while ((n = g_main_context_query(glue->context, priority, &timeout,
					 glue->fds, glue->max_fds)) >
	       glue->max_fds) {
		glue->fds = g_renew(GPollFD, glue->fds, n);
		glue->max_fds = n;
	}
	glue->n_fds = n;
	for (i = 0; i < n; i++) {
		struct epoll_event event = {
			.events = to_epoll(glue->fds[i].events),
		};
		int j;

		/* The same fd can be there twice. */
		for (j = 0; j < i; j++)
			if (glue->fds[j].fd == glue->fds[i].fd)
				event.events |= to_epoll(glue->fds[j].events);
		if (epoll_ctl(glue->epoll_fd, EPOLL_CTL_ADD, glue->fds[i].fd,
			      &event) < 0)
			epoll_ctl(glue->epoll_fd, EPOLL_CTL_MOD,
				  glue->fds[i].fd, &event);
	}
	if (ready || timeout == 0)
		timeout = 1;
	wl_event_source_timer_update(glue->timer, timeout < 0 ? 0 : timeout);
}

static void
run(struct webos_glib_loop *glue)
{
	int i;

	/* Not without end, so that drawing goes on whatever comes in. */
	for (i = 0; i < 100; i++)
		if (!g_main_context_iteration(glue->context, FALSE))
			break;
	update(glue);
}

static int
handle_fd(int fd, uint32_t mask, void *data)
{
	run(data);
	return 0;
}

static int
handle_timer(void *data)
{
	run(data);
	return 0;
}

static void
handle_idle(void *data)
{
	struct webos_glib_loop *glue = data;

	glue->idle = NULL;
	run(glue);
}

void
webos_glib_loop_kick(struct webos_glib_loop *glue)
{
	if (!glue->idle)
		glue->idle =
			wl_event_loop_add_idle(glue->loop, handle_idle, glue);
}

GMainContext *
webos_glib_loop_context(struct webos_glib_loop *glue)
{
	return glue->context;
}

struct webos_glib_loop *
webos_glib_loop_create(struct wl_event_loop *loop)
{
	struct webos_glib_loop *glue = zalloc(sizeof *glue);

	if (!glue)
		return NULL;
	glue->loop = loop;
	glue->context = g_main_context_new();
	if (!g_main_context_acquire(glue->context)) {
		g_main_context_unref(glue->context);
		free(glue);
		return NULL;
	}
	glue->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
	glue->epoll_source = wl_event_loop_add_fd(
		loop, glue->epoll_fd, WL_EVENT_READABLE, handle_fd, glue);
	glue->timer = wl_event_loop_add_timer(loop, handle_timer, glue);
	webos_glib_loop_kick(glue);
	return glue;
}

void
webos_glib_loop_destroy(struct webos_glib_loop *glue)
{
	wl_event_source_remove(glue->epoll_source);
	wl_event_source_remove(glue->timer);
	if (glue->idle)
		wl_event_source_remove(glue->idle);
	close(glue->epoll_fd);
	g_main_context_release(glue->context);
	g_main_context_unref(glue->context);
	g_free(glue->fds);
	free(glue);
}
