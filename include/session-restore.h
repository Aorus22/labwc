/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_SESSION_RESTORE_H
#define LABWC_SESSION_RESTORE_H

struct view;

/*
 * KDE-like session restore: remember the open windows (app, geometry,
 * workspace, state) on exit and re-launch the apps on next start.
 * Configured by $XDG_CONFIG_HOME/labwc/session-restore.ini
 */
void session_restore_init(void);
/* Take the final snapshot; call right after the event loop ended */
void session_restore_finish(void);
/* Place a newly created xdg toplevel according to the saved state */
void session_restore_view_initial_commit(struct view *view);
/* Hide restored windows until the shell is ready; call after map */
void session_restore_view_mapped(struct view *view);

#endif
