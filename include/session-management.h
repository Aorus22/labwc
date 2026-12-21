/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_SESSION_MANAGEMENT_H
#define LABWC_SESSION_MANAGEMENT_H

struct view;

/*
 * xdg-session-management-v1: lets clients ask the compositor to remember and
 * restore the window state (geometry, maximized/fullscreen, workspace) of
 * their toplevels across application and compositor restarts.
 *
 * State is stored in $XDG_STATE_HOME/labwc/sessions.ini
 * (default: ~/.local/state/labwc/sessions.ini).
 */
void session_management_init(void);

/* Flush pending state to disk and release resources */
void session_management_finish(void);

/*
 * Called on the initial commit of an xdg toplevel, before the initial
 * configure is sent. Applies restored state if the client asked for it.
 */
void session_management_view_initial_commit(struct view *view);

/* Called when a view has moved/resized/changed state (cheap, debounced) */
void session_management_view_changed(struct view *view);

/* Called just before an xdg toplevel view is destroyed */
void session_management_view_destroyed(struct view *view);

#endif /* LABWC_SESSION_MANAGEMENT_H */
