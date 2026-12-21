// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "workspace-transition.h"
#include <math.h>
#include <stdint.h>
#include <time.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include "common/mem.h"
#include "labwc.h"
#include "output.h"
#include "view.h"
#include "workspaces.h"

#define WORKSPACE_SPRING_MASS 1.0
#define WORKSPACE_SPRING_STIFFNESS 460.0
#define WORKSPACE_SPRING_EPSILON 0.0003
#define WORKSPACE_SPRING_FALLBACK_MS 8

enum transition_phase {
	TRANSITION_IDLE,
	TRANSITION_TRACKING,
	TRANSITION_SETTLING,
};

struct workspace_transition_state {
	enum transition_phase phase;
	struct workspace *source;
	struct workspace *target;
	struct workspace *active;
	struct wl_event_source *timer;
	struct wlr_output *output;
	struct wl_listener output_commit;
	struct wl_listener output_destroy;
	bool listeners_attached;
	int direction;
	double width;
	double source_offset;
	double start_offset;
	double goal_offset;
	double start_velocity;
	double velocity;
	int64_t start_time_us;
};

static struct workspace_transition_state transition;

static int64_t
monotonic_time_us(void)
{
	struct timespec now = {0};
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * INT64_C(1000000)
		+ (int64_t)now.tv_nsec / INT64_C(1000);
}

double
workspace_transition_layout_width(void)
{
	struct wlr_box layout_box = {0};
	if (server.output_layout) {
		wlr_output_layout_get_box(server.output_layout, NULL, &layout_box);
	}
	return layout_box.width > 0 ? layout_box.width : 1.0;
}

static struct output *
focused_usable_output(void)
{
	if (server.active_view && output_is_usable(server.active_view->output)) {
		return server.active_view->output;
	}
	struct output *cursor_out = output_nearest_to_cursor();
	if (output_is_usable(cursor_out)) {
		return cursor_out;
	}
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (output_is_usable(output) && output->wlr_output) {
			return output;
		}
	}
	return NULL;
}

double
workspace_transition_swipe_width(void)
{
	struct output *output = focused_usable_output();
	if (output && output->wlr_output && server.output_layout) {
		struct wlr_box box = {0};
		wlr_output_layout_get_box(server.output_layout,
			output->wlr_output, &box);
		if (box.width > 0) {
			return box.width;
		}
	}
	return workspace_transition_layout_width();
}

static void
detach_output_listeners(void)
{
	if (!transition.listeners_attached) {
		return;
	}
	wl_list_remove(&transition.output_commit.link);
	wl_list_remove(&transition.output_destroy.link);
	transition.listeners_attached = false;
	transition.output = NULL;
}

static void
schedule_outputs(void)
{
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (output_is_usable(output) && output->wlr_output) {
			wlr_output_schedule_frame(output->wlr_output);
		}
	}
}

static void
set_workspace_position(struct workspace *workspace, double x)
{
	if (workspace && workspace->tree) {
		wlr_scene_node_set_position(&workspace->tree->node,
			(int)lround(x), 0);
	}
}

static void
set_workspace_enabled(struct workspace *workspace, bool enabled)
{
	if (workspace && workspace->tree
			&& workspace->tree->node.enabled != enabled) {
		wlr_scene_node_set_enabled(&workspace->tree->node, enabled);
	}
}

static void
set_pair_enabled(struct workspace *source, struct workspace *target)
{
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		bool enabled = workspace == source || workspace == target;
		if (!enabled) {
			set_workspace_position(workspace, 0.0);
		}
		set_workspace_enabled(workspace, enabled);
	}
}

static double
workspace_offset(struct workspace *workspace)
{
	if (workspace == transition.source) {
		return transition.source_offset;
	}
	if (workspace == transition.target) {
		return transition.source_offset
			- transition.direction * transition.width;
	}
	return 0.0;
}

static void
set_omnipresent_view_positions(void)
{
	struct view *view;
	wl_list_for_each(view, &server.views, link) {
		if (!view->visible_on_all_workspaces || !view->workspace
				|| !view->scene_tree) {
			continue;
		}
		double parent_offset = workspace_offset(view->workspace);
		wlr_scene_node_set_position(&view->scene_tree->node,
			(int)lround(view->current.x - parent_offset),
			view->current.y);
	}
}

static void
apply_positions(void)
{
	double target_offset = transition.source_offset
		- transition.direction * transition.width;
	set_workspace_position(transition.source, transition.source_offset);
	set_workspace_position(transition.target, target_offset);

	set_omnipresent_view_positions();
	schedule_outputs();
}

static void
transition_set_state(struct workspace *source, struct workspace *target,
		int direction, double source_offset)
{
	transition.source = source;
	transition.target = target;
	transition.direction = direction < 0 ? -1 : 1;
	transition.width = workspace_transition_layout_width();
	transition.source_offset = fmax(-transition.width,
		fmin(transition.width, source_offset));
	transition.phase = TRANSITION_TRACKING;
	set_pair_enabled(source, target);
	apply_positions();
}

static bool
step_spring_frame(void)
{
	if (transition.phase != TRANSITION_SETTLING) {
		return false;
	}

	double elapsed = (monotonic_time_us() - transition.start_time_us) / 1e6;
	double omega = sqrt(WORKSPACE_SPRING_STIFFNESS / WORKSPACE_SPRING_MASS);
	double displacement = transition.start_offset - transition.goal_offset;
	double coefficient = transition.start_velocity + omega * displacement;
	double decay = exp(-omega * elapsed);
	transition.source_offset = transition.goal_offset
		+ (displacement + coefficient * elapsed) * decay;
	transition.velocity = (transition.start_velocity
		- omega * coefficient * elapsed) * decay;
	apply_positions();

	double position_epsilon = fmax(0.5,
		transition.width * WORKSPACE_SPRING_EPSILON);
	if (fabs(transition.source_offset - transition.goal_offset) <= position_epsilon
			&& fabs(transition.velocity) <= 8.0) {
		workspace_transition_finish(transition.active);
		return false;
	}
	return true;
}

static void
handle_output_commit(struct wl_listener *listener, void *data)
{
	(void)listener;
	struct wlr_output_event_commit *event = data;
	if (!(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) {
		return;
	}
	if (step_spring_frame() && transition.output) {
		wlr_output_schedule_frame(transition.output);
	}
}

static void
handle_output_destroy(struct wl_listener *listener, void *data)
{
	(void)listener;
	(void)data;
	workspace_transition_finish(transition.active);
}

static int
handle_spring_frame(void *data)
{
	(void)data;
	if (step_spring_frame() && !transition.listeners_attached && transition.timer) {
		wl_event_source_timer_update(transition.timer,
			WORKSPACE_SPRING_FALLBACK_MS);
	}
	return 0;
}

static void
transition_start_spring(struct workspace *source, struct workspace *target,
		int direction, bool commit, double release_velocity,
		double source_offset)
{
	detach_output_listeners();
	transition_set_state(source, target, direction, source_offset);
	transition.phase = TRANSITION_SETTLING;
	transition.start_offset = transition.source_offset;
	transition.goal_offset = commit
		? transition.direction * transition.width : 0.0;
	double omega = sqrt(WORKSPACE_SPRING_STIFFNESS / WORKSPACE_SPRING_MASS);
	/* A critical spring still overshoots if release speed exceeds the remaining travel. */
	double velocity_limit = fmin(2.0 * transition.width,
		omega * fabs(transition.goal_offset - transition.start_offset));
	transition.start_velocity = fmax(-velocity_limit,
		fmin(velocity_limit, release_velocity));
	transition.velocity = transition.start_velocity;
	transition.active = commit ? target : source;
	transition.start_time_us = monotonic_time_us();

	struct output *sync_output = focused_usable_output();
	if (sync_output && sync_output->wlr_output) {
		transition.output = sync_output->wlr_output;
		transition.output_commit.notify = handle_output_commit;
		wl_signal_add(&transition.output->events.commit,
			&transition.output_commit);
		transition.output_destroy.notify = handle_output_destroy;
		wl_signal_add(&transition.output->events.destroy,
			&transition.output_destroy);
		transition.listeners_attached = true;
		apply_positions();
		return;
	}
	if (!transition.timer) {
		workspace_transition_finish(transition.active);
		return;
	}
	apply_positions();
	wl_event_source_timer_update(transition.timer,
		WORKSPACE_SPRING_FALLBACK_MS);
}

void
workspace_transition_init(void)
{
	transition = (struct workspace_transition_state) {0};
	transition.timer = wl_event_loop_add_timer(server.wl_event_loop,
		handle_spring_frame, NULL);
	if (!transition.timer) {
		wlr_log(WLR_ERROR, "workspace-transition: failed to create spring timer");
	}
}

void
workspace_transition_fini(void)
{
	if (transition.phase != TRANSITION_IDLE) {
		workspace_transition_finish(server.workspaces.current);
	}
	if (transition.timer) {
		wl_event_source_remove(transition.timer);
	}
	transition = (struct workspace_transition_state) {0};
}

void
workspace_transition_preview(struct workspace *source, struct workspace *target,
		int direction, double source_offset_x)
{
	if (!source || !target || source == target) {
		return;
	}
	if (transition.phase == TRANSITION_SETTLING) {
		workspace_transition_finish(server.workspaces.current);
	}
	transition_set_state(source, target, direction, source_offset_x);
}

void
workspace_transition_settle(struct workspace *source, struct workspace *target,
		int direction, bool commit, double release_velocity)
{
	if (!source || !target || source == target) {
		workspace_transition_finish(server.workspaces.current);
		return;
	}
	if (transition.phase != TRANSITION_TRACKING
			|| transition.source != source || transition.target != target
			|| transition.direction != (direction < 0 ? -1 : 1)) {
		workspace_transition_preview(source, target, direction, 0.0);
	}
	transition_start_spring(source, target, direction, commit,
		release_velocity, transition.source_offset);
}

void
workspace_transition_switch(struct workspace *source, struct workspace *target,
		int direction)
{
	if (!source || !target || source == target) {
		workspace_transition_finish(target ? target : server.workspaces.current);
		return;
	}

	double source_offset = 0.0;
	double release_velocity = 0.0;
	if (transition.phase == TRANSITION_SETTLING
			&& (transition.source == source || transition.target == source)) {
		if (transition.source == source) {
			source_offset = transition.source_offset;
		} else {
			source_offset = transition.source_offset
				- transition.direction * transition.width;
		}
		release_velocity = transition.velocity;
		struct workspace *old_source = transition.source;
		struct workspace *old_target = transition.target;
		if (old_source != source && old_source != target) {
			set_workspace_position(old_source, 0.0);
			set_workspace_enabled(old_source, false);
		}
		if (old_target != source && old_target != target) {
			set_workspace_position(old_target, 0.0);
			set_workspace_enabled(old_target, false);
		}
		wl_event_source_timer_update(transition.timer, 0);
		transition.phase = TRANSITION_IDLE;
	} else if (transition.phase != TRANSITION_IDLE) {
		workspace_transition_finish(source);
	}

	transition_start_spring(source, target, direction, true,
		release_velocity, source_offset);
}

void
workspace_transition_finish(struct workspace *active)
{
	detach_output_listeners();
	if (transition.timer) {
		wl_event_source_timer_update(transition.timer, 0);
	}
	if (!active) {
		active = server.workspaces.current;
	}
	if (!active) {
		transition.phase = TRANSITION_IDLE;
		return;
	}

	struct view *view;
	wl_list_for_each(view, &server.views, link) {
		if (view->visible_on_all_workspaces && view->workspace != active) {
			view_move_to_workspace(view, active);
		}
	}

	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		set_workspace_position(workspace, 0.0);
		set_workspace_enabled(workspace, workspace == active);
	}
	wl_list_for_each(view, &server.views, link) {
		if (view->visible_on_all_workspaces && view->scene_tree) {
			wlr_scene_node_set_position(&view->scene_tree->node,
				view->current.x, view->current.y);
		}
	}

	transition.phase = TRANSITION_IDLE;
	transition.source = NULL;
	transition.target = NULL;
	transition.active = active;
	transition.direction = 0;
	transition.width = 0.0;
	transition.source_offset = 0.0;
	transition.start_offset = 0.0;
	transition.goal_offset = 0.0;
	transition.start_velocity = 0.0;
	transition.velocity = 0.0;
	schedule_outputs();
}

bool
workspace_transition_is_active(void)
{
	return transition.phase != TRANSITION_IDLE;
}

bool
workspace_transition_view_interactive(const struct view *view)
{
	return !workspace_transition_is_active() || !view
		|| view->visible_on_all_workspaces
		|| view->workspace == server.workspaces.current;
}
