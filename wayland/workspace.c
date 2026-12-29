/*
 * ext-workspace-v1: the desktops, for a bar.  What _NET_NUMBER_OF_DESKTOPS
 * and _NET_CURRENT_DESKTOP are to wm2tj-bar under X11.  wlroots 0.19 has no
 * helper for it, so this talks to the clients directly.
 *
 * There is one group, holding every output and every desktop.  A handle
 * stands for a place in the row, not for a set of windows: with
 * dynamic_desktops the ones at the end come and go.
 */
#include <stdio.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_output.h>

#include "ext-workspace-v1-protocol.h"
#include "wm2tj-wl.h"

struct ws_client {
	struct wl_list link;
	struct server *server;
	struct wl_resource *manager;
	struct wl_resource *group;                      /* NULL: let go */
	struct wl_resource *workspaces[DESKTOPS_MAX];   /* NULL: let go */
	int count;                                      /* told about this many */
	int pending;                                    /* to activate, or -1 */
};

static struct wl_list ws_clients;

/* ---- one desktop ------------------------------------------------------- */

static void destroy_resource(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static int workspace_index(struct ws_client *c, struct wl_resource *resource) {
	for (int i = 0; c && i < DESKTOPS_MAX; ++i) {
		if (c->workspaces[i] == resource) {
			return i;
		}
	}
	return -1;
}

static void workspace_activate(struct wl_client *client,
		struct wl_resource *resource) {
	struct ws_client *c = wl_resource_get_user_data(resource);
	int i = workspace_index(c, resource);
	if (i >= 0) {
		c->pending = i;         /* carried out at the commit */
	}
}

static void workspace_nothing(struct wl_client *client,
		struct wl_resource *resource) {
	/* not among the capabilities we announce */
}

static void workspace_assign(struct wl_client *client,
		struct wl_resource *resource, struct wl_resource *group) {
}

static const struct ext_workspace_handle_v1_interface workspace_impl = {
	.destroy = destroy_resource,
	.activate = workspace_activate,
	.deactivate = workspace_nothing,
	.assign = workspace_assign,
	.remove = workspace_nothing,
};

static void workspace_resource_destroy(struct wl_resource *resource) {
	struct ws_client *c = wl_resource_get_user_data(resource);
	int i = workspace_index(c, resource);
	if (i >= 0) {
		c->workspaces[i] = NULL;
	}
}

/* ---- the group --------------------------------------------------------- */

static void group_create_workspace(struct wl_client *client,
		struct wl_resource *resource, const char *name) {
}

static const struct ext_workspace_group_handle_v1_interface group_impl = {
	.create_workspace = group_create_workspace,
	.destroy = destroy_resource,
};

static void group_resource_destroy(struct wl_resource *resource) {
	struct ws_client *c = wl_resource_get_user_data(resource);
	if (c) {
		c->group = NULL;
	}
}

/* ---- the manager ------------------------------------------------------- */

static void send_state(struct ws_client *c, int i) {
	ext_workspace_handle_v1_send_state(c->workspaces[i],
		i == c->server->current_desktop ? EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE : 0);
}

static void add_workspace(struct ws_client *c, int i) {
	struct wl_resource *resource = wl_resource_create(
		wl_resource_get_client(c->manager), &ext_workspace_handle_v1_interface,
		wl_resource_get_version(c->manager), 0);
	if (!resource) {
		wl_resource_post_no_memory(c->manager);
		return;
	}
	c->workspaces[i] = resource;
	wl_resource_set_implementation(resource, &workspace_impl, c,
		workspace_resource_destroy);
	ext_workspace_manager_v1_send_workspace(c->manager, resource);

	char name[16];
	snprintf(name, sizeof(name), "%d", i + 1);
	ext_workspace_handle_v1_send_id(resource, name);
	ext_workspace_handle_v1_send_name(resource, name);
	struct wl_array coords;
	wl_array_init(&coords);
	uint32_t *x = wl_array_add(&coords, sizeof(*x));
	if (x) {
		*x = i;
		ext_workspace_handle_v1_send_coordinates(resource, &coords);
	}
	wl_array_release(&coords);
	ext_workspace_handle_v1_send_capabilities(resource,
		EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE);
	send_state(c, i);
	if (c->group) {
		ext_workspace_group_handle_v1_send_workspace_enter(c->group, resource);
	}
}

static void remove_workspace(struct ws_client *c, int i) {
	struct wl_resource *resource = c->workspaces[i];
	if (!resource) {
		return;
	}
	if (c->group) {
		ext_workspace_group_handle_v1_send_workspace_leave(c->group, resource);
	}
	ext_workspace_handle_v1_send_removed(resource);
	wl_resource_set_user_data(resource, NULL);      /* does nothing from here on */
	c->workspaces[i] = NULL;
}

static void update_client(struct ws_client *c) {
	int n = c->server->desktop_count;
	for (int i = 0; i < c->count && i < n; ++i) {
		if (c->workspaces[i]) {
			send_state(c, i);
		}
	}
	for (int i = c->count; i < n; ++i) {
		add_workspace(c, i);
	}
	for (int i = c->count - 1; i >= n; --i) {
		remove_workspace(c, i);
	}
	c->count = n;
	ext_workspace_manager_v1_send_done(c->manager);
}

static void manager_commit(struct wl_client *client, struct wl_resource *resource) {
	struct ws_client *c = wl_resource_get_user_data(resource);
	if (c && c->pending >= 0) {
		int to = c->pending;
		c->pending = -1;
		desktop_switch(c->server, to);
	}
}

static void drop_client(struct ws_client *c) {
	if (c->group) {
		wl_resource_set_user_data(c->group, NULL);
	}
	for (int i = 0; i < DESKTOPS_MAX; ++i) {
		if (c->workspaces[i]) {
			wl_resource_set_user_data(c->workspaces[i], NULL);
		}
	}
	wl_list_remove(&c->link);
	free(c);
}

static void manager_resource_destroy(struct wl_resource *resource) {
	struct ws_client *c = wl_resource_get_user_data(resource);
	if (c) {
		drop_client(c);
	}
}

static void manager_stop(struct wl_client *client, struct wl_resource *resource) {
	ext_workspace_manager_v1_send_finished(resource);
	wl_resource_destroy(resource);
}

static const struct ext_workspace_manager_v1_interface manager_impl = {
	.commit = manager_commit,
	.stop = manager_stop,
};

static void manager_bind(struct wl_client *client, void *data, uint32_t version,
		uint32_t id) {
	struct server *server = data;
	struct wl_resource *resource = wl_resource_create(client,
		&ext_workspace_manager_v1_interface, version, id);
	struct ws_client *c = calloc(1, sizeof(*c));
	if (!resource || !c) {
		free(c);
		wl_client_post_no_memory(client);
		return;
	}
	c->server = server;
	c->manager = resource;
	c->pending = -1;
	wl_resource_set_implementation(resource, &manager_impl, c,
		manager_resource_destroy);
	wl_list_insert(&ws_clients, &c->link);

	c->group = wl_resource_create(client, &ext_workspace_group_handle_v1_interface,
		version, 0);
	if (!c->group) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(c->group, &group_impl, c, group_resource_destroy);
	ext_workspace_manager_v1_send_workspace_group(resource, c->group);
	ext_workspace_group_handle_v1_send_capabilities(c->group, 0);
	struct output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct wl_resource *r;
		wl_resource_for_each(r, &output->wlr_output->resources) {
			if (wl_resource_get_client(r) == client) {
				ext_workspace_group_handle_v1_send_output_enter(c->group, r);
			}
		}
	}
	update_client(c);
}

void workspaces_update(struct server *server) {
	struct ws_client *c;
	wl_list_for_each(c, &ws_clients, link) {
		update_client(c);
	}
}

/* a client got hold of an output after it had asked for the desktops */
void workspaces_output_bound(struct server *server, struct wlr_output *output,
		struct wl_resource *resource) {
	struct ws_client *c;
	wl_list_for_each(c, &ws_clients, link) {
		if (c->group && wl_resource_get_client(resource) ==
				wl_resource_get_client(c->manager)) {
			ext_workspace_group_handle_v1_send_output_enter(c->group, resource);
			ext_workspace_manager_v1_send_done(c->manager);
		}
	}
}

void workspaces_init(struct server *server) {
	wl_list_init(&ws_clients);
	wl_global_create(server->wl_display, &ext_workspace_manager_v1_interface, 1,
		server, manager_bind);
}
