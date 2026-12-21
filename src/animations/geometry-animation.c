// SPDX-License-Identifier: GPL-2.0-only
/*
 * geometry-animation.c: animate a view's on-screen rectangle (position and
 * size) between two states, e.g. maximize/unmaximize or snapping to an edge.
 *
 * The real geometry is applied immediately by labwc; the animation only maps
 * the view's subtree onto an interpolated dst box of the scene transform node,
 * so no extra configure events are sent to the client.
 *
 * Coordinate spaces:
 *   - `from` and `to` are absolute layout coordinates of the view's *content*
 *     box (the transform node's source box plus the node position).
 *   - The dst box is relative to the node position, hence the subtraction of
 *     view->current below.
 */
#include "animation.h"
#include "common/mem.h"
#include <math.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>
#include "view.h"

static struct animation *
animation_from_geometry(struct geometry_animation *geometry_animation)
{
	return &geometry_animation->base;
}

static struct geometry_animation *
geometry_from_animation(struct animation *animation)
{
	return (struct geometry_animation *)animation;
}

static void
geometry_animation_run(struct animation *animation, double t)
{
	struct geometry_animation *geometry_animation =
		geometry_from_animation(animation);
	struct view *view = animation->view;

	if (!view || !view->scene_tree) {
		return;
	}

	double e = geometry_animation->curve(t);

	struct wlr_box src = { 0 };
	wlr_scene_node_get_source_box(&view->scene_tree->node, &src);
	if (wlr_box_empty(&src)) {
		return;
	}

	const struct wlr_box *from = &geometry_animation->from;
	struct wlr_box to = geometry_animation->to;

	/*
	 * Until the client commits its new size we can only guess the final
	 * content box (window rect + client-side decoration padding). As soon as
	 * the source box changes we know the real geometry, so we retarget to the
	 * identity mapping. This makes the last frame land exactly on the real
	 * geometry, no matter how the padding differs between both states.
	 */
	if (!wlr_box_equal(&src, &geometry_animation->src_from)) {
		to.x = view->current.x + src.x;
		to.y = view->current.y + src.y;
		to.width = src.width;
		to.height = src.height;
	}

	double x = from->x + (to.x - from->x) * e;
	double y = from->y + (to.y - from->y) * e;
	double width = from->width + (to.width - from->width) * e;
	double height = from->height + (to.height - from->height) * e;

	struct wlr_box dst = {
		.x = (int)lround(x - view->current.x),
		.y = (int)lround(y - view->current.y),
		.width = (int)lround(width),
		.height = (int)lround(height),
	};

	/* A degenerate dst box would disable the transform entirely */
	if (dst.width < 1) {
		dst.width = 1;
	}
	if (dst.height < 1) {
		dst.height = 1;
	}

	wlr_scene_transform_set_dst_box(animation->transform, &dst);
}

static void
geometry_animation_finish(struct animation *animation)
{
	struct view *view = animation->view;

	/*
	 * Land on an identity mapping (dst == source box) instead of clearing the
	 * box, so the last frame does not visibly jump when the client's content
	 * box is larger than the view's geometry box (e.g. CSD shadows). The
	 * transform is cleared on the next regular geometry change, see
	 * view_reset_scene_transform().
	 */
	struct wlr_box src = { 0 };
	if (view && view->scene_tree) {
		wlr_scene_node_get_source_box(&view->scene_tree->node, &src);
	}
	if (wlr_box_empty(&src)) {
		src = (struct wlr_box){ 0 };
	}
	wlr_scene_transform_set_dst_box(animation->transform, &src);
}

static struct animation_impl geometry_animation_impl = {
	.run = geometry_animation_run,
	.finish = geometry_animation_finish,
};

struct animation *
geometry_animation_start(struct view *view, const struct wlr_box *from,
		const struct wlr_box *to, double duration,
		double (*curve)(double t))
{
	struct geometry_animation *geometry_animation = znew(*geometry_animation);
	geometry_animation->from = *from;
	geometry_animation->to = *to;
	geometry_animation->curve = curve;
	if (view->scene_tree) {
		wlr_scene_node_get_source_box(&view->scene_tree->node,
			&geometry_animation->src_from);
	}

	if (!animation_init(animation_from_geometry(geometry_animation),
			&geometry_animation_impl, duration, view)) {
		free(geometry_animation);
		return NULL;
	}
	return animation_from_geometry(geometry_animation);
}
