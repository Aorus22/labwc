/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_ACTION_IPC_H
#define LABWC_ACTION_IPC_H

/*
 * Socket for external programs such as desktop shells, at
 * $XDG_RUNTIME_DIR/labwc-action.sock. See labwc-ipc(7).
 */
void action_ipc_init(void);
void action_ipc_finish(void);

/*
 * Something that "?state" reports has changed. Cheap to call too often:
 * subscribers are told once per burst, and only if the state really differs.
 */
void action_ipc_state_changed(void);

/* Same for a window title, which some clients change many times per second */
void action_ipc_title_changed(void);

#endif /* LABWC_ACTION_IPC_H */
