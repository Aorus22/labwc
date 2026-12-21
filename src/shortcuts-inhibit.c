// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "shortcuts-inhibit.h"
#include "config.h"
#include <assert.h>
#include <wlr/types/wlr_keyboard_shortcuts_inhibit_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>
#include "labwc.h"
#if HAVE_XWAYLAND
#include "xwayland-keyboard-grab.h"
#endif

static struct {
	struct wlr_keyboard_shortcuts_inhibit_manager_v1 *manager;
	struct wl_listener new_inhibitor;
	struct wl_listener manager_destroy;
} state;

static void
handle_new_inhibitor(struct wl_listener *listener, void *data)
{
	struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor = data;
	/*
	 * Always confirm the inhibitor to the client. It is only honoured
	 * while the surface has keyboard focus (see shortcuts_inhibit_is_active()),
	 * and the user can switch it off again with ToggleKeybinds.
	 */
	wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
}

static void
handle_manager_destroy(struct wl_listener *listener, void *data)
{
	wl_list_remove(&state.new_inhibitor.link);
	wl_list_remove(&state.manager_destroy.link);
	state.manager = NULL;
}

void
shortcuts_inhibit_init(void)
{
	state.manager = wlr_keyboard_shortcuts_inhibit_v1_create(server.wl_display);
	if (!state.manager) {
		wlr_log(WLR_ERROR, "unable to create keyboard shortcuts inhibit manager");
		return;
	}
	state.new_inhibitor.notify = handle_new_inhibitor;
	wl_signal_add(&state.manager->events.new_inhibitor, &state.new_inhibitor);
	state.manager_destroy.notify = handle_manager_destroy;
	wl_signal_add(&state.manager->events.destroy, &state.manager_destroy);

#if HAVE_XWAYLAND
	xwayland_keyboard_grab_init();
#endif
}

static struct wlr_surface *
focused_surface(void)
{
	return server.seat.wlr_seat->keyboard_state.focused_surface;
}

bool
shortcuts_inhibit_is_active(void)
{
	struct wlr_surface *surface = focused_surface();
	if (!surface) {
		return false;
	}

	if (state.manager) {
		struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
		wl_list_for_each(inhibitor, &state.manager->inhibitors, link) {
			if (inhibitor->surface == surface && inhibitor->active) {
				return true;
			}
		}
	}
#if HAVE_XWAYLAND
	if (xwayland_keyboard_grab_is_active(surface)) {
		return true;
	}
#endif
	return false;
}

bool
shortcuts_inhibit_toggle(struct wlr_surface *surface)
{
	if (!surface) {
		return false;
	}

	bool found = false;
	if (state.manager) {
		struct wlr_keyboard_shortcuts_inhibitor_v1 *inhibitor;
		wl_list_for_each(inhibitor, &state.manager->inhibitors, link) {
			if (inhibitor->surface != surface) {
				continue;
			}
			found = true;
			if (inhibitor->active) {
				wlr_keyboard_shortcuts_inhibitor_v1_deactivate(inhibitor);
			} else {
				wlr_keyboard_shortcuts_inhibitor_v1_activate(inhibitor);
			}
		}
	}
#if HAVE_XWAYLAND
	if (xwayland_keyboard_grab_toggle(surface)) {
		found = true;
	}
#endif
	return found;
}
