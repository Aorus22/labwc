/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_SHORTCUTS_INHIBIT_H
#define LABWC_SHORTCUTS_INHIBIT_H

#include <stdbool.h>

struct wlr_surface;

/*
 * Support for zwp_keyboard_shortcuts_inhibit_v1 and (with Xwayland)
 * zwp_xwayland_keyboard_grab_v1. Both let a client ask the compositor to
 * stop processing its own keybinds while that client's surface has keyboard
 * focus (remote desktops, virtual machines, X11 apps doing XGrabKeyboard).
 */
void shortcuts_inhibit_init(void);

/* True if compositor keybinds should be skipped for the focused surface */
bool shortcuts_inhibit_is_active(void);

/*
 * Toggle the inhibitor/grab held by @surface (used by ToggleKeybinds as the
 * escape hatch). Returns false if the surface has none.
 */
bool shortcuts_inhibit_toggle(struct wlr_surface *surface);

#endif /* LABWC_SHORTCUTS_INHIBIT_H */
