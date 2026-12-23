/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Weston module for the tests only: input events on command.
 *
 * Reads packets from the socket in WEBOS_TEST_INPUT and answers each one:
 *   key <code> <pressed>
 *   motion <x> <y>
 *   button <pressed>
 *   touch <0 down, 1 motion, 2 up> <x> <y>
 */
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <time.h>

#include <linux/input.h>
#include <wayland-server.h>

#include <libweston/libweston.h>

/* From libweston/backend.h, which is not installed. */
void
notify_key(struct weston_seat *seat, const struct timespec *time, uint32_t key,
	   enum wl_keyboard_key_state state,
	   enum weston_key_state_update update_state);
void
notify_motion_absolute(struct weston_seat *seat, const struct timespec *time,
		       struct weston_coord_global pos);
void
notify_button(struct weston_seat *seat, const struct timespec *time,
	      int32_t button, enum wl_pointer_button_state state);
void
notify_pointer_frame(struct weston_seat *seat);
int
weston_seat_init_touch(struct weston_seat *seat);
struct weston_touch_device *
weston_touch_create_touch_device(struct weston_touch *touch,
				 const char *syspath, void *backend_data,
				 const struct weston_touch_device_ops *ops);
void
notify_touch_normalized(struct weston_touch_device *device,
			const struct timespec *time, int touch_id,
			const struct weston_coord_global *pos,
			const struct weston_point2d_device_normalized *norm,
			int touch_type);
void
notify_touch_frame(struct weston_touch_device *device);

void
weston_touch_device_destroy(struct weston_touch_device *device);

static struct weston_touch_device *touch;
static struct wl_listener destroy;

/* As the backends do before their seat goes. */
static void
handle_destroy(struct wl_listener *listener, void *data)
{
	if (touch)
		weston_touch_device_destroy(touch);
}

static void
run(struct weston_compositor *compositor, const char *line)
{
	struct weston_seat *seat =
		wl_container_of(compositor->seat_list.next, seat, link);
	struct weston_coord_global pos;
	struct timespec now;
	unsigned a, b;
	double x, y;

	clock_gettime(CLOCK_MONOTONIC, &now);
	if (sscanf(line, "key %u %u", &a, &b) == 2) {
		notify_key(seat, &now, a, b, STATE_UPDATE_AUTOMATIC);
	} else if (sscanf(line, "motion %lf %lf", &x, &y) == 2) {
		pos.c = weston_coord(x, y);
		notify_motion_absolute(seat, &now, pos);
		notify_pointer_frame(seat);
	} else if (sscanf(line, "button %u", &a) == 1) {
		notify_button(seat, &now, BTN_LEFT, a);
		notify_pointer_frame(seat);
	} else if (sscanf(line, "touch %u %lf %lf", &a, &x, &y) == 3) {
		if (!touch) {
			weston_seat_init_touch(seat);
			touch = weston_touch_create_touch_device(
				seat->touch_state, "test", NULL, NULL);
		}
		pos.c = weston_coord(x, y);
		notify_touch_normalized(
			touch, &now, 0, a == 2 ? NULL : &pos, NULL,
			a == 0 ? WL_TOUCH_DOWN :
			a == 1 ? WL_TOUCH_MOTION :
				 WL_TOUCH_UP);
		notify_touch_frame(touch);
	} else {
		weston_log("test input: what is %s\n", line);
	}
}

static int
handle_command(int fd, uint32_t mask, void *data)
{
	char line[128];
	ssize_t length = recv(fd, line, sizeof line - 1, MSG_DONTWAIT);

	if (length <= 0)
		return 0;
	line[length] = '\0';
	run(data, line);
	send(fd, "ok", 2, MSG_NOSIGNAL);
	return 1;
}

WL_EXPORT int
wet_module_init(struct weston_compositor *compositor, int *argc, char *argv[])
{
	struct wl_event_loop *loop =
		wl_display_get_event_loop(compositor->wl_display);

	destroy.notify = handle_destroy;
	wl_signal_add(&compositor->destroy_signal, &destroy);
	wl_event_loop_add_fd(loop, atoi(getenv("WEBOS_TEST_INPUT")),
			     WL_EVENT_READABLE, handle_command, compositor);
	return 0;
}
