/* SPDX-License-Identifier: Apache-2.0 */
#ifndef WEBOS_CAPTURE_H
#define WEBOS_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

struct webos_display;
struct webos_shell;
struct webos_window;

/* Pixels are red, green, blue and alpha bytes, premultiplied. */
struct webos_image {
	int width;
	int height;
	uint8_t *pixels;
};

/* The image is NULL if there is none. It ends after the call. */
typedef void (*webos_capture_func_t)(struct webos_image *image, void *data);

bool
webos_capture_is_protected(struct webos_shell *shell,
			   struct webos_display *display,
			   struct webos_window *window);
void
webos_capture_window(struct webos_window *window, webos_capture_func_t done,
		     void *data);
void
webos_capture_display(struct webos_display *display, webos_capture_func_t done,
		      void *data);
int
webos_image_save(struct webos_image *image, const char *path,
		 const char *format);

#endif
