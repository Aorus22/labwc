// SPDX-License-Identifier: GPL-2.0-only
#include "lock-snap.h"
#include <assert.h>
#include <string.h>
#include "common/border.h"
#include "common/macros.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "ssd.h"
#include "view.h"
#include "window-rules.h"
#include "workspaces.h"

static bool
is_shell_utility_view(struct view *view)
{
	if (!view->app_id) {
		return false;
	}
	return strcmp(view->app_id, "org.quickshell") == 0
		|| strcmp(view->app_id, "com.danklinux.dms") == 0
		|| strncmp(view->app_id, "dev.duxlabs.shell", 17) == 0;
}

static bool
view_is_auto_snap_eligible(struct view *view, bool require_mapped,
		bool check_untiled)
{
	if (!view || (require_mapped && !view->mapped)
			|| view->minimized || view->shaded) {
		return false;
	}
	if (view->fullscreen) {
		return false;
	}
	if (check_untiled && view_is_tiled(view)) {
		return false;
	}
	if (!view->workspace || view->visible_on_all_workspaces) {
		return false;
	}
	if (view->impl->get_parent && view->impl->get_parent(view) != NULL) {
		return false;
	}
	if (view_is_modal_dialog(view)) {
		return false;
	}
	if (view->impl->contains_window_type
			&& view->impl->contains_window_type(view, LAB_WINDOW_TYPE_DIALOG)) {
		return false;
	}
	if (window_rules_get_property(view, "fixedPosition") == LAB_PROP_TRUE
			|| window_rules_get_property(view, "skipTaskbar") == LAB_PROP_TRUE
			|| view_has_strut_partial(view)) {
		return false;
	}
	if (is_shell_utility_view(view)) {
		return false;
	}
	return true;
}

static struct view *
active_locked_view(struct workspace *ws, enum lab_edge *edge_out)
{
	if (!ws || !ws->locked_snap_view) {
		return NULL;
	}
	struct view *locked = ws->locked_snap_view;
	/*
	 * Paused while the locked window is minimized or unmapped.
	 * Normal floating/window behavior applies until it is restored.
	 */
	if (!locked->mapped || locked->minimized || locked->fullscreen
			|| locked->maximized != VIEW_AXIS_NONE
			|| locked->workspace != ws) {
		return NULL;
	}
	if (ws->locked_snap_edge != LAB_EDGE_LEFT
			&& ws->locked_snap_edge != LAB_EDGE_RIGHT) {
		return NULL;
	}
	if (edge_out) {
		*edge_out = ws->locked_snap_edge;
	}
	return locked;
}

static void
snap_to_opposite_of_locked(struct view *view, struct view *locked,
		enum lab_edge locked_edge)
{
	enum lab_edge opp_edge = lab_edge_invert(locked_edge);
	struct output *output = output_is_usable(locked->output)
		? locked->output : view->output;
	if (!output_is_usable(output)) {
		return;
	}

	struct wlr_box usable = output_usable_area_in_layout_coords(output);
	struct wlr_box box = view_get_edge_snap_box(view, output, opp_edge);

	struct border lm = ssd_get_margin(locked->ssd);
	struct border vm = ssd_get_margin(view->ssd);
	int locked_outer_x1 = locked->pending.x - lm.left;
	int locked_outer_x2 = locked->pending.x + locked->pending.width + lm.right;

	int min_w = 1, min_h = 1;
	view_adjust_size(view, &min_w, &min_h);

	if (opp_edge == LAB_EDGE_LEFT) {
		int left_x1 = usable.x + rc.gap;
		int left_x2 = locked_outer_x1 - rc.gap;
		int avail_w = left_x2 - left_x1 - (vm.left + vm.right);
		if (avail_w >= min_w) {
			box.x = left_x1 + vm.left;
			box.width = avail_w;
		}
	} else if (opp_edge == LAB_EDGE_RIGHT) {
		int right_x1 = locked_outer_x2 + rc.gap;
		int right_x2 = usable.x + usable.width - rc.gap;
		int avail_w = right_x2 - right_x1 - (vm.left + vm.right);
		if (avail_w >= min_w) {
			box.x = right_x1 + vm.left;
			box.width = avail_w;
		}
	}

	view_adjust_size(view, &box.width, &box.height);
	if (opp_edge == LAB_EDGE_RIGHT) {
		int right_x2 = usable.x + usable.width - rc.gap;
		box.x = right_x2 - vm.right - box.width;
	}

	view_set_shade(view, false);
	if (view->maximized != VIEW_AXIS_NONE) {
		view_set_maximized(view, VIEW_AXIS_NONE);
	} else {
		view_store_natural_geometry(view);
	}
	view_set_untiled(view);
	view_set_output(view, output);
	view->tiled = opp_edge;
	if (view->impl->notify_tiled) {
		view->impl->notify_tiled(view);
	}
	view_move_resize(view, box);
}

void
lock_snap_toggle(struct view *view, enum lab_edge edge)
{
	if (!view || !view->workspace) {
		return;
	}
	if (edge != LAB_EDGE_LEFT && edge != LAB_EDGE_RIGHT) {
		return;
	}
	if (view->fullscreen
			|| window_rules_get_property(view, "fixedPosition") == LAB_PROP_TRUE
			|| view_has_strut_partial(view)) {
		return;
	}

	struct workspace *ws = view->workspace;
	if (ws->locked_snap_view == view && ws->locked_snap_edge == edge) {
		ws->locked_snap_view = NULL;
		ws->locked_snap_edge = LAB_EDGE_NONE;
		return;
	}

	/*
	 * Snap before recording ws->locked_snap_view because view_snap_to_edge()
	 * calls view_set_untiled(), which clears any prior lock on the view.
	 */
	if (view->tiled != edge || view->maximized != VIEW_AXIS_NONE) {
		view_snap_to_edge(view, edge, /*across_outputs*/ false,
			/*combine*/ false);
	}
	ws->locked_snap_view = view;
	ws->locked_snap_edge = edge;
}

enum lab_edge
lock_snap_get_edge(struct view *view)
{
	if (!view || !view->workspace) {
		return LAB_EDGE_NONE;
	}
	struct workspace *ws = view->workspace;
	if (ws->locked_snap_view == view) {
		return ws->locked_snap_edge;
	}
	return LAB_EDGE_NONE;
}

void
lock_snap_on_first_map(struct view *view)
{
	if (!view_is_auto_snap_eligible(view, /*require_mapped*/ true,
			/*check_untiled*/ true)) {
		return;
	}
	enum lab_edge locked_edge = LAB_EDGE_NONE;
	struct view *locked = active_locked_view(view->workspace, &locked_edge);
	if (!locked || locked == view) {
		return;
	}
	snap_to_opposite_of_locked(view, locked, locked_edge);
}

bool
lock_snap_intercept_maximize(struct view *view)
{
	if (!view_is_auto_snap_eligible(view, /*require_mapped*/ false,
			/*check_untiled*/ false)) {
		return false;
	}
	enum lab_edge locked_edge = LAB_EDGE_NONE;
	struct view *locked = active_locked_view(view->workspace, &locked_edge);
	if (!locked || locked == view) {
		return false;
	}

	snap_to_opposite_of_locked(view, locked, locked_edge);
	if (view->impl->maximize) {
		view->impl->maximize(view, VIEW_AXIS_NONE);
	}
	return true;
}

void
lock_snap_on_unminimize(struct view *view)
{
	if (!view || !view->mapped || view->minimized || !view->workspace) {
		return;
	}
	struct workspace *ws = view->workspace;
	if (ws->locked_snap_view == view) {
		/* Locked view itself restored from minimize: resume its locked snap */
		enum lab_edge edge = ws->locked_snap_edge;
		if ((edge == LAB_EDGE_LEFT || edge == LAB_EDGE_RIGHT)
				&& !view->fullscreen
				&& view->maximized == VIEW_AXIS_NONE
				&& view->tiled != edge
				&& output_is_usable(view->output)) {
			view_set_untiled(view);
			view->tiled = edge;
			if (view->impl->notify_tiled) {
				view->impl->notify_tiled(view);
			}
			view_move_resize(view, view_get_edge_snap_box(view,
				view->output, edge));
			ws->locked_snap_view = view;
			ws->locked_snap_edge = edge;
		}
		return;
	}

	if (!view_is_auto_snap_eligible(view, /*require_mapped*/ true,
			/*check_untiled*/ false)) {
		return;
	}
	enum lab_edge locked_edge = LAB_EDGE_NONE;
	struct view *locked = active_locked_view(ws, &locked_edge);
	if (!locked || locked == view) {
		return;
	}
	snap_to_opposite_of_locked(view, locked, locked_edge);
}

void
lock_snap_on_untile(struct view *view)
{
	if (!view || !view->workspace) {
		return;
	}
	struct workspace *ws = view->workspace;
	if (ws->locked_snap_view == view) {
		ws->locked_snap_view = NULL;
		ws->locked_snap_edge = LAB_EDGE_NONE;
	}
}

void
lock_snap_on_workspace_change(struct view *view,
		struct workspace *old_workspace)
{
	if (!view || !old_workspace) {
		return;
	}
	if (old_workspace->locked_snap_view == view) {
		old_workspace->locked_snap_view = NULL;
		old_workspace->locked_snap_edge = LAB_EDGE_NONE;
	}
}

void
lock_snap_on_view_destroy(struct view *view)
{
	if (!view) {
		return;
	}
	struct workspace *ws;
	wl_list_for_each(ws, &server.workspaces.all, link) {
		if (ws->locked_snap_view == view) {
			ws->locked_snap_view = NULL;
			ws->locked_snap_edge = LAB_EDGE_NONE;
		}
	}
}
