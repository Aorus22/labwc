// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "xwayland-keyboard-grab.h"
#include <assert.h>
#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/log.h>
#include "common/mem.h"
#include "labwc.h"
#include "xwayland-keyboard-grab-unstable-v1-protocol.h"

struct keyboard_grab {
	struct wl_resource *resource;
	struct wlr_surface *surface;
	bool disabled; /* switched off by the user via ToggleKeybinds */
	struct wl_list link; /* grabs */
	struct wl_listener surface_destroy;
};

static struct wl_list grabs;
static struct wl_global *global;
static struct wl_listener display_destroy;

static void
grab_destroy(struct keyboard_grab *grab)
{
	wl_list_remove(&grab->link);
	wl_list_remove(&grab->surface_destroy.link);
	free(grab);
}

static void
grab_resource_destroy(struct wl_resource *resource)
{
	struct keyboard_grab *grab = wl_resource_get_user_data(resource);
	if (grab) {
		grab_destroy(grab);
	}
}

static void
handle_request_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static const struct zwp_xwayland_keyboard_grab_v1_interface grab_impl = {
	.destroy = handle_request_destroy,
};

static void
handle_surface_destroy(struct wl_listener *listener, void *data)
{
	struct keyboard_grab *grab = wl_container_of(listener, grab, surface_destroy);
	/* The resource stays alive on the client side but becomes inert */
	wl_resource_set_user_data(grab->resource, NULL);
	grab_destroy(grab);
}

static void
handle_grab_keyboard(struct wl_client *client, struct wl_resource *manager,
		uint32_t id, struct wl_resource *surface_resource,
		struct wl_resource *seat_resource)
{
	struct wl_resource *resource = wl_resource_create(client,
		&zwp_xwayland_keyboard_grab_v1_interface,
		wl_resource_get_version(manager), id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	struct keyboard_grab *grab = znew(*grab);
	grab->resource = resource;
	grab->surface = wlr_surface_from_resource(surface_resource);
	grab->surface_destroy.notify = handle_surface_destroy;
	wl_signal_add(&grab->surface->events.destroy, &grab->surface_destroy);
	wl_list_insert(&grabs, &grab->link);

	wl_resource_set_implementation(resource, &grab_impl, grab,
		grab_resource_destroy);
}

static const struct zwp_xwayland_keyboard_grab_manager_v1_interface manager_impl = {
	.destroy = handle_request_destroy,
	.grab_keyboard = handle_grab_keyboard,
};

static void
manager_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(client,
		&zwp_xwayland_keyboard_grab_manager_v1_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, NULL, NULL);
}

static void
handle_display_destroy(struct wl_listener *listener, void *data)
{
	wl_list_remove(&display_destroy.link);
	wl_global_destroy(global);
	global = NULL;
}

void
xwayland_keyboard_grab_init(void)
{
	/*
	 * The protocol is application-specific and must only be visible to
	 * Xwayland. This is enforced in server_global_filter().
	 */
	wl_list_init(&grabs);
	global = wl_global_create(server.wl_display,
		&zwp_xwayland_keyboard_grab_manager_v1_interface, 1, NULL, manager_bind);
	if (!global) {
		wlr_log(WLR_ERROR, "unable to create xwayland keyboard grab manager");
		return;
	}
	display_destroy.notify = handle_display_destroy;
	wl_display_add_destroy_listener(server.wl_display, &display_destroy);
}

bool
xwayland_keyboard_grab_is_active(struct wlr_surface *surface)
{
	struct keyboard_grab *grab;
	wl_list_for_each(grab, &grabs, link) {
		if (grab->surface == surface && !grab->disabled) {
			return true;
		}
	}
	return false;
}

bool
xwayland_keyboard_grab_toggle(struct wlr_surface *surface)
{
	bool found = false;
	struct keyboard_grab *grab;
	wl_list_for_each(grab, &grabs, link) {
		if (grab->surface == surface) {
			grab->disabled = !grab->disabled;
			found = true;
		}
	}
	return found;
}
