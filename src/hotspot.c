/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The edges of a display: up from the bottom opens Home, down from the top the
 * status bar. Works with a finger and with the mouse, as TouchHotspot.qml does,
 * and like there a press on an edge never reaches the app below it.
 */
#include <linux/input.h>
#include <wayland-server.h>

#include "shell.h"

/* As in WebOSAutoDefaultSettings.qml */
#define THICKNESS 10
#define THRESHOLD 100

static bool
hotspot_press(struct webos_hotspot *hotspot, struct webos_shell *shell,
	      struct weston_coord_global pos)
{
	struct webos_display *display;

	hotspot->active = false;
	wl_list_for_each(display, &shell->displays, link) {
		struct weston_output *output = display->output;
		double y = pos.c.y - output->pos.c.y;

		if (!weston_output_contains_coord(output, pos))
			continue;
		if (y >= THICKNESS && y < output->height - THICKNESS)
			return false;
		hotspot->display_id = display->id;
		hotspot->top = y < THICKNESS;
		hotspot->active = true;
		hotspot->beyond = false;
		return true;
	}
	return false;
}

static void
hotspot_motion(struct webos_hotspot *hotspot, struct webos_shell *shell,
	       struct weston_coord_global pos)
{
	struct webos_display *display;

	wl_list_for_each(display, &shell->displays, link) {
		struct weston_output *output = display->output;
		double y = pos.c.y - output->pos.c.y;
		bool beyond;

		if (display->id != hotspot->display_id)
			continue;
		beyond = hotspot->top ?
				 y > THRESHOLD :
				 y < output->height - THICKNESS - THRESHOLD;
		if (beyond && !hotspot->beyond)
			webos_system_launch(shell,
					    hotspot->top ? WEBOS_APP_STATUSBAR :
							   WEBOS_APP_HOME,
					    display->id);
		hotspot->beyond = beyond;
		return;
	}
}

/*
 * Touch: this stands in for Weston's default grab, and hands on all touches
 * that do not start on an edge. A binding cannot do it, as Weston has picked the
 * grab for a touch by the time it calls the binding.
 */

static void
touch_down(struct weston_touch_grab *grab, const struct timespec *time, int id,
	   struct weston_coord_global pos)
{
	struct webos_seat *seat = webos_seat_from_weston(grab->touch->seat);

	/* Only the first finger opens something; more of them are ignored. */
	if (grab->touch->num_tp == 1) {
		seat->touch_edge_id = id;
		hotspot_press(&seat->touch_edge, seat->shell, pos);
	}
	if (!seat->touch_edge.active)
		seat->touch_interface->down(grab, time, id, pos);
}

static void
touch_up(struct weston_touch_grab *grab, const struct timespec *time, int id)
{
	struct webos_seat *seat = webos_seat_from_weston(grab->touch->seat);

	if (!seat->touch_edge.active)
		seat->touch_interface->up(grab, time, id);
	else if (grab->touch->num_tp == 0)
		seat->touch_edge.active = false;
}

static void
touch_motion(struct weston_touch_grab *grab, const struct timespec *time,
	     int id, struct weston_coord_global pos)
{
	struct webos_seat *seat = webos_seat_from_weston(grab->touch->seat);

	if (!seat->touch_edge.active)
		seat->touch_interface->motion(grab, time, id, pos);
	else if (id == seat->touch_edge_id)
		hotspot_motion(&seat->touch_edge, seat->shell, pos);
}

static void
touch_frame(struct weston_touch_grab *grab)
{
	struct webos_seat *seat = webos_seat_from_weston(grab->touch->seat);

	if (!seat->touch_edge.active)
		seat->touch_interface->frame(grab);
}

static void
touch_cancel(struct weston_touch_grab *grab)
{
	struct webos_seat *seat = webos_seat_from_weston(grab->touch->seat);

	seat->touch_edge.active = false;
	seat->touch_interface->cancel(grab);
}

static const struct weston_touch_grab_interface touch_interface = {
	.down = touch_down,
	.up = touch_up,
	.motion = touch_motion,
	.frame = touch_frame,
	.cancel = touch_cancel,
};

/* Called again whenever the seat gets a touch screen. */
void
webos_hotspot_watch_touch(struct webos_seat *seat)
{
	struct weston_touch *touch = seat->seat->touch_state;

	if (!touch || touch->default_grab.interface == &touch_interface)
		return;
	seat->touch_interface = touch->default_grab.interface;
	touch->default_grab.interface = &touch_interface;
}

void
webos_hotspot_unwatch_touch(struct webos_seat *seat)
{
	struct weston_touch *touch = seat->seat->touch_state;

	if (touch && touch->default_grab.interface == &touch_interface)
		touch->default_grab.interface = seat->touch_interface;
}

/* Mouse */

static void
pointer_focus(struct weston_pointer_grab *grab)
{
}

static void
pointer_motion(struct weston_pointer_grab *grab, const struct timespec *time,
	       struct weston_pointer_motion_event *event)
{
	struct webos_seat *seat = wl_container_of(grab, seat, pointer_grab);

	weston_pointer_move(grab->pointer, event);
	hotspot_motion(&seat->pointer_edge, seat->shell, grab->pointer->pos);
}

static void
pointer_button(struct weston_pointer_grab *grab, const struct timespec *time,
	       uint32_t button, uint32_t state)
{
	if (grab->pointer->button_count == 0)
		weston_pointer_end_grab(grab->pointer);
}

static void
pointer_axis(struct weston_pointer_grab *grab, const struct timespec *time,
	     struct weston_pointer_axis_event *event)
{
}

static void
pointer_axis_source(struct weston_pointer_grab *grab, uint32_t source)
{
}

static void
pointer_frame(struct weston_pointer_grab *grab)
{
}

static void
pointer_cancel(struct weston_pointer_grab *grab)
{
	weston_pointer_end_grab(grab->pointer);
}

static const struct weston_pointer_grab_interface pointer_interface = {
	.focus = pointer_focus,
	.motion = pointer_motion,
	.button = pointer_button,
	.axis = pointer_axis,
	.axis_source = pointer_axis_source,
	.frame = pointer_frame,
	.cancel = pointer_cancel,
};

static void
handle_button(struct weston_pointer *pointer, const struct timespec *time,
	      uint32_t button, void *data)
{
	struct webos_shell *shell = data;
	struct webos_seat *seat = webos_seat_from_weston(pointer->seat);

	if (pointer->grab != &pointer->default_grab ||
	    pointer->button_count != 1 ||
	    !hotspot_press(&seat->pointer_edge, shell, pointer->pos))
		return;
	seat->pointer_grab.interface = &pointer_interface;
	weston_pointer_start_grab(pointer, &seat->pointer_grab);
}

void
webos_hotspot_init(struct webos_shell *shell)
{
	weston_compositor_add_button_binding(shell->compositor, BTN_LEFT, 0,
					     handle_button, shell);
}
