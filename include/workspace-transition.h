/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_WORKSPACE_TRANSITION_H
#define LABWC_WORKSPACE_TRANSITION_H

#include <stdbool.h>

struct workspace;
struct view;

void workspace_transition_init(void);
void workspace_transition_fini(void);
void workspace_transition_preview(struct workspace *source,
	struct workspace *target, int direction, double source_offset_x);
void workspace_transition_settle(struct workspace *source,
	struct workspace *target, int direction, bool commit,
	double release_velocity);
void workspace_transition_switch(struct workspace *source,
	struct workspace *target, int direction);
void workspace_transition_finish(struct workspace *active);
bool workspace_transition_is_active(void);
bool workspace_transition_view_interactive(const struct view *view);
double workspace_transition_layout_width(void);
double workspace_transition_swipe_width(void);

#endif /* LABWC_WORKSPACE_TRANSITION_H */
