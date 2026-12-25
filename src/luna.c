/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The Luna service com.webos.surfacemanager, and calls to other services.
 *
 * Methods, parameters, replies and errors are those of luna-surfacemanager
 * with the auto UX. The application manager builds its own idea of what is in
 * the foreground from getForegroundAppInfo, so its details matter.
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <luna-service2/lunaservice.h>
#include <pbnjson.h>
#include <wayland-server.h>

#include <libweston/zalloc.h>

#include "capture.h"
#include "glib-loop.h"
#include "shell.h"

#define SERVICE_NAME "com.webos.surfacemanager"
#define FOREGROUND "getForegroundAppInfo"
#define MIRRORING "getAppMirroring"
#define CURSOR "setCursor"
#define RETRY_MS 1000

struct webos_luna {
	struct webos_shell *shell;
	struct webos_glib_loop *loop;
	LSHandle *handle;
	struct wl_event_source *retry;
	bool warned;
	struct wl_event_source *foreground_check;
	/* The apps and displays that subscribers were told about. */
	char *foreground;
	/* The call of setCursor whose picture is shown, while it is subscribed */
	LSMessage *cursor_call;
};

static void
log_error(const char *what, LSError *error)
{
	weston_log("webos-shell: %s: %s\n", what, error->message);
	LSErrorFree(error);
}

static jvalue_ref
json_string(const char *value)
{
	return jstring_create_copy(j_cstr_to_buffer(value));
}

/* Takes the value. */
static void
json_put(jvalue_ref object, const char *key, jvalue_ref value)
{
	jobject_put(object, json_string(key), value);
}

/* Takes the reply. */
static void
reply(LSHandle *handle, LSMessage *message, jvalue_ref object)
{
	LSError error;

	LSErrorInit(&error);
	if (!LSMessageReply(handle, message, jvalue_stringify(object), &error))
		log_error("reply", &error);
	j_release(&object);
}

static void
reply_error(LSHandle *handle, LSMessage *message, int code, const char *text)
{
	jvalue_ref object = jobject_create();

	json_put(object, "errorCode", jnumber_create_i32(code));
	json_put(object, "errorText", json_string(text));
	json_put(object, "returnValue", jboolean_create(false));
	reply(handle, message, object);
}

/* The parameters of a call, or NULL if it was answered already. */
static jvalue_ref
parse(LSHandle *handle, LSMessage *message)
{
	jvalue_ref params = jdom_create(
		j_cstr_to_buffer(LSMessageGetPayload(message)), jschema_all(),
		NULL);
	jvalue_ref subscribe;

	if (!jis_valid(params)) {
		j_release(&params);
		reply_error(handle, message, -1000, "Json parse error");
		return NULL;
	}
	if (jis_object(params) &&
	    jobject_get_exists(params, j_cstr_to_buffer("subscribe"),
			       &subscribe) &&
	    !jis_boolean(subscribe)) {
		j_release(&params);
		reply_error(handle, message, -1001,
			    "Invalid parameter type");
		return NULL;
	}
	return params;
}

/* Adds a subscription if the caller wants one, and says so in the reply. */
static void
reply_and_subscribe(LSHandle *handle, LSMessage *message, const char *key,
		    jvalue_ref object)
{
	LSError error;
	bool subscribed;

	if (LSMessageIsSubscription(message)) {
		LSErrorInit(&error);
		subscribed = LSSubscriptionAdd(handle, key, message, &error);
		if (!subscribed)
			log_error("subscribe", &error);
		json_put(object, "subscribed", jboolean_create(subscribed));
	}
	json_put(object, "returnValue", jboolean_create(true));
	reply(handle, message, object);
}

/* What is in the foreground */

typedef void (*foreground_func_t)(struct webos_window *window, void *data);

/* The top window of every level, bottom to top, display by display. */
static void
for_each_foreground(struct webos_shell *shell, foreground_func_t func,
		    void *data)
{
	struct webos_display *display;
	int id;

	wl_list_for_each(display, &shell->displays, link) {
		for (id = 0; id < WEBOS_VIEW_COUNT; id++) {
			struct webos_window *window =
				display->views[id].current;

			if (window && id != WEBOS_VIEW_KEYBOARD)
				func(window, data);
		}
	}
}

static void
add_app_info(struct webos_window *window, void *data)
{
	jvalue_ref list = data, info = jobject_create(), params;
	bool owner = webos_group_has_root(window->surface);
	char process_id[16] = "0";
	pid_t pid = 0;

	if (window->surface->resource) {
		wl_client_get_credentials(
			wl_resource_get_client(window->surface->resource), &pid,
			NULL, NULL);
		snprintf(process_id, sizeof process_id, "%d", (int)pid);
	}

	if (window->params[0])
		params = jdom_create(j_cstr_to_buffer(window->params),
				     jschema_all(), NULL);
	else
		params = jobject_create();
	if (!jis_valid(params)) {
		j_release(&params);
		params = json_string("JSON.parse: Parse error");
	}

	json_put(info, "appId", json_string(window->app_id));
	json_put(info, "displayId", jnumber_create_i32(window->display->id));
	json_put(info, "processId", json_string(process_id));
	json_put(info, "windowType", json_string(window->type_name));
	json_put(info, "windowGroup", jboolean_create(owner));
	json_put(info, "params", params);
	if (owner) {
		json_put(info, "windowGroupOwner", jboolean_create(true));
		json_put(info, "windowGroupOwnerId", json_string(""));
	}
	jarray_append(list, info);
}

static jvalue_ref
foreground_reply(struct webos_shell *shell)
{
	jvalue_ref object = jobject_create(), list = jarray_create(NULL);

	for_each_foreground(shell, add_app_info, list);
	json_put(object, "foregroundAppInfo", list);
	return object;
}

static bool
get_foreground_app_info(LSHandle *handle, LSMessage *message, void *data)
{
	struct webos_luna *luna = data;
	jvalue_ref params = parse(handle, message);

	if (!params)
		return true;
	j_release(&params);
	reply_and_subscribe(handle, message, FOREGROUND,
			    foreground_reply(luna->shell));
	return true;
}

static void
add_key(struct webos_window *window, void *data)
{
	g_string_append_printf(data, "%s:%d\n", window->app_id,
			       window->display->id);
}

static void
check_foreground(void *data)
{
	struct webos_luna *luna = data;
	GString *keys = g_string_new(NULL);
	jvalue_ref object;
	LSError error;

	luna->foreground_check = NULL;
	for_each_foreground(luna->shell, add_key, keys);
	if (!strcmp(keys->str, luna->foreground)) {
		g_string_free(keys, TRUE);
		return;
	}
	g_free(luna->foreground);
	luna->foreground = g_string_free(keys, FALSE);

	object = foreground_reply(luna->shell);
	json_put(object, "returnValue", jboolean_create(true));
	LSErrorInit(&error);
	if (!LSSubscriptionReply(luna->handle, FOREGROUND,
				 jvalue_stringify(object), &error))
		log_error("foreground app info", &error);
	j_release(&object);
	webos_glib_loop_kick(luna->loop);
}

void
webos_luna_foreground_changed(struct webos_shell *shell)
{
	struct webos_luna *luna = shell->luna;

	/* Later, so that only the end of a change is told. */
	if (luna && luna->handle && !luna->foreground_check)
		luna->foreground_check = wl_event_loop_add_idle(
			wl_display_get_event_loop(shell->compositor->wl_display),
			check_foreground, luna);
}

/* The same app on two displays */

static int
get_display_number(jvalue_ref params, const char *key, int *number)
{
	jvalue_ref value;

	if (!jis_object(params) ||
	    !jobject_get_exists(params, j_cstr_to_buffer(key), &value) ||
	    !jis_number(value))
		return -1;
	return jnumber_get_i32(value, number) == CONV_OK ? 0 : -1;
}

static bool
set_app_mirroring(LSHandle *handle, LSMessage *message, void *data)
{
	struct webos_luna *luna = data;
	jvalue_ref params = parse(handle, message), mirror = NULL;
	int from, to, count = wl_list_length(&luna->shell->displays);
	bool start;

	if (!params)
		return true;
	if (get_display_number(params, "from", &from) < 0 ||
	    get_display_number(params, "to", &to) < 0 ||
	    !jobject_get_exists(params, j_cstr_to_buffer("mirror"), &mirror) ||
	    !jis_boolean(mirror)) {
		j_release(&params);
		reply_error(handle, message, 1, "ERR_INVALID_COMMAND");
		return true;
	}
	jboolean_get(mirror, &start);
	j_release(&params);

	if (from < 0 || from >= count || to < 0 || to >= count)
		reply_error(handle, message, 3, "ERR_INVALID_DISPLAY");
	else if (from == to)
		reply_error(handle, message, 6, "ERR_SAME_DISPLAY");
	else if (!start)
		reply_error(handle, message, 4, "ERR_NO_MIRRORING");
	else
		/* Not there yet, and no supported board has two displays. */
		reply_error(handle, message, 10, "INTERNAL_ERROR");
	return true;
}

static bool
get_app_mirroring(LSHandle *handle, LSMessage *message, void *data)
{
	struct webos_luna *luna = data;
	jvalue_ref params = parse(handle, message), object, list, info;
	struct webos_display *display;

	if (!params)
		return true;
	j_release(&params);
	object = jobject_create();
	list = jarray_create(NULL);
	wl_list_for_each(display, &luna->shell->displays, link) {
		info = jobject_create();
		json_put(info, "displayId", jnumber_create_i32(display->id));
		json_put(info, "mirroringStatus", json_string("inactive"));
		jarray_append(list, info);
	}
	json_put(object, "mirroringInfo", list);
	reply_and_subscribe(handle, message, MIRRORING, object);
	return true;
}

/* The cursor */

/*
 * setCursor {"cursor": "<name>"} puts that picture of the cursor theme in
 * place of the arrow, for every app that has the arrow: a setting. "default"
 * is the arrow again.
 *
 * setCursor {"cursor": "<name>", "subscribe": true} shows the picture over
 * every app, whatever cursor the app set, for as long as the call is
 * subscribed: a service that moves the pointer for something else than a
 * mouse shows the user so. It ends when the caller cancels the call, or goes,
 * or calls again with "default". A later call takes the place of the earlier
 * one.
 */
static void
drop_cursor_call(struct webos_luna *luna)
{
	if (luna->cursor_call) {
		LSMessageUnref(luna->cursor_call);
		luna->cursor_call = NULL;
	}
}

static bool
set_cursor(LSHandle *handle, LSMessage *message, void *data)
{
	struct webos_luna *luna = data;
	jvalue_ref params = parse(handle, message), value = NULL;
	bool over = LSMessageIsSubscription(message), fallback;
	raw_buffer name;
	char *copy;
	int failed;

	if (!params)
		return true;
	if (!jobject_get_exists(params, j_cstr_to_buffer("cursor"), &value) ||
	    !jis_string(value)) {
		j_release(&params);
		reply_error(handle, message, 1, "ERR_INVALID_COMMAND");
		return true;
	}
	name = jstring_get_fast(value);
	copy = strndup(name.m_str, name.m_len);
	j_release(&params);
	if (!copy) {
		reply_error(handle, message, 10, "INTERNAL_ERROR");
		return true;
	}
	fallback = !strcmp(copy, "default");
	failed = webos_cursor_set(luna->shell, fallback ? NULL : copy, over);
	free(copy);
	if (failed < 0) {
		reply_error(handle, message, 3, "ERR_UNKNOWN_CURSOR");
		return true;
	}
	if (over) {
		drop_cursor_call(luna);
		if (!fallback) {
			luna->cursor_call = message;
			LSMessageRef(message);
		}
	}
	reply_and_subscribe(handle, message, CURSOR, jobject_create());
	return true;
}

/* A subscription went: the caller cancelled it, or left the bus. */
static bool
handle_cancel(LSHandle *handle, LSMessage *message, void *data)
{
	struct webos_luna *luna = data;

	if (luna->cursor_call &&
	    !strcmp(LSMessageGetUniqueToken(message),
		    LSMessageGetUniqueToken(luna->cursor_call))) {
		drop_cursor_call(luna);
		webos_cursor_set(luna->shell, NULL, true);
	}
	return true;
}

/* Pictures */

struct capture_call {
	struct webos_luna *luna;
	LSMessage *message;
	char *path;
	char *format;
};

/* As Qt has it: a file in a folder that is there and can be written to. */
static bool
is_valid_path(const char *path)
{
	char *folder;
	bool ok;

	if (path[0] != '/')
		return false;
	folder = g_path_get_dirname(path);
	ok = g_file_test(folder, G_FILE_TEST_IS_DIR) && access(folder, W_OK) == 0;
	g_free(folder);
	return ok;
}

static void
handle_captured(struct webos_image *image, void *data)
{
	struct capture_call *call = data;
	LSHandle *handle = call->luna->handle;
	jvalue_ref object;
	char size[32];

	if (!handle) {
		/* Nobody is left to answer. */
	} else if (!image) {
		reply_error(handle, call->message, 103, "ERR_NO_SURFACE");
	} else if (webos_image_save(image, call->path, call->format) < 0) {
		reply_error(handle, call->message, 105, "ERR_UNABLE_TO_SAVE");
	} else {
		snprintf(size, sizeof size, "%dx%d", image->width,
			 image->height);
		object = jobject_create();
		json_put(object, "output", json_string(call->path));
		json_put(object, "resolution", json_string(size));
		json_put(object, "format", json_string(call->format));
		json_put(object, "returnValue", jboolean_create(true));
		reply(handle, call->message, object);
	}
	webos_glib_loop_kick(call->luna->loop);
	LSMessageUnref(call->message);
	g_free(call->path);
	g_free(call->format);
	free(call);
}

/* The newest window of an app, on one display or (-1) on any. */
static struct webos_window *
find_window(struct webos_shell *shell, const char *app_id, int display_id)
{
	struct webos_window *window;

	wl_list_for_each(window, &shell->windows, link)
		if (!strcmp(window->app_id, app_id) &&
		    (display_id < 0 || window->display_affinity == display_id))
			return window;
	return NULL;
}

static bool
is_set(jvalue_ref object, const char *key, jvalue_ref *value)
{
	return jis_object(object) &&
	       jobject_get_exists(object, j_cstr_to_buffer(key), value) &&
	       !jis_null(*value);
}

static bool
is_empty_string(jvalue_ref value)
{
	return jis_string(value) && jstring_size(value) == 0;
}

/* A copy of a string, NULL for any other type. */
static char *
get_string(jvalue_ref value)
{
	raw_buffer text;

	if (!jis_string(value))
		return NULL;
	text = jstring_get_fast(value);
	return g_strndup(text.m_str, text.m_len);
}

static bool
capture_compositor_output(LSHandle *handle, LSMessage *message, void *data)
{
	struct webos_luna *luna = data;
	struct webos_shell *shell = luna->shell;
	jvalue_ref params = parse(handle, message), value;
	struct webos_display *display = NULL, *other;
	struct webos_window *window = NULL;
	char *path = NULL, *format = NULL, *app_id = NULL;
	struct capture_call *call;
	const char *error;
	int display_id = -1, code;

	if (!params)
		return true;

	if (!is_set(params, "output", &value) || is_empty_string(value)) {
		code = 101;
		error = "ERR_MISSING_OUTPUT";
		goto out;
	}
	path = get_string(value);
	if (!path) {
		code = 102;
		error = "ERR_INVALID_PATH";
		goto out;
	}

	if (is_set(params, "displayId", &value) &&
	    (get_display_number(params, "displayId", &display_id) < 0 ||
	     display_id < 0))
		display_id = INT_MAX; /* there is none */
	wl_list_for_each(other, &shell->displays, link)
		if (other->id == (display_id < 0 ? 0 : display_id))
			display = other;
	if (!display) {
		code = 106;
		error = "ERR_INVALID_DISPLAY";
		goto out;
	}

	if (is_set(params, "appId", &value) && !is_empty_string(value)) {
		app_id = get_string(value);
		window = app_id ? find_window(shell, app_id, display_id) : NULL;
		if (!window) {
			code = 103;
			error = "ERR_NO_SURFACE";
			goto out;
		}
	}

	if (!is_set(params, "format", &value) || is_empty_string(value))
		format = g_strdup("BMP");
	else
		format = get_string(value);
	if (!format || (strcmp(format, "BMP") && strcmp(format, "JPG") &&
			strcmp(format, "PNG"))) {
		code = 104;
		error = "ERR_INVALID_FORMAT";
		goto out;
	}

	if (!is_valid_path(path)) {
		code = 102;
		error = "ERR_INVALID_PATH";
		goto out;
	}
	if (webos_capture_is_protected(shell, display, window)) {
		code = 107;
		error = "ERR_HAS_SECURED_CONTENT";
		goto out;
	}

	call = zalloc(sizeof *call);
	if (!call) {
		code = 105;
		error = "ERR_UNABLE_TO_SAVE";
		goto out;
	}
	call->luna = luna;
	call->message = message;
	LSMessageRef(message);
	call->path = path;
	call->format = format;
	if (window)
		webos_capture_window(window, handle_captured, call);
	else
		webos_capture_display(display, handle_captured, call);
	g_free(app_id);
	j_release(&params);
	return true;

out:
	reply_error(handle, message, code, error);
	g_free(path);
	g_free(format);
	g_free(app_id);
	j_release(&params);
	return true;
}

/* Calls */

static bool
handle_launched(LSHandle *handle, LSMessage *message, void *data)
{
	jvalue_ref answer = jdom_create(
		j_cstr_to_buffer(LSMessageGetPayload(message)), jschema_all(),
		NULL);
	jvalue_ref value;
	bool ok = false;

	if (jis_object(answer) &&
	    jobject_get_exists(answer, j_cstr_to_buffer("returnValue"), &value))
		jboolean_get(value, &ok);
	if (!ok)
		weston_log("webos-shell: launch failed: %s\n",
			   LSMessageGetPayload(message));
	j_release(&answer);
	return true;
}

void
webos_system_launch(struct webos_shell *shell, const char *app_id,
		    int display_id)
{
	struct webos_luna *luna = shell->luna;
	jvalue_ref object, params;
	LSError error;

	weston_log("webos-shell: launch %s on display %d\n", app_id,
		   display_id);
	if (!luna || !luna->handle)
		return;

	params = jobject_create();
	json_put(params, "displayAffinity", jnumber_create_i32(display_id));
	object = jobject_create();
	json_put(object, "id", json_string(app_id));
	json_put(object, "params", params);
	LSErrorInit(&error);
	if (!LSCallOneReply(luna->handle,
			    "luna://com.webos.applicationManager/launch",
			    jvalue_stringify(object), handle_launched, luna,
			    NULL, &error))
		log_error("launch", &error);
	j_release(&object);
	webos_glib_loop_kick(luna->loop);
}

/* Start and stop */

static LSMethod methods[] = {
	{ FOREGROUND, get_foreground_app_info, LUNA_METHOD_FLAGS_NONE },
	{ "captureCompositorOutput", capture_compositor_output,
	  LUNA_METHOD_FLAGS_NONE },
	{ "setAppMirroring", set_app_mirroring, LUNA_METHOD_FLAGS_NONE },
	{ MIRRORING, get_app_mirroring, LUNA_METHOD_FLAGS_NONE },
	{ CURSOR, set_cursor, LUNA_METHOD_FLAGS_NONE },
	{ NULL, NULL, LUNA_METHOD_FLAGS_NONE },
};

static int
connect_to_hub(void *data)
{
	struct webos_luna *luna = data;
	LSError error;

	LSErrorInit(&error);
	if (LSRegister(SERVICE_NAME, &luna->handle, &error) &&
	    LSRegisterCategory(luna->handle, "/", methods, NULL, NULL,
			       &error) &&
	    LSCategorySetData(luna->handle, "/", luna, &error) &&
	    LSSubscriptionSetCancelFunction(luna->handle, handle_cancel, luna,
					    &error) &&
	    LSGmainContextAttach(luna->handle,
				 webos_glib_loop_context(luna->loop),
				 &error)) {
		weston_log("webos-shell: Luna service %s is up\n",
			   SERVICE_NAME);
		webos_glib_loop_kick(luna->loop);
		return 0;
	}
	if (!luna->warned)
		log_error("cannot offer " SERVICE_NAME ", still trying",
			  &error);
	else
		LSErrorFree(&error);
	luna->warned = true;
	if (luna->handle) {
		LSErrorInit(&error);
		if (!LSUnregister(luna->handle, &error))
			LSErrorFree(&error);
		luna->handle = NULL;
	}
	wl_event_source_timer_update(luna->retry, RETRY_MS);
	return 0;
}

int
webos_luna_init(struct webos_shell *shell)
{
	struct wl_event_loop *loop =
		wl_display_get_event_loop(shell->compositor->wl_display);
	struct webos_luna *luna = zalloc(sizeof *luna);

	if (!luna)
		return -1;
	luna->shell = shell;
	luna->foreground = g_strdup("");
	luna->loop = webos_glib_loop_create(loop);
	luna->retry = wl_event_loop_add_timer(loop, connect_to_hub, luna);
	if (!luna->loop || !luna->retry)
		return -1;
	shell->luna = luna;
	connect_to_hub(luna);
	return 0;
}

void
webos_luna_fini(struct webos_shell *shell)
{
	struct webos_luna *luna = shell->luna;
	LSError error;

	shell->luna = NULL;
	if (luna->foreground_check)
		wl_event_source_remove(luna->foreground_check);
	wl_event_source_remove(luna->retry);
	drop_cursor_call(luna);
	LSErrorInit(&error);
	if (luna->handle && !LSUnregister(luna->handle, &error))
		log_error("unregister", &error);
	webos_glib_loop_destroy(luna->loop);
	g_free(luna->foreground);
	free(luna);
}
