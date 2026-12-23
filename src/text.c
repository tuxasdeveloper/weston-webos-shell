/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Text input: text_model for apps, input_method and input_panel for the
 * on-screen keyboard.
 *
 * An app creates a text model and activates it when a text field gets the
 * focus. The keyboard of that display then gets a context, through which the
 * two talk until the model or the focus goes away. There is one keyboard, a
 * client of its own, for every display.
 */
#include <stdlib.h>

#include <wayland-input-method-server-protocol.h>
#include <wayland-server.h>
#include <wayland-text-server-protocol.h>

#include <libweston/zalloc.h>

#include "shell.h"

/* The keyboard of one display. */
struct webos_method {
	struct webos_shell *shell;
	struct wl_list link; /* webos_shell::methods, oldest first */
	struct wl_resource *resource;
	int display_id;
	struct wl_list contexts; /* text_context::link */
	/* The one that was activated last and is still in use. */
	struct text_context *active;

	/* What apps were told last about the panel. */
	bool panel_shown;
	struct weston_geometry panel_rect;

	/* Hardware keys go to grab_resource while this is set. */
	struct weston_keyboard *grabbed;
	struct wl_resource *grab_resource;
};

struct text_model {
	struct webos_shell *shell;
	struct wl_list link; /* webos_shell::text_models */
	struct wl_resource *resource;
	/* The keyboard it was last activated for. */
	struct webos_method *method;
	/* Only to compare with: the focus leaves before the surface goes. */
	struct weston_surface *surface;
	bool active;
	/* Where the app wants the panel, in its own coordinates. */
	bool has_preferred_rect;
	struct weston_geometry preferred_rect;
};

struct text_context {
	struct wl_list link; /* webos_method::contexts */
	struct wl_resource *resource;
	struct webos_method *method;
	/* Outlives its use, as a keyboard may still commit text at the end. */
	struct text_model *model;
};

/*
 * Keys. This uses the grab that Weston has for input methods in each keyboard,
 * as that is the only one that leaves the keys of the system, like Home, alone.
 */

static void
grab_key(struct weston_keyboard_grab *grab, const struct timespec *time,
	 uint32_t key, uint32_t state)
{
	struct weston_keyboard *keyboard = grab->keyboard;
	struct wl_display *display = keyboard->seat->compositor->wl_display;

	if (keyboard->input_method_resource)
		wl_keyboard_send_key(
			keyboard->input_method_resource,
			wl_display_next_serial(display),
			time->tv_sec * 1000 + time->tv_nsec / 1000000, key,
			state);
}

static void
grab_modifiers(struct weston_keyboard_grab *grab, uint32_t serial,
	       uint32_t depressed, uint32_t latched, uint32_t locked,
	       uint32_t group)
{
	struct weston_keyboard *keyboard = grab->keyboard;

	if (keyboard->input_method_resource)
		wl_keyboard_send_modifiers(keyboard->input_method_resource,
					   serial, depressed, latched, locked,
					   group);
}

static void
grab_release(struct webos_method *method)
{
	struct weston_keyboard *keyboard = method->grabbed;

	if (method->grab_resource)
		wl_resource_set_user_data(method->grab_resource, NULL);
	method->grab_resource = NULL;
	method->grabbed = NULL;
	if (!keyboard)
		return;
	keyboard->input_method_resource = NULL;
	if (keyboard->grab == &keyboard->input_method_grab)
		weston_keyboard_end_grab(keyboard);
}

static void
grab_cancel(struct weston_keyboard_grab *grab)
{
	struct weston_keyboard *keyboard = grab->keyboard;

	if (keyboard->input_method_resource)
		grab_release(wl_resource_get_user_data(
			keyboard->input_method_resource));
	else
		weston_keyboard_end_grab(keyboard);
}

static const struct weston_keyboard_grab_interface grab_interface = {
	.key = grab_key,
	.modifiers = grab_modifiers,
	.cancel = grab_cancel,
};

static void
grab_resource_destroyed(struct wl_resource *resource)
{
	struct webos_method *method = wl_resource_get_user_data(resource);

	if (method)
		grab_release(method);
}

void
webos_text_seat_destroyed(struct webos_shell *shell, struct weston_seat *seat)
{
	struct webos_method *method;

	wl_list_for_each(method, &shell->methods, link)
		if (method->grabbed && method->grabbed->seat == seat)
			grab_release(method);
}

/* Models */

static bool
model_in_use(struct text_model *model)
{
	return model->method && model->method->active &&
	       model->method->active->model == model;
}

/* Ends the use of a method, if any, and tells both sides. */
static void
method_deactivate(struct webos_method *method)
{
	struct text_context *context = method->active;
	struct text_model *model;

	if (!context)
		return;
	model = context->model;
	method->active = NULL;
	if (method->resource)
		input_method_send_deactivate(method->resource,
					     context->resource);
	grab_release(method);
	if (model) {
		model->active = false;
		text_model_send_input_panel_state(model->resource, 0);
		text_model_send_leave(model->resource);
	}
}

static struct webos_method *
method_by_display(struct webos_shell *shell, int display_id)
{
	struct webos_method *method;

	wl_list_for_each(method, &shell->methods, link)
		if (method->display_id == display_id)
			return method;
	return NULL;
}

/* The app that currently types may want the panel at a place of its own. */
bool
webos_text_panel_place(struct webos_display *display,
		       struct weston_geometry *rect)
{
	struct webos_method *method =
		method_by_display(display->shell, display->id);
	struct text_model *model =
		method && method->active ? method->active->model : NULL;
	struct webos_window *window;

	if (!model || !model->has_preferred_rect ||
	    model->preferred_rect.width <= 0 ||
	    model->preferred_rect.height <= 0)
		return false;
	window = display->shell->focus;
	if (!window || window->surface != model->surface)
		return false;
	rect->x = window->placed_x +
		  model->preferred_rect.x * window->placed_scale;
	rect->y = window->placed_y +
		  model->preferred_rect.y * window->placed_scale;
	rect->width = model->preferred_rect.width * window->placed_scale;
	rect->height = model->preferred_rect.height * window->placed_scale;
	return true;
}

static bool
same_rect(const struct weston_geometry *a, const struct weston_geometry *b)
{
	return a->x == b->x && a->y == b->y && a->width == b->width &&
	       a->height == b->height;
}

/* Apps make room for the panel, so they need to know where it is. */
void
webos_text_panel_changed(struct webos_display *display, bool shown,
			 const struct weston_geometry *rect)
{
	struct webos_method *method =
		method_by_display(display->shell, display->id);
	struct text_model *model;
	bool new_state, new_rect;

	if (!method)
		return;
	new_state = method->panel_shown != shown;
	new_rect = shown &&
		   (new_state || !same_rect(&method->panel_rect, rect));
	method->panel_shown = shown;
	if (shown)
		method->panel_rect = *rect;

	wl_list_for_each(model, &display->shell->text_models, link) {
		if (model->method != method)
			continue;
		if (new_state)
			text_model_send_input_panel_state(model->resource,
							  shown);
		if (new_rect)
			text_model_send_input_panel_rect(
				model->resource, rect->x, rect->y, rect->width,
				rect->height);
	}
}

/* Something else has taken the place of the keyboard. */
void
webos_text_dismiss(struct webos_display *display)
{
	struct webos_method *method =
		method_by_display(display->shell, display->id);

	if (method)
		method_deactivate(method);
}

void
webos_text_focus_changed(struct webos_shell *shell)
{
	struct webos_method *method;

	wl_list_for_each(method, &shell->methods, link) {
		struct text_model *model =
			method->active ? method->active->model : NULL;

		if (model && (!shell->focus ||
			      shell->focus->surface != model->surface))
			method_deactivate(method);
	}
}

/* Requests of the keyboard, passed on to the app */

static void
handle_destroy_resource(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static struct wl_resource *
model_resource(struct wl_resource *context_resource)
{
	struct text_context *context =
		wl_resource_get_user_data(context_resource);

	return context->model ? context->model->resource : NULL;
}

static void
context_commit_string(struct wl_client *client, struct wl_resource *resource,
		      uint32_t serial, const char *text)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_commit_string(model, serial, text);
}

static void
context_preedit_string(struct wl_client *client, struct wl_resource *resource,
		       uint32_t serial, const char *text, const char *commit)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_preedit_string(model, serial, text, commit);
}

static void
context_preedit_styling(struct wl_client *client, struct wl_resource *resource,
			uint32_t serial, uint32_t index, uint32_t length,
			uint32_t style)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_preedit_styling(model, serial, index, length,
						style);
}

static void
context_preedit_cursor(struct wl_client *client, struct wl_resource *resource,
		       uint32_t serial, int32_t index)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_preedit_cursor(model, serial, index);
}

static void
context_delete_surrounding_text(struct wl_client *client,
				struct wl_resource *resource, uint32_t serial,
				int32_t index, uint32_t length)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_delete_surrounding_text(model, serial, index,
							length);
}

static void
context_cursor_position(struct wl_client *client, struct wl_resource *resource,
			uint32_t serial, int32_t index, int32_t anchor)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_cursor_position(model, serial, index, anchor);
}

static void
context_modifiers_map(struct wl_client *client, struct wl_resource *resource,
		      struct wl_array *map)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_modifiers_map(model, map);
}

static void
context_keysym(struct wl_client *client, struct wl_resource *resource,
	       uint32_t serial, uint32_t time, uint32_t sym, uint32_t state,
	       uint32_t modifiers)
{
	struct wl_resource *model = model_resource(resource);

	if (model)
		text_model_send_keysym(model, serial, time, sym, state,
				       modifiers);
}

static void
context_grab_keyboard(struct wl_client *client, struct wl_resource *resource,
		      uint32_t id)
{
	struct text_context *context = wl_resource_get_user_data(resource);
	struct webos_method *method = context->method;
	struct weston_keyboard *keyboard = NULL;
	struct wl_resource *grab_resource;
	struct webos_seat *seat;

	grab_resource = wl_resource_create(client, &wl_keyboard_interface, 1,
					   id);
	if (!grab_resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(grab_resource, NULL, NULL,
				       grab_resource_destroyed);

	if (method) {
		wl_list_for_each(seat, &method->shell->seats, link) {
			keyboard = weston_seat_get_keyboard(seat->seat);
			if (keyboard)
				break;
		}
	}
	if (!keyboard || method->active != context)
		return;

	weston_keyboard_send_keymap(keyboard, grab_resource);
	wl_keyboard_send_modifiers(
		grab_resource,
		wl_display_next_serial(method->shell->compositor->wl_display),
		keyboard->modifiers.mods_depressed,
		keyboard->modifiers.mods_latched,
		keyboard->modifiers.mods_locked, keyboard->modifiers.group);

	grab_release(method);
	/* It may be another display's keyboard that has the keys. */
	if (keyboard->grab != &keyboard->default_grab)
		keyboard->grab->interface->cancel(keyboard->grab);

	wl_resource_set_user_data(grab_resource, method);
	method->grab_resource = grab_resource;
	method->grabbed = keyboard;
	keyboard->input_method_resource = grab_resource;
	keyboard->input_method_grab.interface = &grab_interface;
	weston_keyboard_start_grab(keyboard, &keyboard->input_method_grab);
}

/* Keys that the keyboard does not want come back as keysym instead. */
static void
context_key(struct wl_client *client, struct wl_resource *resource,
	    uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
}

static void
context_modifiers(struct wl_client *client, struct wl_resource *resource,
		  uint32_t serial, uint32_t depressed, uint32_t latched,
		  uint32_t locked, uint32_t group)
{
}

static const struct input_method_context_interface context_impl = {
	.destroy = handle_destroy_resource,
	.commit_string = context_commit_string,
	.preedit_string = context_preedit_string,
	.preedit_styling = context_preedit_styling,
	.preedit_cursor = context_preedit_cursor,
	.delete_surrounding_text = context_delete_surrounding_text,
	.cursor_position = context_cursor_position,
	.modifiers_map = context_modifiers_map,
	.keysym = context_keysym,
	.grab_keyboard = context_grab_keyboard,
	.key = context_key,
	.modifiers = context_modifiers,
};

static void
context_destroyed(struct wl_resource *resource)
{
	struct text_context *context = wl_resource_get_user_data(resource);
	struct webos_method *method = context->method;

	if (method && method->active == context) {
		/* The keyboard gave up by itself, so do not answer it. */
		method->active = NULL;
		grab_release(method);
		if (context->model) {
			context->model->active = false;
			text_model_send_input_panel_state(
				context->model->resource, 0);
			text_model_send_leave(context->model->resource);
		}
	}
	wl_list_remove(&context->link);
	free(context);
}

/* Requests of the app */

static void
relayout_panel(struct webos_shell *shell)
{
	struct webos_window *window;

	wl_list_for_each(window, &shell->windows, link)
		if (window->view_id == WEBOS_VIEW_KEYBOARD)
			webos_window_layout(window);
}

static struct wl_resource *
context_resource(struct text_model *model)
{
	return model_in_use(model) ? model->method->active->resource : NULL;
}

static void
model_set_surrounding_text(struct wl_client *client,
			   struct wl_resource *resource, const char *text,
			   uint32_t cursor, uint32_t anchor)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_surrounding_text(context, text,
							   cursor, anchor);
}

static void
model_activate(struct wl_client *client, struct wl_resource *resource,
	       uint32_t serial, struct wl_resource *seat,
	       struct wl_resource *surface_resource)
{
	struct text_model *model = wl_resource_get_user_data(resource);
	struct webos_shell *shell = model->shell;
	struct weston_surface *surface =
		wl_resource_get_user_data(surface_resource);
	struct webos_window *window = webos_window_from_surface(surface);
	struct webos_method *method;
	struct text_context *context;

	if (!window)
		return;
	method = method_by_display(shell, window->display ?
						  window->display->id :
						  window->display_affinity);
	if (!method) {
		weston_log("webos-shell: no keyboard for %s\n",
			   window->app_id);
		return;
	}
	if (model->active && model->method != method)
		method_deactivate(model->method);
	model->method = method;

	if (window->display && !webos_display_allows_keyboard(window->display))
		return;
	if (window != shell->focus) {
		weston_log("webos-shell: no text input for %s, which does not "
			   "have the focus\n",
			   window->app_id);
		text_model_send_leave(resource);
		return;
	}
	if (model->active)
		return;

	method_deactivate(method);

	context = zalloc(sizeof *context);
	if (!context) {
		wl_client_post_no_memory(client);
		return;
	}
	context->resource = wl_resource_create(
		wl_resource_get_client(method->resource),
		&input_method_context_interface, 1, 0);
	if (!context->resource) {
		free(context);
		wl_client_post_no_memory(client);
		return;
	}
	context->method = method;
	context->model = model;
	wl_list_insert(&method->contexts, &context->link);
	wl_resource_set_implementation(context->resource, &context_impl,
				       context, context_destroyed);

	method->active = context;
	model->active = true;
	model->surface = surface;
	input_method_send_activate(method->resource, context->resource,
				   shell->text_serial++);
	text_model_send_enter(resource, surface_resource);
	relayout_panel(shell);
}

/* The model is gone after this, and clients count on that. */
static void
model_deactivate(struct wl_client *client, struct wl_resource *resource,
		 struct wl_resource *seat)
{
	struct text_model *model = wl_resource_get_user_data(resource);

	if (model_in_use(model))
		method_deactivate(model->method);
	wl_resource_destroy(resource);
}

static void
model_reset(struct wl_client *client, struct wl_resource *resource,
	    uint32_t serial)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_reset(context, serial);
}

static void
model_set_cursor_rectangle(struct wl_client *client,
			   struct wl_resource *resource, int32_t x, int32_t y,
			   int32_t width, int32_t height)
{
}

static void
model_set_content_type(struct wl_client *client, struct wl_resource *resource,
		       uint32_t hint, uint32_t purpose)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_content_type(context, hint, purpose);
}

static void
model_invoke_action(struct wl_client *client, struct wl_resource *resource,
		    uint32_t button, uint32_t index)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_invoke_action(context, button, index);
}

static void
model_commit(struct wl_client *client, struct wl_resource *resource)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_commit(context);
}

static void
model_show_input_panel(struct wl_client *client, struct wl_resource *resource)
{
	struct text_model *model = wl_resource_get_user_data(resource);
	struct wl_resource *context = context_resource(model);

	if (context)
		input_method_send_show_input_panel(model->method->resource,
						   context);
}

static void
model_hide_input_panel(struct wl_client *client, struct wl_resource *resource)
{
	struct text_model *model = wl_resource_get_user_data(resource);
	struct wl_resource *context = context_resource(model);

	if (context)
		input_method_send_hide_input_panel(model->method->resource,
						   context);
}

static void
model_set_max_text_length(struct wl_client *client,
			  struct wl_resource *resource, uint32_t length)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_max_text_length(context, length);
}

static void
model_set_platform_data(struct wl_client *client, struct wl_resource *resource,
			const char *text)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_platform_data(context, text);
}

static void
model_set_enter_key_type(struct wl_client *client, struct wl_resource *resource,
			 uint32_t type)
{
	struct wl_resource *context =
		context_resource(wl_resource_get_user_data(resource));

	if (context)
		input_method_context_send_enter_key_type(context, type);
}

static void
model_set_input_panel_rect(struct wl_client *client,
			   struct wl_resource *resource, int32_t x, int32_t y,
			   uint32_t width, uint32_t height)
{
	struct text_model *model = wl_resource_get_user_data(resource);

	model->has_preferred_rect = true;
	model->preferred_rect.x = x;
	model->preferred_rect.y = y;
	model->preferred_rect.width = width;
	model->preferred_rect.height = height;
	if (model_in_use(model))
		relayout_panel(model->shell);
}

static void
model_reset_input_panel_rect(struct wl_client *client,
			     struct wl_resource *resource)
{
	struct text_model *model = wl_resource_get_user_data(resource);

	model->has_preferred_rect = false;
	if (model_in_use(model))
		relayout_panel(model->shell);
}

static const struct text_model_interface model_impl = {
	.set_surrounding_text = model_set_surrounding_text,
	.activate = model_activate,
	.deactivate = model_deactivate,
	.reset = model_reset,
	.set_cursor_rectangle = model_set_cursor_rectangle,
	.set_content_type = model_set_content_type,
	.invoke_action = model_invoke_action,
	.commit = model_commit,
	.show_input_panel = model_show_input_panel,
	.hide_input_panel = model_hide_input_panel,
	.set_max_text_length = model_set_max_text_length,
	.set_platform_data = model_set_platform_data,
	.set_enter_key_type = model_set_enter_key_type,
	.set_input_panel_rect = model_set_input_panel_rect,
	.reset_input_panel_rect = model_reset_input_panel_rect,
};

static void
model_destroyed(struct wl_resource *resource)
{
	struct text_model *model = wl_resource_get_user_data(resource);
	struct webos_method *method;
	struct text_context *context;

	/* First forget the model everywhere, as nothing can be sent to it. */
	wl_list_for_each(method, &model->shell->methods, link) {
		bool active = model_in_use(model) && model->method == method;

		wl_list_for_each(context, &method->contexts, link)
			if (context->model == model)
				context->model = NULL;
		if (active)
			method_deactivate(method);
	}
	wl_list_remove(&model->link);
	free(model);
}

static void
handle_create_text_model(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct text_model *model = zalloc(sizeof *model);

	if (model)
		model->resource = wl_resource_create(
			client, &text_model_interface, 1, id);
	if (!model || !model->resource) {
		free(model);
		wl_client_post_no_memory(client);
		return;
	}
	model->shell = shell;
	wl_list_insert(&shell->text_models, &model->link);
	wl_resource_set_implementation(model->resource, &model_impl, model,
				       model_destroyed);
}

static const struct text_model_factory_interface factory_impl = {
	.create_text_model = handle_create_text_model,
};

static void
bind_factory(struct wl_client *client, void *data, uint32_t version,
	     uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &text_model_factory_interface, version, id);

	if (!resource)
		wl_client_post_no_memory(client);
	else
		wl_resource_set_implementation(resource, &factory_impl, data,
					       NULL);
}

/* Keyboards */

static void
handle_set_display_id(struct wl_client *client, struct wl_resource *resource,
		      uint32_t id)
{
	struct webos_method *method = wl_resource_get_user_data(resource);

	weston_log("webos-shell: keyboard for display %u\n", id);
	method->display_id = id;
}

static const struct input_method_interface method_impl = {
	.set_display_id = handle_set_display_id,
};

static void
method_destroyed(struct wl_resource *resource)
{
	struct webos_method *method = wl_resource_get_user_data(resource);
	struct text_context *context, *next;
	struct text_model *model;

	method->resource = NULL;
	method_deactivate(method);
	wl_list_for_each_safe(context, next, &method->contexts, link) {
		context->method = NULL;
		wl_list_remove(&context->link);
		wl_list_init(&context->link);
	}
	wl_list_for_each(model, &method->shell->text_models, link)
		if (model->method == method)
			model->method = NULL;
	wl_list_remove(&method->link);
	free(method);
}

static void
bind_method(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct webos_shell *shell = data;
	struct webos_method *method = zalloc(sizeof *method);

	if (method)
		method->resource = wl_resource_create(
			client, &input_method_interface, version, id);
	if (!method || !method->resource) {
		free(method);
		wl_client_post_no_memory(client);
		return;
	}
	method->shell = shell;
	/* From version 2 on, the keyboard says which display it serves. */
	method->display_id = version >= 2 ? -1 : 0;
	wl_list_init(&method->contexts);
	wl_list_insert(shell->methods.prev, &method->link);
	wl_resource_set_implementation(method->resource, &method_impl, method,
				       method_destroyed);
}

static void
handle_set_toplevel(struct wl_client *client, struct wl_resource *resource,
		    uint32_t position)
{
}

static const struct input_panel_surface_interface panel_surface_impl = {
	.set_toplevel = handle_set_toplevel,
};

static void
handle_get_input_panel_surface(struct wl_client *client,
			       struct wl_resource *resource, uint32_t id,
			       struct wl_resource *surface_resource)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct webos_window *window = webos_window_get(
		shell, wl_resource_get_user_data(surface_resource));
	struct wl_resource *panel_surface = wl_resource_create(
		client, &input_panel_surface_interface, 1, id);
	struct webos_method *method;

	if (!window || !panel_surface) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(panel_surface, &panel_surface_impl, NULL,
				       NULL);
	wl_list_for_each(method, &shell->methods, link)
		if (method->display_id >= 0 &&
		    wl_resource_get_client(method->resource) == client)
			window->display_affinity = method->display_id;
	webos_window_set_property(window, "_WEBOS_WINDOW_TYPE",
				  "_WEBOS_WINDOW_TYPE_KEYBOARD");
}

static const struct input_panel_interface panel_impl = {
	.get_input_panel_surface = handle_get_input_panel_surface,
};

static void
bind_panel(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &input_panel_interface, version, id);

	if (!resource)
		wl_client_post_no_memory(client);
	else
		wl_resource_set_implementation(resource, &panel_impl, data,
					       NULL);
}

int
webos_text_init(struct webos_shell *shell)
{
	struct wl_display *display = shell->compositor->wl_display;

	shell->text_factory =
		wl_global_create(display, &text_model_factory_interface, 1,
				 shell, bind_factory);
	shell->input_method = wl_global_create(
		display, &input_method_interface, 2, shell, bind_method);
	shell->input_panel = wl_global_create(display, &input_panel_interface,
					      1, shell, bind_panel);
	return shell->text_factory && shell->input_method &&
			       shell->input_panel ?
		       0 :
		       -1;
}

void
webos_text_fini(struct webos_shell *shell)
{
	wl_global_destroy(shell->text_factory);
	wl_global_destroy(shell->input_method);
	wl_global_destroy(shell->input_panel);
}
