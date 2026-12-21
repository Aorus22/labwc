/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_XWAYLAND_KEYBOARD_GRAB_H
#define LABWC_XWAYLAND_KEYBOARD_GRAB_H

#include <stdbool.h>

struct wlr_surface;

/*
 * Implementation of zwp_xwayland_keyboard_grab_manager_v1. Xwayland asks for
 * this when an X11 client calls XGrabKeyboard(). We honour it by treating the
 * grab like a shortcuts inhibitor for as long as the surface has focus.
 */
void xwayland_keyboard_grab_init(void);

/* True if @surface holds an enabled grab */
bool xwayland_keyboard_grab_is_active(struct wlr_surface *surface);

/* Enable/disable the grab held by @surface. Returns false if none. */
bool xwayland_keyboard_grab_toggle(struct wlr_surface *surface);

#endif /* LABWC_XWAYLAND_KEYBOARD_GRAB_H */
