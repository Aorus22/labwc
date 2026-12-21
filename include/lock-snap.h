/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_LOCK_SNAP_H
#define LABWC_LOCK_SNAP_H

#include "common/edge.h"

struct view;
struct workspace;

void lock_snap_toggle(struct view *view, enum lab_edge edge);
enum lab_edge lock_snap_get_edge(struct view *view);
void lock_snap_on_first_map(struct view *view);
void lock_snap_on_unminimize(struct view *view);
bool lock_snap_intercept_maximize(struct view *view);
void lock_snap_on_untile(struct view *view);
void lock_snap_on_workspace_change(struct view *view,
	struct workspace *old_workspace);
void lock_snap_on_view_destroy(struct view *view);

#endif /* LABWC_LOCK_SNAP_H */
