/* SPDX-License-Identifier: Apache-2.0 */
#ifndef WEBOS_GLIB_LOOP_H
#define WEBOS_GLIB_LOOP_H

#include <glib.h>

struct webos_glib_loop;
struct wl_event_loop;

struct webos_glib_loop *
webos_glib_loop_create(struct wl_event_loop *loop);
void
webos_glib_loop_destroy(struct webos_glib_loop *glue);
GMainContext *
webos_glib_loop_context(struct webos_glib_loop *glue);
/* To be called after sources were added from outside the context. */
void
webos_glib_loop_kick(struct webos_glib_loop *glue);

#endif
