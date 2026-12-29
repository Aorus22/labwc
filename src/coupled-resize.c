// SPDX-License-Identifier: GPL-2.0-only
#include "coupled-resize.h"
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <wlr/util/box.h>
#include "common/border.h"
#include "common/macros.h"
#include "common/mem.h"
#include "config/rcxml.h"
#include "input/cursor.h"
#include "labwc.h"
#include "output.h"
#include "resize-outlines.h"
#include "ssd.h"
#include "view.h"
#include "waydroid.h"
#include "workspace-transition.h"

#define COUPLED_GAP_TOLERANCE 8
#define COUPLED_SAME_SIDE_TOLERANCE 4

enum coupled_side {
	SIDE_NONE = 0,
	SIDE_LESS = 1,    /* left (X) or top (Y) */
	SIDE_GREATER = 2, /* right (X) or bottom (Y) */
};

struct coupled_peer {
	struct view *view;
	struct wlr_box grab_box;
	struct border margin;
	enum coupled_side x_side;
	enum coupled_side y_side;
	int min_w;
	int min_h;
	struct wlr_box pending_geo;
	struct wl_listener destroy;
	struct wl_list link;
};

static struct {
	bool active;
	struct view *grabbed_view;
	enum lab_edge active_edges;
	int base_left_x2;
	int base_right_x1;
	int base_top_y2;
	int base_bottom_y1;
	struct wl_list peers;
} state = {
	.peers = { .prev = &state.peers, .next = &state.peers },
};

static int
clamp_int(int val, int lo, int hi)
{
	return MIN(MAX(val, lo), hi);
}

static bool
box_equal(struct wlr_box a, struct wlr_box b)
{
	return a.x == b.x && a.y == b.y
		&& a.width == b.width && a.height == b.height;
}

static struct wlr_box
view_outer_box(struct view *view, struct border *margin_out)
{
	struct border m = ssd_get_margin(view->ssd);
	if (margin_out) {
		*margin_out = m;
	}
	return (struct wlr_box){
		.x = view->current.x - m.left,
		.y = view->current.y - m.top,
		.width = view->current.width + m.left + m.right,
		.height = view->current.height + m.top + m.bottom,
	};
}

static bool
view_is_tile_eligible(struct view *view, struct output *output)
{
	if (!view || !view->mapped || view->minimized || view->shaded
			|| view->fullscreen || view->maximized != VIEW_AXIS_NONE) {
		return false;
	}
	if (!view->tiled || view->tiled == LAB_EDGE_CENTER
			|| view->tiled_region || view->tiled_region_evacuate) {
		return false;
	}
	if (!view->visible_on_all_workspaces
			&& view->workspace != server.workspaces.current) {
		return false;
	}
	if (!output_is_usable(view->output)) {
		return false;
	}
	if (output && view->output != output) {
		return false;
	}
	if (!workspace_transition_view_interactive(view)) {
		return false;
	}
	return true;
}

static enum lab_edge
view_interior_edges(struct view *view)
{
	if (!view_is_tile_eligible(view, NULL)) {
		return LAB_EDGE_NONE;
	}
	enum lab_edge inner = LAB_EDGE_NONE;
	enum lab_edge lr = view->tiled & LAB_EDGES_LEFT_RIGHT;
	if (lr == LAB_EDGE_LEFT) {
		inner |= LAB_EDGE_RIGHT;
	} else if (lr == LAB_EDGE_RIGHT) {
		inner |= LAB_EDGE_LEFT;
	}
	enum lab_edge tb = view->tiled & LAB_EDGES_TOP_BOTTOM;
	if (tb == LAB_EDGE_TOP) {
		inner |= LAB_EDGE_BOTTOM;
	} else if (tb == LAB_EDGE_BOTTOM) {
		inner |= LAB_EDGE_TOP;
	}
	return inner;
}

static struct coupled_peer *
find_peer(struct view *view)
{
	struct coupled_peer *peer;
	wl_list_for_each(peer, &state.peers, link) {
		if (peer->view == view) {
			return peer;
		}
	}
	return NULL;
}

static void
peer_remove(struct coupled_peer *peer)
{
	wl_list_remove(&peer->destroy.link);
	wl_list_remove(&peer->link);
	free(peer);
}

static void
handle_peer_destroy(struct wl_listener *listener, void *data)
{
	struct coupled_peer *peer = wl_container_of(listener, peer, destroy);
	peer_remove(peer);
}

static struct coupled_peer *
ensure_peer(struct view *view)
{
	struct coupled_peer *peer = find_peer(view);
	if (peer) {
		return peer;
	}
	peer = znew(*peer);
	peer->view = view;
	peer->grab_box = view->current;
	peer->margin = ssd_get_margin(view->ssd);
	peer->min_w = 1;
	peer->min_h = 1;
	view_adjust_size(view, &peer->min_w, &peer->min_h);
	peer->pending_geo = view->current;
	peer->destroy.notify = handle_peer_destroy;
	wl_signal_add(&view->events.destroy, &peer->destroy);
	wl_list_insert(state.peers.prev, &peer->link);
	return peer;
}

static bool
span_overlaps(int a1, int a2, int b1, int b2)
{
	return MAX(a1, b1) < MIN(a2, b2);
}

static bool
span_covered_by_side(int s1, int s2, bool x_axis, enum coupled_side side)
{
	struct coupled_peer *peer;
	wl_list_for_each(peer, &state.peers, link) {
		enum coupled_side ps = x_axis ? peer->x_side : peer->y_side;
		if (ps != side) {
			continue;
		}
		struct wlr_box po = view_outer_box(peer->view, NULL);
		int p1 = x_axis ? po.y : po.x;
		int p2 = x_axis ? (po.y + po.height) : (po.x + po.width);
		if (p1 <= s1 && p2 >= s2) {
			return true;
		}
	}
	return false;
}

static bool
collect_axis_peers(struct view *grabbed, enum lab_edge edge)
{
	bool x_axis = (edge == LAB_EDGE_LEFT || edge == LAB_EDGE_RIGHT);
	enum lab_edge axis_mask = x_axis
		? LAB_EDGES_LEFT_RIGHT : LAB_EDGES_TOP_BOTTOM;
	enum coupled_side grab_side = (edge == LAB_EDGE_RIGHT || edge == LAB_EDGE_BOTTOM)
		? SIDE_LESS : SIDE_GREATER;
	enum coupled_side opp_side = (grab_side == SIDE_LESS)
		? SIDE_GREATER : SIDE_LESS;
	enum lab_edge same_tiled = grabbed->tiled & axis_mask;
	enum lab_edge opp_tiled = lab_edge_invert(same_tiled);

	struct wlr_box grab_outer = view_outer_box(grabbed, NULL);
	int split_coord = (grab_side == SIDE_LESS)
		? (x_axis ? grab_outer.x + grab_outer.width
			: grab_outer.y + grab_outer.height)
		: (x_axis ? grab_outer.x : grab_outer.y);
	int grab_ortho1 = x_axis ? grab_outer.y : grab_outer.x;
	int grab_ortho2 = x_axis ? (grab_outer.y + grab_outer.height)
		: (grab_outer.x + grab_outer.width);

	bool found_opp = false;
	int opp_facing_ref = 0;
	int opp_ortho1 = INT_MAX;
	int opp_ortho2 = INT_MIN;

	/* Pass 1: find opposite-side tiled views facing the split */
	struct view *v;
	wl_list_for_each(v, &server.views, link) {
		if (v == grabbed || !view_is_tile_eligible(v, grabbed->output)) {
			continue;
		}
		if ((v->tiled & axis_mask) != opp_tiled) {
			continue;
		}
		struct wlr_box vo = view_outer_box(v, NULL);
		int v_ortho1 = x_axis ? vo.y : vo.x;
		int v_ortho2 = x_axis ? (vo.y + vo.height) : (vo.x + vo.width);
		if (!span_overlaps(grab_ortho1, grab_ortho2, v_ortho1, v_ortho2)) {
			continue;
		}
		int v_facing = (grab_side == SIDE_LESS)
			? (x_axis ? vo.x : vo.y)
			: (x_axis ? vo.x + vo.width : vo.y + vo.height);
		int actual_gap = (grab_side == SIDE_LESS)
			? (v_facing - split_coord) : (split_coord - v_facing);
		if (actual_gap < -2 || abs(actual_gap - rc.gap) > COUPLED_GAP_TOLERANCE) {
			continue;
		}
		if (span_covered_by_side(v_ortho1, v_ortho2, x_axis, opp_side)) {
			continue;
		}
		struct coupled_peer *peer = ensure_peer(v);
		if (x_axis) {
			peer->x_side = opp_side;
		} else {
			peer->y_side = opp_side;
		}
		if (!found_opp) {
			opp_facing_ref = v_facing;
			found_opp = true;
		}
		opp_ortho1 = MIN(opp_ortho1, v_ortho1);
		opp_ortho2 = MAX(opp_ortho2, v_ortho2);
	}

	if (!found_opp) {
		return false;
	}

	struct coupled_peer *grab_peer = ensure_peer(grabbed);
	if (x_axis) {
		grab_peer->x_side = grab_side;
		if (grab_side == SIDE_LESS) {
			state.base_left_x2 = split_coord;
			state.base_right_x1 = opp_facing_ref;
		} else {
			state.base_right_x1 = split_coord;
			state.base_left_x2 = opp_facing_ref;
		}
	} else {
		grab_peer->y_side = grab_side;
		if (grab_side == SIDE_LESS) {
			state.base_top_y2 = split_coord;
			state.base_bottom_y1 = opp_facing_ref;
		} else {
			state.base_bottom_y1 = split_coord;
			state.base_top_y2 = opp_facing_ref;
		}
	}

	/* Pass 2: find same-side siblings (e.g. quarter tiles sharing the split) */
	wl_list_for_each(v, &server.views, link) {
		if (v == grabbed || !view_is_tile_eligible(v, grabbed->output)) {
			continue;
		}
		if ((v->tiled & axis_mask) != same_tiled) {
			continue;
		}
		struct wlr_box vo = view_outer_box(v, NULL);
		int v_ortho1 = x_axis ? vo.y : vo.x;
		int v_ortho2 = x_axis ? (vo.y + vo.height) : (vo.x + vo.width);
		if (!span_overlaps(opp_ortho1, opp_ortho2, v_ortho1, v_ortho2)) {
			continue;
		}
		int v_inner = (grab_side == SIDE_LESS)
			? (x_axis ? vo.x + vo.width : vo.y + vo.height)
			: (x_axis ? vo.x : vo.y);
		if (abs(v_inner - split_coord) > COUPLED_SAME_SIDE_TOLERANCE) {
			continue;
		}
		if (span_covered_by_side(v_ortho1, v_ortho2, x_axis, grab_side)) {
			continue;
		}
		struct coupled_peer *peer = ensure_peer(v);
		if (x_axis) {
			peer->x_side = grab_side;
		} else {
			peer->y_side = grab_side;
		}
	}

	return true;
}

bool
coupled_resize_begin(struct view *view, enum lab_edge edges, bool *keep_tiled)
{
	assert(view);
	coupled_resize_end();

	if (keep_tiled) {
		*keep_tiled = false;
	}

	enum lab_edge interior = view_interior_edges(view);
	if (interior == LAB_EDGE_NONE || edges == LAB_EDGE_NONE) {
		return false;
	}

	/*
	 * Only couple when all edges being resized are interior split edges.
	 * Resizing an outer edge (or Super+Right-drag corner on a half-tiled
	 * window) untiles and resizes the single window normally.
	 */
	if (edges & ~interior) {
		return false;
	}

	state.grabbed_view = view;
	enum lab_edge x_edge = edges & LAB_EDGES_LEFT_RIGHT;
	enum lab_edge y_edge = edges & LAB_EDGES_TOP_BOTTOM;

	if (x_edge && collect_axis_peers(view, x_edge)) {
		state.active_edges |= x_edge;
	}
	if (y_edge && collect_axis_peers(view, y_edge)) {
		state.active_edges |= y_edge;
	}

	if (state.active_edges == LAB_EDGE_NONE) {
		coupled_resize_end();
		return false;
	}

	state.active = true;
	if (keep_tiled) {
		*keep_tiled = (edges & ~state.active_edges) == 0;
	}
	return true;
}

bool
coupled_resize_active(void)
{
	return state.active;
}

static void
update_observed_min_sizes(void)
{
	struct coupled_peer *peer;
	wl_list_for_each(peer, &state.peers, link) {
		struct view *v = peer->view;
		if (v->pending_configure_serial != 0) {
			continue;
		}
		if (peer->x_side != SIDE_NONE
				&& v->pending.width < peer->grab_box.width
				&& v->current.width > v->pending.width + 2) {
			peer->min_w = MAX(peer->min_w, v->current.width);
		}
		if (peer->y_side != SIDE_NONE
				&& v->pending.height < peer->grab_box.height
				&& v->current.height > v->pending.height + 2) {
			peer->min_h = MAX(peer->min_h, v->current.height);
		}
	}
}

void
coupled_resize_process(double dx, double dy)
{
	if (!state.active) {
		return;
	}

	update_observed_min_sizes();

	struct coupled_peer *peer;
	wl_list_for_each(peer, &state.peers, link) {
		peer->pending_geo = peer->grab_box;
	}

	if (state.active_edges & LAB_EDGES_LEFT_RIGHT) {
		int delta = (int)llround(dx);
		int min_delta = INT_MIN;
		int max_delta = INT_MAX;

		wl_list_for_each(peer, &state.peers, link) {
			if (peer->x_side == SIDE_LESS) {
				int d = peer->grab_box.x + peer->min_w
					+ peer->margin.right - state.base_left_x2;
				min_delta = MAX(min_delta, d);
			} else if (peer->x_side == SIDE_GREATER) {
				int right_inner =
					peer->grab_box.x + peer->grab_box.width;
				int d = (right_inner - peer->min_w
					- peer->margin.left) - state.base_right_x1;
				max_delta = MIN(max_delta, d);
			}
		}

		delta = (min_delta <= max_delta)
			? clamp_int(delta, min_delta, max_delta) : 0;

		int new_left_x2 = state.base_left_x2 + delta;
		int new_right_x1 = state.base_right_x1 + delta;

		wl_list_for_each(peer, &state.peers, link) {
			if (peer->x_side == SIDE_LESS) {
				int w = new_left_x2 - peer->margin.right
					- peer->grab_box.x;
				int h = peer->pending_geo.height;
				view_adjust_size(peer->view, &w, &h);
				peer->pending_geo.x = peer->grab_box.x;
				peer->pending_geo.width = w;
			} else if (peer->x_side == SIDE_GREATER) {
				int right_inner =
					peer->grab_box.x + peer->grab_box.width;
				int w = right_inner
					- (new_right_x1 + peer->margin.left);
				int h = peer->pending_geo.height;
				view_adjust_size(peer->view, &w, &h);
				peer->pending_geo.x = right_inner - w;
				peer->pending_geo.width = w;
			}
		}
	}

	if (state.active_edges & LAB_EDGES_TOP_BOTTOM) {
		int delta = (int)llround(dy);
		int min_delta = INT_MIN;
		int max_delta = INT_MAX;

		wl_list_for_each(peer, &state.peers, link) {
			if (peer->y_side == SIDE_LESS) {
				int d = peer->grab_box.y + peer->min_h
					+ peer->margin.bottom - state.base_top_y2;
				min_delta = MAX(min_delta, d);
			} else if (peer->y_side == SIDE_GREATER) {
				int bottom_inner =
					peer->grab_box.y + peer->grab_box.height;
				int d = (bottom_inner - peer->min_h
					- peer->margin.top) - state.base_bottom_y1;
				max_delta = MIN(max_delta, d);
			}
		}

		delta = (min_delta <= max_delta)
			? clamp_int(delta, min_delta, max_delta) : 0;

		int new_top_y2 = state.base_top_y2 + delta;
		int new_bottom_y1 = state.base_bottom_y1 + delta;

		wl_list_for_each(peer, &state.peers, link) {
			if (peer->y_side == SIDE_LESS) {
				int w = peer->pending_geo.width;
				int h = new_top_y2 - peer->margin.bottom
					- peer->grab_box.y;
				view_adjust_size(peer->view, &w, &h);
				peer->pending_geo.y = peer->grab_box.y;
				peer->pending_geo.height = h;
			} else if (peer->y_side == SIDE_GREATER) {
				int bottom_inner =
					peer->grab_box.y + peer->grab_box.height;
				int w = peer->pending_geo.width;
				int h = bottom_inner
					- (new_bottom_y1 + peer->margin.top);
				view_adjust_size(peer->view, &w, &h);
				peer->pending_geo.y = bottom_inner - h;
				peer->pending_geo.height = h;
			}
		}
	}

	wl_list_for_each(peer, &state.peers, link) {
		struct view *v = peer->view;
		if (!v->mapped || v->minimized) {
			continue;
		}
		if (rc.resize_draw_contents && !waydroid_is_view(v)) {
			if (!box_equal(v->pending, peer->pending_geo)) {
				view_move_resize(v, peer->pending_geo);
			}
		} else {
			resize_outlines_update(v, peer->pending_geo);
		}
	}
}

void
coupled_resize_finish_outlines(void)
{
	if (!state.active) {
		return;
	}
	struct coupled_peer *peer;
	wl_list_for_each(peer, &state.peers, link) {
		if (resize_outlines_enabled(peer->view)) {
			resize_outlines_finish(peer->view);
		}
	}
}

void
coupled_resize_end(void)
{
	struct coupled_peer *peer, *tmp;
	wl_list_for_each_safe(peer, tmp, &state.peers, link) {
		resize_outlines_hide(peer->view);
		peer_remove(peer);
	}
	state.active = false;
	state.grabbed_view = NULL;
	state.active_edges = LAB_EDGE_NONE;
}

bool
coupled_resize_view_edge(struct view *view, enum lab_edge edge)
{
	if (!state.active) {
		return false;
	}
	struct coupled_peer *peer = find_peer(view);
	if (!peer) {
		return false;
	}
	switch (edge) {
	case LAB_EDGE_LEFT:
		return peer->x_side == SIDE_GREATER;
	case LAB_EDGE_RIGHT:
		return peer->x_side == SIDE_LESS;
	case LAB_EDGE_TOP:
		return peer->y_side == SIDE_GREATER;
	case LAB_EDGE_BOTTOM:
		return peer->y_side == SIDE_LESS;
	default:
		return false;
	}
}

static bool
find_gap_pair(double x, double y, struct output *output, bool x_axis,
		struct view **less_out, struct view **greater_out)
{
	struct view *a;
	wl_list_for_each(a, &server.views, link) {
		if (!view_is_tile_eligible(a, output)) {
			continue;
		}
		enum lab_edge a_axis = a->tiled
			& (x_axis ? LAB_EDGES_LEFT_RIGHT : LAB_EDGES_TOP_BOTTOM);
		if (a_axis != (x_axis ? LAB_EDGE_LEFT : LAB_EDGE_TOP)) {
			continue;
		}
		struct wlr_box ao = view_outer_box(a, NULL);
		int a_edge = x_axis ? (ao.x + ao.width) : (ao.y + ao.height);
		int a_o1 = x_axis ? ao.y : ao.x;
		int a_o2 = x_axis ? (ao.y + ao.height) : (ao.x + ao.width);
		double primary = x_axis ? x : y;
		double ortho = x_axis ? y : x;

		if (primary < a_edge || primary > a_edge + rc.gap + 4) {
			continue;
		}
		if (ortho < a_o1 - rc.gap - 4 || ortho > a_o2 + rc.gap + 4) {
			continue;
		}

		struct view *b;
		wl_list_for_each(b, &server.views, link) {
			if (b == a || !view_is_tile_eligible(b, output)) {
				continue;
			}
			enum lab_edge b_axis = b->tiled
				& (x_axis ? LAB_EDGES_LEFT_RIGHT : LAB_EDGES_TOP_BOTTOM);
			if (b_axis != (x_axis ? LAB_EDGE_RIGHT : LAB_EDGE_BOTTOM)) {
				continue;
			}
			struct wlr_box bo = view_outer_box(b, NULL);
			int b_edge = x_axis ? bo.x : bo.y;
			int b_o1 = x_axis ? bo.y : bo.x;
			int b_o2 = x_axis ? (bo.y + bo.height) : (bo.x + bo.width);
			int actual_gap = b_edge - a_edge;
			if (actual_gap < 0 || abs(actual_gap - rc.gap) > COUPLED_GAP_TOLERANCE) {
				continue;
			}
			if (primary > b_edge) {
				continue;
			}
			int o1 = MAX(a_o1, b_o1);
			int o2 = MIN(a_o2, b_o2);
			if (o1 >= o2) {
				continue;
			}
			if (ortho >= o1 && ortho < o2) {
				*less_out = a;
				*greater_out = b;
				return true;
			}
		}
	}
	return false;
}

bool
coupled_resize_gap_context(double x, double y, struct cursor_context *ctx)
{
	if (server.input_mode != LAB_INPUT_STATE_PASSTHROUGH
			|| server.seat.drag.active) {
		return false;
	}

	struct output *output = output_nearest_to(x, y);
	if (!output_is_usable(output)) {
		return false;
	}

	struct view *left_v = NULL, *right_v = NULL;
	struct view *top_v = NULL, *bottom_v = NULL;
	bool hit_x = find_gap_pair(x, y, output, /*x_axis*/ true,
		&left_v, &right_v);
	bool hit_y = find_gap_pair(x, y, output, /*x_axis*/ false,
		&top_v, &bottom_v);

	if (!hit_x && !hit_y) {
		return false;
	}

	if (hit_x && !hit_y) {
		if (server.active_view == right_v) {
			ctx->view = right_v;
			ctx->type = LAB_NODE_BORDER_LEFT;
		} else {
			ctx->view = left_v;
			ctx->type = LAB_NODE_BORDER_RIGHT;
		}
		return true;
	}

	if (hit_y && !hit_x) {
		if (server.active_view == bottom_v) {
			ctx->view = bottom_v;
			ctx->type = LAB_NODE_BORDER_TOP;
		} else {
			ctx->view = top_v;
			ctx->type = LAB_NODE_BORDER_BOTTOM;
		}
		return true;
	}

	/* Both X and Y gaps matched (e.g. 2x2 grid center cross) */
	if (server.active_view == right_v) {
		ctx->view = right_v;
		ctx->type = LAB_NODE_BORDER_LEFT;
	} else {
		ctx->view = left_v;
		ctx->type = LAB_NODE_BORDER_RIGHT;
	}
	return true;
}
