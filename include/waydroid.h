/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_WAYDROID_H
#define LABWC_WAYDROID_H

#include <stdbool.h>

/*
 * Waydroid windows are ordinary xdg toplevels that need some care: Android only
 * goes back with a key, its surface has padding outside the window geometry, and
 * resizing it live is slow because every step resizes the Android display.
 */
struct view;

/* A Waydroid window: the full Android screen or a single app */
bool waydroid_is_view(const struct view *view);

/* A single app window (multi-window mode), which gets a Back titlebar button */
bool waydroid_is_app(const struct view *view);

/* Tells the Waydroid tray helper which of the two modes is in use */
void waydroid_view_focused(const struct view *view);

/* The WaydroidBack action: presses Android's Back key */
void waydroid_go_back(struct view *view);

#endif /* LABWC_WAYDROID_H */
