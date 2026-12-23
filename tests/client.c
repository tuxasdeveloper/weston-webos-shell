/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Opens windows the way webOS apps do, as told on stdin, and prints what the
 * compositor sends. run.py drives it.
 *
 *   new <name> <role> <w> <h> <rgb>   role: wl_shell, xdg or none
 *   prop <name> <property> <value>
 *   map|unmap|destroy <name>
 *   state <name> <state>
 *   hint <name> <location hint>
 *   addon <name> <path>
 *   export <name> <window>            prints the id of the video window
 *   import <name> <id>
 *   region <export> <x y w h of the source> <x y w h of the destination>
 *   crop <export> <x y w h of the video> <source> <destination>
 *   exprop <export> <property> <value>
 *   attach|detach <import> <window>
 *   align <import> <alignment>
 *   unexport <export>
 *   group <name> <window> <group name>      creates a group
 *   join <name> <group name>                gets a group
 *   layer <name> <group> <layer name> <z>
 *   enter <group> <window> <layer name>
 *   any|leave <group> <window>
 *   allow <group> <0 or 1>
 *   drop <group or layer>
 *   seat                              asks for the webOS seat
 *   frame <name>                      prints "<name> frame" once called back
 *   text <name>                       creates a text model
 *   text-on <name> <window>
 *   text-off|text-show|text-hide|text-norect <name>
 *   text-type <name> <hint> <purpose>
 *   text-around <name> <text>
 *   text-rect <name> <x y w h>
 *   ime <display>                     becomes the on-screen keyboard
 *   panel <window>                    makes it the window of that keyboard
 *   ime-commit <text>
 *   ime-grab|ime-drop                 for the current context
 *   sync                              prints "synced"
 *
 * The role "plain" is a surface without any role, as media pipelines use. The
 * color 1000000 is transparent.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <wayland-client.h>
#include <wayland-input-method-client-protocol.h>
#include <wayland-text-client-protocol.h>
#include <wayland-webos-foreign-client-protocol.h>
#include <wayland-webos-input-manager-client-protocol.h>
#include <wayland-webos-shell-client-protocol.h>
#include <wayland-webos-surface-group-client-protocol.h>

#include "xdg-shell-client-protocol.h"

struct window {
	char name[64];
	int width, height;
	uint32_t color;
	struct wl_surface *surface;
	struct wl_shell_surface *wl_role;
	struct xdg_surface *xdg_surface;
	struct xdg_toplevel *toplevel;
	struct wl_webos_shell_surface *webos;
	struct window *next;
};

static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_shell *wl_shell;
static struct wl_webos_shell *webos_shell;
static struct xdg_wm_base *wm_base;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static uint32_t pointer_serial;
static bool show_motion;
static struct wl_registry *registry;
static struct text_model_factory *texts;
static uint32_t method_name, panel_name, output_name;
static struct wl_webos_foreign *foreign;
static struct wl_webos_surface_group_compositor *groups;
static struct wl_webos_input_manager *input_manager;
static struct window *windows;

/* An exported or imported video window. */
struct video {
	char name[64];
	struct wl_webos_exported *exported;
	struct wl_webos_imported *imported;
	struct video *next;
};

static struct video *videos;

static struct video *
find_video(const char *name)
{
	struct video *v;

	for (v = videos; v; v = v->next)
		if (!strcmp(v->name, name))
			return v;
	fprintf(stderr, "no video %s\n", name);
	exit(1);
}

static struct video *
new_video(const char *name)
{
	struct video *v = calloc(1, sizeof *v);

	snprintf(v->name, sizeof v->name, "%s", name);
	v->next = videos;
	videos = v;
	return v;
}

static void
on_window_id(void *data, struct wl_webos_exported *e, const char *id,
	     uint32_t type)
{
	printf("%s id %s\n", ((struct video *)data)->name, id);
}

static const struct wl_webos_exported_listener exported_listener = {
	.window_id_assigned = on_window_id,
};

static void
on_region(void *data, struct wl_webos_imported *i, uint32_t w, uint32_t h)
{
	printf("%s region %ux%u\n", ((struct video *)data)->name, w, h);
}

static void
on_punch_attached(void *data, struct wl_webos_imported *i, const char *context)
{
	printf("%s punch %s\n", ((struct video *)data)->name, context);
}

static void
on_punch_detached(void *data, struct wl_webos_imported *i, const char *context)
{
	printf("%s unpunch %s\n", ((struct video *)data)->name, context);
}

static void
on_attached(void *data, struct wl_webos_imported *i, struct wl_surface *s)
{
	printf("%s attached\n", ((struct video *)data)->name);
}

static void
on_detached(void *data, struct wl_webos_imported *i, struct wl_surface *s)
{
	printf("%s detached\n", ((struct video *)data)->name);
}

static const struct wl_webos_imported_listener imported_listener = {
	.destination_region_changed = on_region,
	.punchthrough_attached = on_punch_attached,
	.punchthrough_detached = on_punch_detached,
	.surface_attached = on_attached,
	.surface_detached = on_detached,
};

static struct window *
find(const char *name)
{
	struct window *w;

	for (w = windows; w; w = w->next)
		if (!strcmp(w->name, name))
			return w;
	fprintf(stderr, "no window %s\n", name);
	exit(1);
}

static const char *
name_of(struct wl_surface *surface)
{
	struct window *w;

	for (w = windows; w; w = w->next)
		if (w->surface == surface)
			return w->name;
	return "?";
}

static void
on_state(void *data, struct wl_webos_shell_surface *s, uint32_t state)
{
	printf("%s state %u\n", ((struct window *)data)->name, state);
}

static void
on_position(void *data, struct wl_webos_shell_surface *s, int32_t x, int32_t y)
{
}

static void
on_close(void *data, struct wl_webos_shell_surface *s)
{
	printf("%s close\n", ((struct window *)data)->name);
}

static void
on_exposed(void *data, struct wl_webos_shell_surface *s, struct wl_array *r)
{
}

static void
on_about(void *data, struct wl_webos_shell_surface *s, uint32_t state)
{
}

static void
on_addon(void *data, struct wl_webos_shell_surface *s, uint32_t status)
{
	printf("%s addon %u\n", ((struct window *)data)->name, status);
}

static const struct wl_webos_shell_surface_listener webos_listener = {
	.state_changed = on_state,
	.position_changed = on_position,
	.close = on_close,
	.exposed = on_exposed,
	.state_about_to_change = on_about,
	.addon_status_changed = on_addon,
};

static void
on_xdg_configure(void *data, struct xdg_surface *s, uint32_t serial)
{
	xdg_surface_ack_configure(s, serial);
}

static const struct xdg_surface_listener xdg_surface_listener = {
	.configure = on_xdg_configure,
};

static void
on_toplevel_configure(void *data, struct xdg_toplevel *t, int32_t width,
		      int32_t height, struct wl_array *states)
{
	printf("%s size %dx%d\n", ((struct window *)data)->name, width, height);
}

static void
on_toplevel_close(void *data, struct xdg_toplevel *t)
{
	printf("%s close\n", ((struct window *)data)->name);
}

static const struct xdg_toplevel_listener toplevel_listener = {
	.configure = on_toplevel_configure,
	.close = on_toplevel_close,
};

static void
key_keymap(void *d, struct wl_keyboard *k, uint32_t f, int32_t fd, uint32_t s)
{
	close(fd);
}

static char focused[64];

static void
key_enter(void *d, struct wl_keyboard *k, uint32_t serial,
	  struct wl_surface *surface, struct wl_array *keys)
{
	snprintf(focused, sizeof focused, "%s", name_of(surface));
	printf("%s enter\n", focused);
}

static void
key_leave(void *d, struct wl_keyboard *k, uint32_t serial,
	  struct wl_surface *surface)
{
}

static void
key_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time,
	uint32_t key, uint32_t state)
{
	printf("%s key %u %u\n", focused, key, state);
}

static void
key_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t a,
	 uint32_t b, uint32_t c, uint32_t g)
{
}

static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = key_keymap,
	.enter = key_enter,
	.leave = key_leave,
	.key = key_key,
	.modifiers = key_mods,
};

static void
on_global(void *data, struct wl_registry *r, uint32_t id, const char *name,
	  uint32_t version)
{
	if (!strcmp(name, "wl_compositor"))
		compositor = wl_registry_bind(r, id, &wl_compositor_interface, 4);
	else if (!strcmp(name, "wl_shm"))
		shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
	else if (!strcmp(name, "wl_shell"))
		wl_shell = wl_registry_bind(r, id, &wl_shell_interface, 1);
	else if (!strcmp(name, "wl_webos_shell"))
		webos_shell = wl_registry_bind(r, id, &wl_webos_shell_interface,
					       version);
	else if (!strcmp(name, "xdg_wm_base"))
		wm_base = wl_registry_bind(r, id, &xdg_wm_base_interface, 1);
	else if (!strcmp(name, "wl_webos_foreign"))
		foreign = wl_registry_bind(r, id, &wl_webos_foreign_interface,
					   1);
	else if (!strcmp(name, "wl_webos_surface_group_compositor"))
		groups = wl_registry_bind(
			r, id, &wl_webos_surface_group_compositor_interface, 1);
	else if (!strcmp(name, "wl_webos_input_manager"))
		input_manager = wl_registry_bind(
			r, id, &wl_webos_input_manager_interface, 1);
	else if (!strcmp(name, "text_model_factory"))
		texts = wl_registry_bind(r, id, &text_model_factory_interface,
					 1);
	else if (!strcmp(name, "input_method"))
		method_name = id;
	else if (!strcmp(name, "input_panel"))
		panel_name = id;
	else if (!strcmp(name, "wl_output"))
		output_name = id;
	else if (!strcmp(name, "wl_seat"))
		seat = wl_registry_bind(r, id, &wl_seat_interface, 1);
	printf("global %s %u\n", name, version);
}

static void
on_global_remove(void *data, struct wl_registry *r, uint32_t id)
{
}

static const struct wl_registry_listener registry_listener = {
	.global = on_global,
	.global_remove = on_global_remove,
};

static struct wl_buffer *
make_buffer(struct window *w)
{
	size_t size = (size_t)w->width * w->height * 4, i;
	int fd = memfd_create("buffer", MFD_CLOEXEC);
	struct wl_shm_pool *pool;
	struct wl_buffer *buffer;
	uint32_t *pixels;

	if (fd < 0 || ftruncate(fd, size) < 0)
		exit(1);
	pixels = mmap(NULL, size, PROT_WRITE, MAP_SHARED, fd, 0);
	if (pixels == MAP_FAILED)
		exit(1);
	for (i = 0; i < size / 4; i++)
		pixels[i] = w->color == 0x1000000 ? 0 :
						    0xff000000 | w->color;
	munmap(pixels, size);
	pool = wl_shm_create_pool(shm, fd, size);
	buffer = wl_shm_pool_create_buffer(pool, 0, w->width, w->height,
					   w->width * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return buffer;
}

static void
new_window(struct wl_display *display, const char *name, const char *role,
	   int width, int height, uint32_t color)
{
	struct window *w = calloc(1, sizeof *w);

	snprintf(w->name, sizeof w->name, "%s", name);
	w->width = width;
	w->height = height;
	w->color = color;
	w->next = windows;
	windows = w;
	w->surface = wl_compositor_create_surface(compositor);
	if (!strcmp(role, "wl_shell")) {
		w->wl_role = wl_shell_get_shell_surface(wl_shell, w->surface);
		wl_shell_surface_set_toplevel(w->wl_role);
	} else if (!strcmp(role, "xdg")) {
		w->xdg_surface =
			xdg_wm_base_get_xdg_surface(wm_base, w->surface);
		xdg_surface_add_listener(w->xdg_surface, &xdg_surface_listener,
					 w);
		w->toplevel = xdg_surface_get_toplevel(w->xdg_surface);
		xdg_toplevel_add_listener(w->toplevel, &toplevel_listener, w);
		wl_surface_commit(w->surface);
	}
	if (!strcmp(role, "plain"))
		return;
	w->webos = wl_webos_shell_get_shell_surface(webos_shell, w->surface);
	wl_webos_shell_surface_add_listener(w->webos, &webos_listener, w);
	wl_display_roundtrip(display);
}

static void
destroy_window(struct window *w)
{
	struct window **link;

	if (w->webos)
		wl_webos_shell_surface_destroy(w->webos);
	if (w->toplevel)
		xdg_toplevel_destroy(w->toplevel);
	if (w->xdg_surface)
		xdg_surface_destroy(w->xdg_surface);
	if (w->wl_role)
		wl_shell_surface_destroy(w->wl_role);
	wl_surface_destroy(w->surface);
	for (link = &windows; *link != w; link = &(*link)->next)
		;
	*link = w->next;
	free(w);
}

/* A surface group or one of its layers. */
struct group {
	char name[64];
	struct wl_webos_surface_group *group;
	struct wl_webos_surface_group_layer *layer;
	struct group *next;
};

static struct group *all_groups;

static struct group *
find_group(const char *name)
{
	struct group *g;

	for (g = all_groups; g; g = g->next)
		if (!strcmp(g->name, name))
			return g;
	fprintf(stderr, "no group %s\n", name);
	exit(1);
}

static struct group *
new_group(const char *name)
{
	struct group *g = calloc(1, sizeof *g);

	snprintf(g->name, sizeof g->name, "%s", name);
	g->next = all_groups;
	all_groups = g;
	return g;
}

static void
on_owner_destroyed(void *data, struct wl_webos_surface_group *group)
{
	printf("%s owner destroyed\n", ((struct group *)data)->name);
}

static const struct wl_webos_surface_group_listener group_listener = {
	.owner_destroyed = on_owner_destroyed,
};

static void
on_layer_attached(void *data, struct wl_webos_surface_group_layer *layer)
{
	printf("%s attached\n", ((struct group *)data)->name);
}

static void
on_layer_detached(void *data, struct wl_webos_surface_group_layer *layer)
{
	printf("%s detached\n", ((struct group *)data)->name);
}

static const struct wl_webos_surface_group_layer_listener layer_listener = {
	.surface_attached = on_layer_attached,
	.surface_detached = on_layer_detached,
};

static void
on_cursor(void *data, struct wl_webos_input_manager *manager, uint32_t visible,
	  struct wl_webos_seat *seat)
{
	printf("cursor %u\n", visible);
}

static const struct wl_webos_input_manager_listener input_listener = {
	.cursor_visibility = on_cursor,
};

static void
on_seat_info(void *data, struct wl_webos_seat *seat, uint32_t id,
	     const char *name, uint32_t designator, uint32_t capabilities)
{
	printf("seat %u '%s' %u %u\n", id, name, designator, capabilities);
}

static const struct wl_webos_seat_listener webos_seat_listener = {
	.info = on_seat_info,
};

static bool
run_group(char *line)
{
	char name[64], a[256], b[256];
	int z;
	struct group *g;

	if (sscanf(line, "group %63s %255s %255s", name, a, b) == 3) {
		g = new_group(name);
		g->group = wl_webos_surface_group_compositor_create_surface_group(
			groups, find(a)->surface, b);
		wl_webos_surface_group_add_listener(g->group, &group_listener,
						    g);
	} else if (sscanf(line, "join %63s %255s", name, a) == 2) {
		g = new_group(name);
		g->group = wl_webos_surface_group_compositor_get_surface_group(
			groups, a);
		wl_webos_surface_group_add_listener(g->group, &group_listener,
						    g);
	} else if (sscanf(line, "layer %63s %255s %255s %d", name, a, b, &z) ==
		   4) {
		g = new_group(name);
		g->layer = wl_webos_surface_group_create_layer(
			find_group(a)->group, b, z);
		wl_webos_surface_group_layer_add_listener(g->layer,
							  &layer_listener, g);
	} else if (sscanf(line, "enter %63s %255s %255s", name, a, b) == 3) {
		wl_webos_surface_group_attach(find_group(name)->group,
					      find(a)->surface, b);
	} else if (sscanf(line, "any %63s %255s", name, a) == 2) {
		wl_webos_surface_group_attach_anonymous(
			find_group(name)->group, find(a)->surface, 1);
	} else if (sscanf(line, "leave %63s %255s", name, a) == 2) {
		wl_webos_surface_group_detach(find_group(name)->group,
					      find(a)->surface);
	} else if (sscanf(line, "allow %63s %d", name, &z) == 2) {
		wl_webos_surface_group_allow_anonymous_layers(
			find_group(name)->group, z);
	} else if (sscanf(line, "drop %63s", name) == 1) {
		g = find_group(name);
		if (g->group)
			wl_webos_surface_group_destroy(g->group);
		else
			wl_webos_surface_group_layer_destroy(g->layer);
	} else if (!strcmp(line, "seat\n")) {
		struct wl_webos_seat *webos_seat =
			wl_webos_input_manager_get_webos_seat(input_manager,
							      seat);

		wl_webos_seat_add_listener(webos_seat, &webos_seat_listener,
					   NULL);
		wl_webos_gyroscope_request_data(
			wl_webos_seat_get_gyroscope(webos_seat), 1);
		wl_webos_accelerometer_request_data(
			wl_webos_seat_get_accelerometer(webos_seat), 1);
		wl_webos_input_manager_set_cursor_visibility(input_manager, 1);
	} else {
		return false;
	}
	return true;
}

/* Text input, from the side of the app */
struct text {
	char name[64];
	struct text_model *model;
	struct text *next;
};

static struct text *all_texts;

static struct text *
find_text(const char *name)
{
	struct text *t;

	for (t = all_texts; t; t = t->next)
		if (!strcmp(t->name, name))
			return t;
	fprintf(stderr, "no text %s\n", name);
	exit(1);
}

static void
on_commit(void *data, struct text_model *m, uint32_t serial, const char *text)
{
	printf("%s text %s\n", ((struct text *)data)->name, text);
}

static void
on_preedit(void *data, struct text_model *m, uint32_t serial, const char *text,
	   const char *commit)
{
	printf("%s preedit %s\n", ((struct text *)data)->name, text);
}

static void
on_delete(void *data, struct text_model *m, uint32_t serial, int32_t index,
	  uint32_t length)
{
}

static void
on_text_cursor(void *data, struct text_model *m, uint32_t serial, int32_t index,
	       int32_t anchor)
{
}

static void
on_styling(void *data, struct text_model *m, uint32_t serial, uint32_t index,
	   uint32_t length, uint32_t style)
{
}

static void
on_preedit_cursor(void *data, struct text_model *m, uint32_t serial,
		  int32_t index)
{
}

static void
on_modifiers_map(void *data, struct text_model *m, struct wl_array *map)
{
}

static void
on_keysym(void *data, struct text_model *m, uint32_t serial, uint32_t time,
	  uint32_t sym, uint32_t state, uint32_t modifiers)
{
	printf("%s keysym %u %u\n", ((struct text *)data)->name, sym, state);
}

static void
on_text_enter(void *data, struct text_model *m, struct wl_surface *surface)
{
	printf("%s enter\n", ((struct text *)data)->name);
}

static void
on_text_leave(void *data, struct text_model *m)
{
	printf("%s leave\n", ((struct text *)data)->name);
}

static void
on_panel_state(void *data, struct text_model *m, uint32_t state)
{
	printf("%s panel %u\n", ((struct text *)data)->name, state);
}

static void
on_panel_rect(void *data, struct text_model *m, int32_t x, int32_t y,
	      uint32_t width, uint32_t height)
{
	printf("%s rect %d %d %u %u\n", ((struct text *)data)->name, x, y,
	       width, height);
}

static const struct text_model_listener text_listener = {
	.commit_string = on_commit,
	.preedit_string = on_preedit,
	.delete_surrounding_text = on_delete,
	.cursor_position = on_text_cursor,
	.preedit_styling = on_styling,
	.preedit_cursor = on_preedit_cursor,
	.modifiers_map = on_modifiers_map,
	.keysym = on_keysym,
	.enter = on_text_enter,
	.leave = on_text_leave,
	.input_panel_state = on_panel_state,
	.input_panel_rect = on_panel_rect,
};

/* Text input, from the side of the keyboard */
static struct input_method *method;
static struct input_panel *panel;
static struct input_method_context *context;

static void
on_ctx_around(void *data, struct input_method_context *c, const char *text,
	      uint32_t cursor, uint32_t anchor)
{
	printf("ctx around %s\n", text);
}

static void
on_ctx_reset(void *data, struct input_method_context *c, uint32_t serial)
{
	printf("ctx reset\n");
}

static void
on_ctx_type(void *data, struct input_method_context *c, uint32_t hint,
	    uint32_t purpose)
{
	printf("ctx type %u %u\n", hint, purpose);
}

static void
on_ctx_action(void *data, struct input_method_context *c, uint32_t button,
	      uint32_t index)
{
}

static void
on_ctx_commit(void *data, struct input_method_context *c)
{
	printf("ctx commit\n");
}

static void
on_ctx_length(void *data, struct input_method_context *c, uint32_t length)
{
}

static void
on_ctx_platform(void *data, struct input_method_context *c, const char *text)
{
}

static void
on_ctx_enter_key(void *data, struct input_method_context *c, uint32_t type)
{
}

static const struct input_method_context_listener context_listener = {
	.surrounding_text = on_ctx_around,
	.reset = on_ctx_reset,
	.content_type = on_ctx_type,
	.invoke_action = on_ctx_action,
	.commit = on_ctx_commit,
	.max_text_length = on_ctx_length,
	.platform_data = on_ctx_platform,
	.enter_key_type = on_ctx_enter_key,
};

static void
on_activate(void *data, struct input_method *m, struct input_method_context *c,
	    uint32_t serial)
{
	printf("ime activate\n");
	context = c;
	input_method_context_add_listener(c, &context_listener, NULL);
}

static void
on_deactivate(void *data, struct input_method *m,
	      struct input_method_context *c)
{
	printf("ime deactivate\n");
}

static void
on_show_panel(void *data, struct input_method *m,
	      struct input_method_context *c)
{
	printf("ime show\n");
}

static void
on_hide_panel(void *data, struct input_method *m,
	      struct input_method_context *c)
{
	printf("ime hide\n");
}

static const struct input_method_listener method_listener = {
	.activate = on_activate,
	.deactivate = on_deactivate,
	.show_input_panel = on_show_panel,
	.hide_input_panel = on_hide_panel,
};

static void
on_output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
		   int32_t width, int32_t height, int32_t subpixel,
		   const char *make, const char *model, int32_t transform)
{
	printf("output %s\n", model);
}

static void
on_output_mode(void *d, struct wl_output *o, uint32_t flags, int32_t width,
	       int32_t height, int32_t refresh)
{
}

static const struct wl_output_listener output_listener = {
	.geometry = on_output_geometry,
	.mode = on_output_mode,
};

static void
grab_no_enter(void *d, struct wl_keyboard *k, uint32_t serial,
	      struct wl_surface *surface, struct wl_array *keys)
{
}

static void
grab_no_leave(void *d, struct wl_keyboard *k, uint32_t serial,
	      struct wl_surface *surface)
{
}

static void
grab_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time,
	 uint32_t key, uint32_t state)
{
	printf("grab key %u %u\n", key, state);
}

static void
grab_mods(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
	  uint32_t latched, uint32_t locked, uint32_t group)
{
	printf("grab mods %u\n", depressed);
}

static const struct wl_keyboard_listener grab_listener = {
	.keymap = key_keymap,
	.enter = grab_no_enter,
	.leave = grab_no_leave,
	.key = grab_key,
	.modifiers = grab_mods,
};

static void
on_frame(void *data, struct wl_callback *callback, uint32_t time)
{
	printf("%s frame\n", ((struct window *)data)->name);
	wl_callback_destroy(callback);
}

static const struct wl_callback_listener frame_listener = {
	.done = on_frame,
};

static bool
run_text(char *line)
{
	char name[64], a[256];
	unsigned n[4];
	int x, y;
	struct text *t;

	if (sscanf(line, "text %63s", name) == 1 && line[4] == ' ') {
		t = calloc(1, sizeof *t);
		snprintf(t->name, sizeof t->name, "%s", name);
		t->next = all_texts;
		all_texts = t;
		t->model = text_model_factory_create_text_model(texts);
		text_model_add_listener(t->model, &text_listener, t);
	} else if (sscanf(line, "text-on %63s %255s", name, a) == 2) {
		text_model_activate(find_text(name)->model, 0, seat,
				    find(a)->surface);
	} else if (sscanf(line, "text-off %63s", name) == 1) {
		text_model_deactivate(find_text(name)->model, seat);
	} else if (sscanf(line, "text-show %63s", name) == 1) {
		text_model_show_input_panel(find_text(name)->model);
	} else if (sscanf(line, "text-hide %63s", name) == 1) {
		text_model_hide_input_panel(find_text(name)->model);
	} else if (sscanf(line, "text-type %63s %u %u", name, n, n + 1) == 3) {
		text_model_set_content_type(find_text(name)->model, n[0], n[1]);
	} else if (sscanf(line, "text-around %63s %255s", name, a) == 2) {
		text_model_set_surrounding_text(find_text(name)->model, a, 0,
						0);
	} else if (sscanf(line, "text-rect %63s %u %u %u %u", name, n, n + 1,
			  n + 2, n + 3) == 5) {
		text_model_set_input_panel_rect(find_text(name)->model, n[0],
						n[1], n[2], n[3]);
	} else if (sscanf(line, "text-norect %63s", name) == 1) {
		text_model_reset_input_panel_rect(find_text(name)->model);
	} else if (!strncmp(line, "show-motion", 11)) {
		show_motion = true;
	} else if (!strncmp(line, "output", 6)) {
		wl_output_add_listener(wl_registry_bind(registry, output_name,
							&wl_output_interface,
							1),
				       &output_listener, NULL);
	} else if (sscanf(line, "nocursor %u", n) == 1) {
		wl_pointer_set_cursor(pointer, pointer_serial, NULL, 0, 0);
	} else if (sscanf(line, "cursor %63s %d %d", name, &x, &y) == 3) {
		wl_pointer_set_cursor(pointer, pointer_serial,
				      find(name)->surface, x, y);
	} else if (sscanf(line, "surface %63s %d %d %x", name, &x, &y, n) ==
		   4) {
		struct window *w = calloc(1, sizeof *w);

		snprintf(w->name, sizeof w->name, "%s", name);
		w->width = x;
		w->height = y;
		w->color = n[0];
		w->surface = wl_compositor_create_surface(compositor);
		w->next = windows;
		windows = w;
	} else if (sscanf(line, "frame %63s", name) == 1) {
		struct window *w = find(name);

		wl_callback_add_listener(wl_surface_frame(w->surface),
					 &frame_listener, w);
		wl_surface_commit(w->surface);
	} else if (sscanf(line, "ime %u", n) == 1) {
		method = wl_registry_bind(registry, method_name,
					  &input_method_interface, 2);
		input_method_add_listener(method, &method_listener, NULL);
		input_method_set_display_id(method, n[0]);
		panel = wl_registry_bind(registry, panel_name,
					 &input_panel_interface, 1);
	} else if (sscanf(line, "panel %63s", name) == 1) {
		input_panel_get_input_panel_surface(panel, find(name)->surface);
	} else if (sscanf(line, "ime-commit %255s", a) == 1) {
		input_method_context_commit_string(context, 0, a);
	} else if (!strcmp(line, "ime-grab\n")) {
		wl_keyboard_add_listener(
			input_method_context_grab_keyboard(context),
			&grab_listener, NULL);
	} else if (!strcmp(line, "ime-drop\n")) {
		input_method_context_destroy(context);
	} else {
		return false;
	}
	return true;
}

static struct wl_region *
region(const int *box)
{
	struct wl_region *r = wl_compositor_create_region(compositor);

	wl_region_add(r, box[0], box[1], box[2], box[3]);
	return r;
}

static bool
run_video(char *line)
{
	char name[64], a[256], b[256];
	int n[12];
	unsigned value;
	struct video *v;

	if (sscanf(line, "export %63s %255s", name, a) == 2) {
		v = new_video(name);
		v->exported = wl_webos_foreign_export_element(
			foreign, find(a)->surface, 0);
		wl_webos_exported_add_listener(v->exported, &exported_listener,
					       v);
	} else if (sscanf(line, "import %63s %255s", name, a) == 2) {
		v = new_video(name);
		v->imported = wl_webos_foreign_import_element(foreign, a, 0);
		wl_webos_imported_add_listener(v->imported, &imported_listener,
					       v);
	} else if (sscanf(line, "region %63s %d %d %d %d %d %d %d %d", name, n,
			  n + 1, n + 2, n + 3, n + 4, n + 5, n + 6,
			  n + 7) == 9) {
		wl_webos_exported_set_exported_window(
			find_video(name)->exported, region(n), region(n + 4));
	} else if (sscanf(line, "crop %63s %d %d %d %d %d %d %d %d %d %d %d %d",
			  name, n, n + 1, n + 2, n + 3, n + 4, n + 5, n + 6,
			  n + 7, n + 8, n + 9, n + 10, n + 11) == 13) {
		wl_webos_exported_set_crop_region(find_video(name)->exported,
						  region(n), region(n + 4),
						  region(n + 8));
	} else if (sscanf(line, "exprop %63s %255s %255s", name, a, b) == 3) {
		wl_webos_exported_set_property(find_video(name)->exported, a,
					       b);
	} else if (sscanf(line, "attach %63s %255s", name, a) == 2) {
		wl_webos_imported_attach_surface(find_video(name)->imported,
						 find(a)->surface);
	} else if (sscanf(line, "detach %63s %255s", name, a) == 2) {
		wl_webos_imported_detach_surface(find_video(name)->imported,
						 find(a)->surface);
	} else if (sscanf(line, "punch %63s", name) == 1) {
		wl_webos_imported_attach_punchthrough(
			find_video(name)->imported);
	} else if (sscanf(line, "align %63s %u", name, &value) == 2) {
		wl_webos_imported_set_surface_alignment(
			find_video(name)->imported, value);
	} else if (sscanf(line, "unexport %63s", name) == 1) {
		wl_webos_exported_destroy(find_video(name)->exported);
	} else if (sscanf(line, "unimport %63s", name) == 1) {
		wl_webos_imported_destroy(find_video(name)->imported);
	} else {
		return false;
	}
	return true;
}

static void
run(struct wl_display *display, char *line)
{
	char name[64], a[256], b[512];
	int width, height;
	unsigned value;
	struct window *w;

	if (sscanf(line, "new %63s %255s %d %d %x", name, a, &width, &height,
		   &value) == 5) {
		new_window(display, name, a, width, height, value);
	} else if (sscanf(line, "prop %63s %255s %511s", name, a, b) == 3) {
		wl_webos_shell_surface_set_property(find(name)->webos, a, b);
	} else if (sscanf(line, "map %63s", name) == 1) {
		w = find(name);
		wl_surface_attach(w->surface, make_buffer(w), 0, 0);
		wl_surface_damage(w->surface, 0, 0, w->width, w->height);
		wl_surface_commit(w->surface);
	} else if (sscanf(line, "unmap %63s", name) == 1) {
		w = find(name);
		wl_surface_attach(w->surface, NULL, 0, 0);
		wl_surface_commit(w->surface);
	} else if (sscanf(line, "destroy %63s", name) == 1) {
		destroy_window(find(name));
	} else if (sscanf(line, "state %63s %u", name, &value) == 2) {
		wl_webos_shell_surface_set_state(find(name)->webos, value);
	} else if (sscanf(line, "hint %63s %u", name, &value) == 2) {
		wl_webos_shell_surface_set_location_hint(find(name)->webos,
							 value);
	} else if (sscanf(line, "addon %63s %255s", name, a) == 2) {
		wl_webos_shell_surface_set_addon(find(name)->webos, a);
	} else if (!strncmp(line, "sync", 4)) {
		/* Twice, as the shell does some work once it is idle. */
		wl_display_roundtrip(display);
		if (wl_display_roundtrip(display) >= 0)
			printf("synced\n");
	} else if (!run_video(line) && !run_group(line) && !run_text(line)) {
		fprintf(stderr, "what is: %s", line);
		exit(1);
	}
}

static void
on_pointer_enter(void *d, struct wl_pointer *p, uint32_t serial,
		 struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
	pointer_serial = serial;
}

static void
on_pointer_leave(void *d, struct wl_pointer *p, uint32_t serial,
		 struct wl_surface *surface)
{
}

static void
on_pointer_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x,
		  wl_fixed_t y)
{
	if (show_motion)
		printf("motion %d %d\n", wl_fixed_to_int(x),
		       wl_fixed_to_int(y));
}

static void
on_pointer_button(void *d, struct wl_pointer *p, uint32_t serial, uint32_t time,
		  uint32_t button, uint32_t state)
{
	printf("button %u\n", state);
}

static void
on_pointer_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis,
		wl_fixed_t value)
{
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = on_pointer_enter,
	.leave = on_pointer_leave,
	.motion = on_pointer_motion,
	.button = on_pointer_button,
	.axis = on_pointer_axis,
};

static void
on_touch_down(void *d, struct wl_touch *t, uint32_t serial, uint32_t time,
	      struct wl_surface *surface, int32_t id, wl_fixed_t x,
	      wl_fixed_t y)
{
	printf("%s touch %d %d\n", name_of(surface), wl_fixed_to_int(x),
	       wl_fixed_to_int(y));
}

static void
on_touch_up(void *d, struct wl_touch *t, uint32_t serial, uint32_t time,
	    int32_t id)
{
	printf("touch up\n");
}

static void
on_touch_motion(void *d, struct wl_touch *t, uint32_t time, int32_t id,
		wl_fixed_t x, wl_fixed_t y)
{
	printf("touch to %d %d\n", wl_fixed_to_int(x), wl_fixed_to_int(y));
}

static void
on_touch_frame(void *d, struct wl_touch *t)
{
}

static void
on_touch_cancel(void *d, struct wl_touch *t)
{
}

static const struct wl_touch_listener touch_listener = {
	.down = on_touch_down,
	.up = on_touch_up,
	.motion = on_touch_motion,
	.frame = on_touch_frame,
	.cancel = on_touch_cancel,
};

static void
on_capabilities(void *d, struct wl_seat *s, uint32_t capabilities)
{
	static struct wl_touch *touch;

	if (!(capabilities & WL_SEAT_CAPABILITY_TOUCH) || touch)
		return;
	touch = wl_seat_get_touch(s);
	wl_touch_add_listener(touch, &touch_listener, NULL);
}

static const struct wl_seat_listener seat_listener = {
	.capabilities = on_capabilities,
};

static void
listen_input(void)
{
	if (seat) {
		wl_seat_add_listener(seat, &seat_listener, NULL);
		pointer = wl_seat_get_pointer(seat);
		wl_pointer_add_listener(pointer, &pointer_listener, NULL);
	}
	if (input_manager)
		wl_webos_input_manager_add_listener(input_manager,
						    &input_listener, NULL);
}

int
main(void)
{
	struct wl_display *display = wl_display_connect(NULL);
	char line[1024];

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (!display) {
		perror("connect");
		return 1;
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	listen_input();
	if (seat)
		wl_keyboard_add_listener(wl_seat_get_keyboard(seat),
					 &keyboard_listener, NULL);
	wl_display_roundtrip(display);

	while (fgets(line, sizeof line, stdin)) {
		run(display, line);
		if (wl_display_flush(display) < 0 ||
		    wl_display_get_error(display)) {
			printf("protocol error\n");
			return 1;
		}
	}
	return 0;
}
