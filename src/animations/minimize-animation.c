// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L

#include "animation.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include "common/mem.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"
#include "view.h"

#define MAX_DOCK_ICONS 128

struct dock_icon_entry {
	char output[64];
	char app_id[128];
	int x;
	int y;
};

static struct dock_icon_entry dock_icons[MAX_DOCK_ICONS];
static size_t dock_icons_len;

struct minimize_animation {
	struct animation base;
	enum minimize_animation_style style;
	bool minimize;
	/* Target dock icon center in layout coordinates */
	double target_x;
	double target_y;
};

static struct minimize_animation *
minimize_from_animation(struct animation *animation)
{
	return (struct minimize_animation *)animation;
}

static double
ease_in_out_cubic(double t)
{
	if (t < 0.5) {
		return 4.0 * t * t * t;
	}
	double f = -2.0 * t + 2.0;
	return 1.0 - (f * f * f) / 2.0;
}

static const char *
strip_desktop_suffix(const char *s, char *buf, size_t buf_size)
{
	size_t len = strlen(s);
	if (len > 8 && !strcasecmp(s + len - 8, ".desktop")) {
		size_t copy_len = len - 8;
		if (copy_len >= buf_size) {
			copy_len = buf_size - 1;
		}
		memcpy(buf, s, copy_len);
		buf[copy_len] = '\0';
		return buf;
	}
	return s;
}

static const char *
last_dot_segment(const char *s)
{
	const char *dot = strrchr(s, '.');
	return (dot && dot[1] != '\0') ? dot + 1 : s;
}

static bool
app_id_matches(const char *a, const char *b, bool exact)
{
	if (!a || !b || !*a || !*b) {
		return false;
	}
	char a_buf[128], b_buf[128];
	const char *na = strip_desktop_suffix(a, a_buf, sizeof(a_buf));
	const char *nb = strip_desktop_suffix(b, b_buf, sizeof(b_buf));
	if (!strcasecmp(na, nb)) {
		return true;
	}
	if (exact) {
		return false;
	}
	return !strcasecmp(last_dot_segment(na), last_dot_segment(nb));
}

static bool
find_dock_icon_target(struct view *view, double *out_x, double *out_y)
{
	struct output *output = view->output;
	if (!output || !output->wlr_output) {
		return false;
	}

	struct wlr_box output_box = { 0 };
	wlr_output_layout_get_box(server.output_layout,
		output->wlr_output, &output_box);

	const char *out_name = output->wlr_output->name;
	const char *app_id = view->app_id;

	if (app_id && *app_id && dock_icons_len > 0) {
		/* Pass 1: exact (output, appId) match */
		for (size_t i = 0; i < dock_icons_len; i++) {
			if (out_name && !strcmp(dock_icons[i].output, out_name)
					&& app_id_matches(dock_icons[i].app_id, app_id, true)) {
				*out_x = output_box.x + dock_icons[i].x;
				*out_y = output_box.y + dock_icons[i].y;
				return true;
			}
		}
		/* Pass 2: fuzzy last-segment match on same output */
		for (size_t i = 0; i < dock_icons_len; i++) {
			if (out_name && !strcmp(dock_icons[i].output, out_name)
					&& app_id_matches(dock_icons[i].app_id, app_id, false)) {
				*out_x = output_box.x + dock_icons[i].x;
				*out_y = output_box.y + dock_icons[i].y;
				return true;
			}
		}
		/* Pass 3: exact appId match on any output (fallback) */
		for (size_t i = 0; i < dock_icons_len; i++) {
			if (app_id_matches(dock_icons[i].app_id, app_id, true)) {
				*out_x = output_box.x + dock_icons[i].x;
				*out_y = output_box.y + dock_icons[i].y;
				return true;
			}
		}
	}

	/* Fallback: bottom center of the view's output */
	*out_x = output_box.x + output_box.width * 0.5;
	*out_y = output_box.y + output_box.height - 24.0;
	return true;
}

static void
minimize_animation_run(struct animation *animation, double t)
{
	struct minimize_animation *anim = minimize_from_animation(animation);
	struct view *view = animation->view;
	if (!view || !view->scene_tree) {
		return;
	}

	struct wlr_box src = { 0 };
	wlr_scene_node_get_source_box(&view->scene_tree->node, &src);
	if (wlr_box_empty(&src)) {
		return;
	}

	double win_cx = view->current.x + src.x + src.width * 0.5;
	double win_cy = view->current.y + src.y + src.height * 0.5;

	double scale = 1.0;
	double cx = win_cx;
	double cy = win_cy;
	float opacity = 1.0f;

	if (anim->style == MINIMIZE_ANIM_WINDOWS) {
		double e = animation_curve_cubic_in(t);
		double p = anim->minimize ? e : (1.0 - e);

		scale = 1.0 - 0.15 * p;

		double dx = anim->target_x - win_cx;
		double dy = anim->target_y - win_cy;
		double dist = hypot(dx, dy);
		if (dist > 1.0) {
			double shift = fmin(120.0, dist);
			cx = win_cx + (dx / dist) * shift * p;
			cy = win_cy + (dy / dist) * shift * p;
		} else {
			cy = win_cy + 120.0 * p;
		}
		opacity = (float)(1.0 - p);
	} else {
		/* MINIMIZE_ANIM_MACOS (Scale) */
		double p = anim->minimize
			? ease_in_out_cubic(t)
			: (1.0 - animation_curve_cubic_in(t));

		scale = 1.0 - 0.92 * p;
		cx = win_cx + (anim->target_x - win_cx) * p;
		cy = win_cy + (anim->target_y - win_cy) * p;

		if (p <= 0.75) {
			opacity = 1.0f;
		} else {
			opacity = (float)(1.0 - (p - 0.75) / 0.25);
		}
	}

	if (opacity < 0.0f) {
		opacity = 0.0f;
	} else if (opacity > 1.0f) {
		opacity = 1.0f;
	}

	double w = fmax(round(src.width * scale), 1.0);
	double h = fmax(round(src.height * scale), 1.0);

	struct wlr_box dst = {
		.x = (int)lround((cx - w * 0.5) - view->current.x),
		.y = (int)lround((cy - h * 0.5) - view->current.y),
		.width = (int)w,
		.height = (int)h,
	};

	wlr_scene_transform_set_dst_box(animation->transform, &dst);
	wlr_scene_transform_set_opacity(animation->transform, opacity);
}

static void
minimize_animation_finish(struct animation *animation)
{
	struct wlr_box empty = { 0 };
	wlr_scene_transform_set_dst_box(animation->transform, &empty);
	wlr_scene_transform_set_opacity(animation->transform, 1.0f);
}

static struct animation_impl minimize_animation_impl = {
	.run = minimize_animation_run,
	.finish = minimize_animation_finish,
};

struct animation *
minimize_animation_start(struct view *view, bool minimize)
{
	enum minimize_animation_style style = rc.animations.minimize_style;
	if (style == MINIMIZE_ANIM_OFF) {
		return NULL;
	}

	double duration;
	if (rc.animations.minimize_duration_ms > 0) {
		duration = (double)rc.animations.minimize_duration_ms / 1000.0;
	} else if (style == MINIMIZE_ANIM_MACOS) {
		duration = 0.28;
	} else if (style == MINIMIZE_ANIM_CLASSIC) {
		duration = 0.20;
	} else {
		duration = 0.22;
	}

	if (style == MINIMIZE_ANIM_CLASSIC) {
		return zoom_animation_start(view, duration,
			minimize ? animation_curve_linear_out
				: animation_curve_linear_in);
	}

	struct minimize_animation *anim = znew(*anim);
	anim->style = style;
	anim->minimize = minimize;
	if (!find_dock_icon_target(view, &anim->target_x, &anim->target_y)) {
		free(anim);
		return NULL;
	}

	if (!animation_init(&anim->base, &minimize_animation_impl,
			duration, view)) {
		free(anim);
		return NULL;
	}
	if (minimize && view->scene_tree) {
		wlr_scene_node_raise_to_top(&view->scene_tree->node);
	}
	return &anim->base;
}

bool
animation_apply_query(const char *query)
{
	if (!query || !*query) {
		return false;
	}

	char *copy = strdup(query);
	if (!copy) {
		return false;
	}

	bool changed = false;
	char *saveptr = NULL;
	for (char *token = strtok_r(copy, "&\n", &saveptr); token;
			token = strtok_r(NULL, "&\n", &saveptr)) {
		char *eq = strchr(token, '=');
		if (!eq) {
			continue;
		}
		*eq = '\0';
		const char *key = token;
		const char *value = eq + 1;

		if (!strcmp(key, "style")) {
			if (!strcasecmp(value, "windows") || !strcasecmp(value, "win11")) {
				rc.animations.minimize_style = MINIMIZE_ANIM_WINDOWS;
			} else if (!strcasecmp(value, "macos") || !strcasecmp(value, "scale")) {
				rc.animations.minimize_style = MINIMIZE_ANIM_MACOS;
			} else if (!strcasecmp(value, "classic")) {
				rc.animations.minimize_style = MINIMIZE_ANIM_CLASSIC;
			} else if (!strcasecmp(value, "off") || !strcasecmp(value, "none")) {
				rc.animations.minimize_style = MINIMIZE_ANIM_OFF;
			} else {
				continue;
			}
			changed = true;
		} else if (!strcmp(key, "duration")) {
			int ms = atoi(value);
			if (ms <= 0) {
				rc.animations.minimize_duration_ms = 0;
			} else {
				if (ms < 50) {
					ms = 50;
				} else if (ms > 2000) {
					ms = 2000;
				}
				rc.animations.minimize_duration_ms = ms;
			}
			changed = true;
		}
	}

	free(copy);
	if (changed) {
		wlr_log(WLR_DEBUG,
			"animations: updated live config (style=%d, duration=%dms)",
			rc.animations.minimize_style,
			rc.animations.minimize_duration_ms);
	}
	return changed;
}

bool
animation_set_dock_icons(const char *payload)
{
	if (!payload) {
		return false;
	}

	dock_icons_len = 0;
	if (*payload == '\0' || *payload == '\n') {
		return true;
	}

	char *copy = strdup(payload);
	if (!copy) {
		return false;
	}

	char *saveptr = NULL;
	for (char *entry = strtok_r(copy, ";\n", &saveptr);
			entry && dock_icons_len < MAX_DOCK_ICONS;
			entry = strtok_r(NULL, ";\n", &saveptr)) {
		char *p1 = strchr(entry, '|');
		if (!p1) {
			continue;
		}
		*p1++ = '\0';
		char *p2 = strchr(p1, '|');
		if (!p2) {
			continue;
		}
		*p2++ = '\0';
		char *p3 = strchr(p2, '|');
		if (!p3) {
			continue;
		}
		*p3++ = '\0';

		if (!*p1) {
			continue;
		}

		struct dock_icon_entry *slot = &dock_icons[dock_icons_len++];
		snprintf(slot->output, sizeof(slot->output), "%s", entry);
		snprintf(slot->app_id, sizeof(slot->app_id), "%s", p1);
		slot->x = atoi(p2);
		slot->y = atoi(p3);
	}

	free(copy);
	return true;
}
