// SPDX-License-Identifier: GPL-2.0-only

#ifndef LABWC_ACTION_IPC_H
#define LABWC_ACTION_IPC_H

/* Unix-socket bridge so external programs (e.g. the DMS shell) can run
 * labwc window actions such as ToggleAlwaysOnTop. The socket lives at
 * $XDG_RUNTIME_DIR/labwc-action.sock and accepts one line per connection:
 *   <ActionName> [key=value ...]
 * Actions are applied to the currently focused view.
 *
 * Read-only queries `?cursor` and `?actions` support the existing DMS window
 * menu and action helper.
 */
void action_ipc_init(void);

#endif
