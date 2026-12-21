/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_ANIMATION_H
#define LABWC_ANIMATION_H

#include <stdint.h>
#include <stdbool.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>

struct view;

struct animation {
	struct animation_impl *impl;
	int64_t start_time;
	double duration;
	bool finished;

	struct wlr_scene_transform *transform;
	struct wlr_output *wlr_output;
	struct view *view;

	struct wl_listener output_commit;
	struct wl_listener output_destroy;
	struct wl_listener view_destroy;

	struct {
		struct wl_signal finished;
	} events;
};

struct scale_animation {
	struct animation base;
	double (*h_curve)(double t);
	double (*v_curve)(double t);
};

/*
 * Animates a view between two on-screen rectangles (position + size), by
 * mapping the view's subtree onto an interpolated dst box. Coordinates are in
 * the same space as the transform node's parent (i.e. relative to the parent,
 * which is where view->scene_tree lives).
 */
struct geometry_animation {
	struct animation base;
	struct wlr_box from;
	struct wlr_box to;
	/* Source box of the subtree when the animation started */
	struct wlr_box src_from;
	double (*curve)(double t);
};

struct animation_impl {
	void (*run)(struct animation *self, double t);
	void (*finish)(struct animation *self);
};

bool animation_init(struct animation *animation, struct animation_impl *impl,
		double duration, struct view *view);
void animation_finish(struct animation *animation);

struct animation *scale_animation_start(struct view *view, double duration,
		double (*h_curve)(double t), double (*v_curve)(double t));
struct animation *zoom_animation_start(struct view *view, double duration,
		double (*curve)(double t));
struct animation *geometry_animation_start(struct view *view,
		const struct wlr_box *from, const struct wlr_box *to,
		double duration, double (*curve)(double t));
struct animation *minimize_animation_start(struct view *view, bool minimize);

bool animation_apply_query(const char *query);
bool animation_set_dock_icons(const char *payload);

double animation_curve_linear_in(double t);
double animation_curve_linear_out(double t);
double animation_curve_elastic_in(double t);
double animation_curve_elastic_out(double t);
double animation_curve_bounce_in(double t);
double animation_curve_bounce_out(double t);
double animation_curve_overshoot_in(double t);
double animation_curve_overshoot_out(double t);
double animation_curve_cubic_in(double t);
double animation_curve_cubic_out(double t);

#endif /* LABWC_ANIMATION_H */
