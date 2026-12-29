// SPDX-License-Identifier: GPL-2.0-only
/* view-impl-common.c: common code for shell view->impl functions */
#include "view-impl-common.h"
#include "action-ipc.h"
#include "animation.h"
#include "coupled-resize.h"
#include "foreign-toplevel/foreign.h"
#include "input/cursor.h"
#include "labwc.h"
#include "lock-snap.h"
#include "view.h"
#include "waydroid.h"
#include "window-rules.h"

void
view_impl_map(struct view *view)
{
	action_ipc_state_changed();
	view_update_visibility(view);

	/* Leave minimized, if minimized before map */
	if (!view->minimized) {
		desktop_focus_view(view, /* raise */ true);
	}
	waydroid_view_focused(view);

	if (!view->been_mapped) {
		cursor_clear_launch_busy();
		window_rules_apply(view, LAB_WINDOW_RULE_EVENT_ON_FIRST_MAP);
		lock_snap_on_first_map(view);
		view->zoom_animation =
			zoom_animation_start(view, 0.3, animation_curve_overshoot_in);
	}

	/*
	 * Create foreign-toplevel handle, respecting skipTaskbar rules.
	 * Also exclude unfocusable views (popups, floating toolbars,
	 * etc.) and transient child/modal dialog views (unless explicitly
	 * overridden with skipTaskbar="no") so modal popovers do not appear
	 * as separate apps in taskbars/docks.
	 */
	enum property skip_taskbar =
		window_rules_get_property(view, "skipTaskbar");
	struct view *parent = view->impl->get_parent(view);
	bool is_child_or_modal = view_is_modal_dialog(view) || parent != NULL;
	if (!view->foreign_toplevel && view_is_focusable(view)
			&& skip_taskbar != LAB_PROP_TRUE
			&& (!is_child_or_modal || skip_taskbar == LAB_PROP_FALSE)) {
		view->foreign_toplevel = foreign_toplevel_create(view);

		if (parent && parent->foreign_toplevel) {
			foreign_toplevel_set_parent(view->foreign_toplevel,
				parent->foreign_toplevel);
		}
	}

	wlr_log(WLR_DEBUG, "[map] identifier=%s, title=%s",
		view->app_id, view->title);
}

void
view_impl_unmap(struct view *view)
{
	action_ipc_state_changed();
	view_update_visibility(view);

	/*
	 * When exiting an xwayland application with multiple views
	 * mapped, a race condition can occur: after the topmost view
	 * is unmapped, the next view under it is offered focus, but is
	 * also unmapped before accepting focus (so server.active_view
	 * remains NULL). To avoid being left with no active view at
	 * all, check for that case also.
	 */
	if (view == server.active_view || !server.active_view) {
		desktop_focus_topmost_view();
	}

	/*
	 * Destroy the foreign toplevel handle so the unmapped view
	 * doesn't show up in panels and the like.
	 */
	if (view->foreign_toplevel) {
		foreign_toplevel_destroy(view->foreign_toplevel);
		view->foreign_toplevel = NULL;
	}
}

static bool
resizing_edge(struct view *view, enum lab_edge edge)
{
	if (server.input_mode != LAB_INPUT_STATE_RESIZE) {
		return false;
	}
	if (server.grabbed_view == view && (server.resize_edges & edge)) {
		return true;
	}
	return coupled_resize_view_edge(view, edge);
}

void
view_impl_apply_geometry(struct view *view, int w, int h)
{
	struct wlr_box *current = &view->current;
	struct wlr_box *pending = &view->pending;

	/*
	 * Anchor right edge if resizing via left edge.
	 *
	 * Note that answering the question "are we resizing?" is a bit
	 * tricky. The most obvious method is to look at the server
	 * flags; but that method will not account for any late commits
	 * that occur after the mouse button is released, as the client
	 * catches up with pending configure requests. So as a fallback,
	 * we resort to a geometry-based heuristic -- also not 100%
	 * reliable on its own. The combination of the two methods
	 * should catch 99% of resize cases that we care about.
	 */
	bool resizing_left_edge = resizing_edge(view, LAB_EDGE_LEFT);
	if (resizing_left_edge || (current->x != pending->x
			&& current->x + current->width ==
			pending->x + pending->width)) {
		current->x = pending->x + pending->width - w;
	} else {
		current->x = pending->x;
	}

	/* Anchor bottom edge if resizing via top edge */
	bool resizing_top_edge = resizing_edge(view, LAB_EDGE_TOP);
	if (resizing_top_edge || (current->y != pending->y
			&& current->y + current->height ==
			pending->y + pending->height)) {
		current->y = pending->y + pending->height - h;
	} else {
		current->y = pending->y;
	}

	current->width = w;
	current->height = h;
}
