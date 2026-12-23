/* SPDX-License-Identifier: Apache-2.0 */
/*
 * wl_webos_surface_group_compositor: surfaces of several apps that belong
 * together.
 *
 * The auto UX never shows the members of a group, only its root, which is an
 * app window like any other. So this keeps the books, answers as
 * luna-surfacemanager does and keeps members off the screen.
 */
#include <stdlib.h>
#include <string.h>

#include <wayland-server.h>
#include <wayland-webos-surface-group-server-protocol.h>

#include <libweston/zalloc.h>

#include "shell.h"

struct webos_group {
	struct wl_list link; /* webos_shell::groups */
	/* NULL for a group that was asked for but does not exist. */
	char *name;
	struct weston_surface *root;
	struct wl_listener root_destroy;
	struct wl_resource *owner;
	struct wl_list resources; /* of all other clients */
	struct wl_list layers;    /* webos_group_layer::link */
	struct wl_list members;   /* webos_group_member::link */
	bool allow_anonymous;
};

struct webos_group_layer {
	struct wl_list link; /* webos_group::layers */
	struct wl_resource *resource;
	char *name;
	int32_t z;
	struct webos_group_member *member;
};

struct webos_group_member {
	struct webos_group *group;
	struct wl_list link; /* webos_group::members */
	struct weston_surface *surface;
	struct wl_listener surface_destroy;
	/* NULL if anonymous or if the layer is gone. */
	struct webos_group_layer *layer;
};

static void
handle_member_destroy(struct wl_listener *listener, void *data);

static struct webos_group_member *
member_from_surface(struct weston_surface *surface)
{
	struct wl_listener *listener =
		wl_signal_get(&surface->destroy_signal, handle_member_destroy);
	struct webos_group_member *member;

	return listener ? wl_container_of(listener, member, surface_destroy) :
			  NULL;
}

bool
webos_group_has_member(struct weston_surface *surface)
{
	return member_from_surface(surface) != NULL;
}

static void
handle_root_destroy(struct wl_listener *listener, void *data);

bool
webos_group_has_root(struct weston_surface *surface)
{
	return wl_signal_get(&surface->destroy_signal, handle_root_destroy) !=
	       NULL;
}

static void
member_destroy(struct webos_group_member *member)
{
	struct webos_group_layer *layer = member->layer;

	if (layer) {
		layer->member = NULL;
		wl_webos_surface_group_layer_send_surface_detached(
			layer->resource);
	}
	wl_list_remove(&member->surface_destroy.link);
	wl_list_remove(&member->link);
	free(member);
}

static void
handle_member_destroy(struct wl_listener *listener, void *data)
{
	struct webos_group_member *member =
		wl_container_of(listener, member, surface_destroy);

	member_destroy(member);
}

/* Out of the group, a surface is a window like any other. */
static void
member_detach(struct webos_group_member *member)
{
	struct weston_surface *surface = member->surface;

	member_destroy(member);
	webos_window_update(surface);
}

static bool
member_create(struct webos_group *group, struct weston_surface *surface,
	      struct webos_group_layer *layer)
{
	struct webos_group_member *member = zalloc(sizeof *member);

	if (!member)
		return false;
	member->group = group;
	member->surface = surface;
	member->surface_destroy.notify = handle_member_destroy;
	wl_signal_add(&surface->destroy_signal, &member->surface_destroy);
	wl_list_insert(&group->members, &member->link);
	if (layer) {
		member->layer = layer;
		layer->member = member;
		wl_webos_surface_group_layer_send_surface_attached(
			layer->resource);
	}
	webos_window_update(surface);
	return true;
}

/* Layers */

static struct webos_group_layer *
layer_by_name(struct webos_group *group, const char *name)
{
	struct webos_group_layer *layer;

	wl_list_for_each(layer, &group->layers, link)
		if (!strcmp(layer->name, name))
			return layer;
	return NULL;
}

static void
layer_destroyed(struct wl_resource *resource)
{
	struct webos_group_layer *layer = wl_resource_get_user_data(resource);

	/* The member stays in the group, only without a layer. */
	if (layer->member)
		layer->member->layer = NULL;
	wl_list_remove(&layer->link);
	free(layer->name);
	free(layer);
}

static void
handle_set_z_index(struct wl_client *client, struct wl_resource *resource,
		   int32_t z_index)
{
	struct webos_group_layer *layer = wl_resource_get_user_data(resource);

	layer->z = z_index;
}

static void
handle_set_key_index(struct wl_client *client, struct wl_resource *resource,
		     int32_t key_index)
{
}

static void
handle_destroy_resource(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static const struct wl_webos_surface_group_layer_interface layer_impl = {
	.set_z_index = handle_set_z_index,
	.set_key_index = handle_set_key_index,
	.destroy = handle_destroy_resource,
};

/* Groups */

static void
group_destroy(struct webos_group *group)
{
	struct webos_group_member *member, *next_member;
	struct webos_group_layer *layer, *next_layer;

	wl_list_for_each_safe(member, next_member, &group->members, link)
		member_detach(member);
	/* Their resources live on until the client drops them. */
	wl_list_for_each_safe(layer, next_layer, &group->layers, link) {
		wl_list_remove(&layer->link);
		wl_list_init(&layer->link);
	}
	wl_list_remove(&group->root_destroy.link);
	wl_list_remove(&group->link);
	free(group->name);
	free(group);
}

static void
group_resource_destroyed(struct wl_resource *resource)
{
	struct webos_group *group = wl_resource_get_user_data(resource);
	struct wl_resource *other;

	wl_list_remove(wl_resource_get_link(resource));
	if (resource == group->owner) {
		group->owner = NULL;
		group->root = NULL;
		wl_list_remove(&group->root_destroy.link);
		wl_list_init(&group->root_destroy.link);
		/* The name is free again. */
		wl_list_remove(&group->link);
		wl_list_init(&group->link);
		wl_resource_for_each(other, &group->resources)
			wl_webos_surface_group_send_owner_destroyed(other);
	}
	if (!group->owner && wl_list_empty(&group->resources))
		group_destroy(group);
}

static void
handle_root_destroy(struct wl_listener *listener, void *data)
{
	struct webos_group *group =
		wl_container_of(listener, group, root_destroy);

	group->root = NULL;
	wl_list_remove(&group->root_destroy.link);
	wl_list_init(&group->root_destroy.link);
}

static void
handle_create_layer(struct wl_client *client, struct wl_resource *resource,
		    uint32_t id, const char *name, int32_t z_index)
{
	struct webos_group *group = wl_resource_get_user_data(resource);
	struct webos_group_layer *layer;

	wl_list_for_each(layer, &group->layers, link) {
		if (!strcmp(layer->name, name)) {
			wl_resource_post_error(resource,
					       WL_DISPLAY_ERROR_INVALID_OBJECT,
					       "Layer name already exists");
			return;
		}
		if (layer->z == z_index) {
			wl_resource_post_error(resource,
					       WL_DISPLAY_ERROR_INVALID_OBJECT,
					       "Layer z index already exists");
			return;
		}
	}

	layer = zalloc(sizeof *layer);
	if (!layer) {
		wl_client_post_no_memory(client);
		return;
	}
	layer->name = strdup(name);
	layer->z = z_index;
	layer->resource = wl_resource_create(
		client, &wl_webos_surface_group_layer_interface, 1, id);
	if (!layer->name || !layer->resource) {
		if (layer->resource)
			wl_resource_destroy(layer->resource);
		free(layer->name);
		free(layer);
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(layer->resource, &layer_impl, layer,
				       layer_destroyed);
	wl_list_insert(group->layers.prev, &layer->link);
}

/* Moves a surface that is in a group already, as the last call wins. */
static void
group_attach(struct webos_group *group, struct wl_client *client,
	     struct weston_surface *surface, struct webos_group_layer *layer)
{
	struct webos_group_member *member = member_from_surface(surface);

	if (member)
		member_destroy(member);
	if (!member_create(group, surface, layer))
		wl_client_post_no_memory(client);
}

static void
handle_attach(struct wl_client *client, struct wl_resource *resource,
	      struct wl_resource *surface_resource, const char *layer_name)
{
	struct webos_group *group = wl_resource_get_user_data(resource);
	struct weston_surface *surface =
		wl_resource_get_user_data(surface_resource);
	struct webos_group_layer *layer = layer_by_name(group, layer_name);
	struct webos_window *window;

	if (!layer) {
		/* No error, as that would end the client. */
		weston_log("webos-shell: group %s has no layer %s\n",
			   group->name ? group->name : "(none)", layer_name);
		window = webos_window_from_surface(surface);
		if (window)
			webos_window_close(window);
		return;
	}
	if (layer->member) {
		wl_resource_post_error(resource,
				       WL_DISPLAY_ERROR_INVALID_OBJECT,
				       "Layer already attached");
		return;
	}
	group_attach(group, client, surface, layer);
}

static void
handle_attach_anonymous(struct wl_client *client, struct wl_resource *resource,
			struct wl_resource *surface_resource, uint32_t z_hint)
{
	struct webos_group *group = wl_resource_get_user_data(resource);

	if (!group->allow_anonymous) {
		weston_log("webos-shell: group %s takes no unnamed layers\n",
			   group->name ? group->name : "(none)");
		return;
	}
	group_attach(group, client,
		     wl_resource_get_user_data(surface_resource), NULL);
}

static void
handle_allow_anonymous(struct wl_client *client, struct wl_resource *resource,
		       uint32_t allow)
{
	struct webos_group *group = wl_resource_get_user_data(resource);

	if (resource != group->owner) {
		wl_resource_post_error(
			resource, WL_DISPLAY_ERROR_INVALID_METHOD,
			"Trying to alter non-owned surface group");
		return;
	}
	group->allow_anonymous = allow;
}

static void
handle_detach(struct wl_client *client, struct wl_resource *resource,
	      struct wl_resource *surface_resource)
{
	struct webos_group *group = wl_resource_get_user_data(resource);
	struct webos_group_member *member = member_from_surface(
		wl_resource_get_user_data(surface_resource));

	if (resource != group->owner && member && member->group == group)
		member_detach(member);
}

/* Members are not on screen, so the root keeps the focus. */
static void
handle_focus_owner(struct wl_client *client, struct wl_resource *resource)
{
}

static void
handle_focus_layer(struct wl_client *client, struct wl_resource *resource,
		   const char *layer)
{
}

static void
handle_commit_key_index(struct wl_client *client, struct wl_resource *resource,
			uint32_t commit)
{
}

static const struct wl_webos_surface_group_interface group_impl = {
	.create_layer = handle_create_layer,
	.attach = handle_attach,
	.attach_anonymous = handle_attach_anonymous,
	.allow_anonymous_layers = handle_allow_anonymous,
	.detach = handle_detach,
	.destroy = handle_destroy_resource,
	.focus_owner = handle_focus_owner,
	.focus_layer = handle_focus_layer,
	.commit_key_index = handle_commit_key_index,
};

static struct webos_group *
group_by_name(struct webos_shell *shell, const char *name)
{
	struct webos_group *group;

	wl_list_for_each(group, &shell->groups, link)
		if (!strcmp(group->name, name))
			return group;
	return NULL;
}

static struct webos_group *
group_create(void)
{
	struct webos_group *group = zalloc(sizeof *group);

	if (!group)
		return NULL;
	wl_list_init(&group->link);
	wl_list_init(&group->resources);
	wl_list_init(&group->layers);
	wl_list_init(&group->members);
	wl_list_init(&group->root_destroy.link);
	return group;
}

static struct wl_resource *
group_add_resource(struct webos_group *group, struct wl_client *client,
		   uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &wl_webos_surface_group_interface, 1, id);

	if (!resource)
		return NULL;
	wl_resource_set_implementation(resource, &group_impl, group,
				       group_resource_destroyed);
	wl_list_init(wl_resource_get_link(resource));
	return resource;
}

static void
handle_create_surface_group(struct wl_client *client,
			    struct wl_resource *resource, uint32_t id,
			    struct wl_resource *parent, const char *name)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct weston_surface *surface = wl_resource_get_user_data(parent);
	struct webos_group *group;

	if (group_by_name(shell, name)) {
		wl_resource_post_error(resource,
				       WL_DISPLAY_ERROR_INVALID_OBJECT,
				       "Group already exists");
		return;
	}
	wl_list_for_each(group, &shell->groups, link)
		if (group->root == surface)
			break;
	if (&group->link != &shell->groups || member_from_surface(surface)) {
		wl_resource_post_error(resource,
				       WL_DISPLAY_ERROR_INVALID_OBJECT,
				       "could not create group");
		return;
	}

	group = group_create();
	if (!group) {
		wl_client_post_no_memory(client);
		return;
	}
	group->name = strdup(name);
	if (group->name)
		group->owner = group_add_resource(group, client, id);
	if (!group->owner) {
		group_destroy(group);
		wl_client_post_no_memory(client);
		return;
	}
	group->root = surface;
	group->root_destroy.notify = handle_root_destroy;
	wl_signal_add(&surface->destroy_signal, &group->root_destroy);
	wl_list_insert(&shell->groups, &group->link);
}

static void
handle_get_surface_group(struct wl_client *client, struct wl_resource *resource,
			 uint32_t id, const char *name)
{
	struct webos_shell *shell = wl_resource_get_user_data(resource);
	struct webos_group *group = group_by_name(shell, name);
	struct wl_resource *group_resource;
	bool found = group != NULL;

	if (!found) {
		/*
		 * Not an error: the client gets an empty group of its own,
		 * and its surface is told to close once it attaches it.
		 */
		weston_log("webos-shell: no surface group %s\n", name);
		group = group_create();
	}
	group_resource = group ? group_add_resource(group, client, id) : NULL;
	if (!group_resource) {
		if (group && !found)
			group_destroy(group);
		wl_client_post_no_memory(client);
		return;
	}
	if (found)
		wl_list_insert(&group->resources,
			       wl_resource_get_link(group_resource));
	else
		group->owner = group_resource;
}

static const struct wl_webos_surface_group_compositor_interface
	compositor_impl = {
		.create_surface_group = handle_create_surface_group,
		.get_surface_group = handle_get_surface_group,
	};

static void
bind_compositor(struct wl_client *client, void *data, uint32_t version,
		uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(
		client, &wl_webos_surface_group_compositor_interface, version,
		id);

	if (!resource)
		wl_client_post_no_memory(client);
	else
		wl_resource_set_implementation(resource, &compositor_impl, data,
					       NULL);
}

int
webos_group_init(struct webos_shell *shell)
{
	wl_list_init(&shell->groups);
	shell->surface_group = wl_global_create(
		shell->compositor->wl_display,
		&wl_webos_surface_group_compositor_interface, 1, shell,
		bind_compositor);
	return shell->surface_group ? 0 : -1;
}

/* Clients can outlive the shell, and then clean up what they still have. */
void
webos_group_fini(struct webos_shell *shell)
{
	struct webos_group *group, *next;

	wl_list_for_each_safe(group, next, &shell->groups, link) {
		wl_list_remove(&group->link);
		wl_list_init(&group->link);
	}
	wl_global_destroy(shell->surface_group);
}
