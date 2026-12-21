// SPDX-License-Identifier: GPL-2.0-only
#include "input/gestures.h"
#include <math.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_pointer_gestures_v1.h>
#include "common/macros.h"
#include "labwc.h"
#include "idle.h"
#include "workspaces.h"

#define WORKSPACE_SWIPE_AXIS_THRESHOLD 1.5
#define WORKSPACE_SWIPE_AXIS_RATIO 1.15

enum swipe_route {
	SWIPE_ROUTE_CLIENT,
	SWIPE_ROUTE_PENDING_THREE_FINGER,
	SWIPE_ROUTE_WORKSPACE,
};

static enum swipe_route swipe_route = SWIPE_ROUTE_CLIENT;
static uint32_t pending_swipe_fingers;
static uint32_t pending_swipe_begin_time;
static double pending_swipe_dx;
static double pending_swipe_dy;

static void
send_pending_swipe_to_client(struct seat *seat, uint32_t update_time)
{
	swipe_route = SWIPE_ROUTE_CLIENT;
	wlr_pointer_gestures_v1_send_swipe_begin(seat->pointer_gestures,
		seat->wlr_seat, pending_swipe_begin_time,
		pending_swipe_fingers);
	if (pending_swipe_dx || pending_swipe_dy) {
		wlr_pointer_gestures_v1_send_swipe_update(seat->pointer_gestures,
			seat->wlr_seat, update_time, pending_swipe_dx,
			pending_swipe_dy);
	}
}

static void
handle_pinch_begin(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, pinch_begin);
	struct wlr_pointer_pinch_begin_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	wlr_pointer_gestures_v1_send_pinch_begin(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->fingers);
}

static void
handle_pinch_update(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, pinch_update);
	struct wlr_pointer_pinch_update_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	wlr_pointer_gestures_v1_send_pinch_update(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->dx, event->dy,
		event->scale, event->rotation);
}

static void
handle_pinch_end(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, pinch_end);
	struct wlr_pointer_pinch_end_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	wlr_pointer_gestures_v1_send_pinch_end(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->cancelled);
}

static void
handle_swipe_begin(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, swipe_begin);
	struct wlr_pointer_swipe_begin_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	pending_swipe_fingers = event->fingers;
	pending_swipe_begin_time = event->time_msec;
	pending_swipe_dx = 0.0;
	pending_swipe_dy = 0.0;
	if (event->fingers >= 3) {
		swipe_route = SWIPE_ROUTE_PENDING_THREE_FINGER;
		return;
	}
	swipe_route = SWIPE_ROUTE_CLIENT;
	wlr_pointer_gestures_v1_send_swipe_begin(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->fingers);
}

static void
handle_swipe_update(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, swipe_update);
	struct wlr_pointer_swipe_update_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	if (swipe_route == SWIPE_ROUTE_PENDING_THREE_FINGER) {
		pending_swipe_dx += event->dx;
		pending_swipe_dy += event->dy;
		double dx = fabs(pending_swipe_dx);
		double dy = fabs(pending_swipe_dy);
		if (dx >= WORKSPACE_SWIPE_AXIS_THRESHOLD
				&& dx >= dy * WORKSPACE_SWIPE_AXIS_RATIO) {
			if (workspaces_swipe_begin()) {
				swipe_route = SWIPE_ROUTE_WORKSPACE;
				workspaces_swipe_update(pending_swipe_dx,
					event->time_msec);
			} else {
				send_pending_swipe_to_client(seat, event->time_msec);
			}
			return;
		}
		if (dy >= WORKSPACE_SWIPE_AXIS_THRESHOLD
				&& dy >= dx * WORKSPACE_SWIPE_AXIS_RATIO) {
			send_pending_swipe_to_client(seat, event->time_msec);
			return;
		}
		return;
	}
	if (swipe_route == SWIPE_ROUTE_WORKSPACE) {
		workspaces_swipe_update(event->dx, event->time_msec);
		return;
	}
	wlr_pointer_gestures_v1_send_swipe_update(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->dx, event->dy);
}

static void
handle_swipe_end(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, swipe_end);
	struct wlr_pointer_swipe_end_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	if (swipe_route == SWIPE_ROUTE_PENDING_THREE_FINGER) {
		send_pending_swipe_to_client(seat, event->time_msec);
	}
	if (swipe_route == SWIPE_ROUTE_WORKSPACE) {
		workspaces_swipe_end(event->cancelled, event->time_msec);
	} else {
		wlr_pointer_gestures_v1_send_swipe_end(seat->pointer_gestures,
			seat->wlr_seat, event->time_msec, event->cancelled);
	}
	swipe_route = SWIPE_ROUTE_CLIENT;
	pending_swipe_fingers = 0;
	pending_swipe_dx = 0.0;
	pending_swipe_dy = 0.0;
}

static void
handle_hold_begin(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, hold_begin);
	struct wlr_pointer_hold_begin_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	wlr_pointer_gestures_v1_send_hold_begin(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->fingers);
}

static void
handle_hold_end(struct wl_listener *listener, void *data)
{
	struct seat *seat = wl_container_of(listener, seat, hold_end);
	struct wlr_pointer_hold_end_event *event = data;

	idle_manager_notify_activity(seat->wlr_seat);
	cursor_set_visible(seat, /* visible */ true);

	wlr_pointer_gestures_v1_send_hold_end(seat->pointer_gestures,
		seat->wlr_seat, event->time_msec, event->cancelled);
}

void
gestures_init(struct seat *seat)
{
	seat->pointer_gestures = wlr_pointer_gestures_v1_create(server.wl_display);

	CONNECT_SIGNAL(seat->cursor, seat, pinch_begin);
	CONNECT_SIGNAL(seat->cursor, seat, pinch_update);
	CONNECT_SIGNAL(seat->cursor, seat, pinch_end);
	CONNECT_SIGNAL(seat->cursor, seat, swipe_begin);
	CONNECT_SIGNAL(seat->cursor, seat, swipe_update);
	CONNECT_SIGNAL(seat->cursor, seat, swipe_end);
	CONNECT_SIGNAL(seat->cursor, seat, hold_begin);
	CONNECT_SIGNAL(seat->cursor, seat, hold_end);
}

void
gestures_finish(struct seat *seat)
{
	if (swipe_route == SWIPE_ROUTE_WORKSPACE) {
		workspaces_swipe_cancel();
	}
	swipe_route = SWIPE_ROUTE_CLIENT;
	pending_swipe_fingers = 0;
	pending_swipe_dx = 0.0;
	pending_swipe_dy = 0.0;
	wl_list_remove(&seat->pinch_begin.link);
	wl_list_remove(&seat->pinch_update.link);
	wl_list_remove(&seat->pinch_end.link);
	wl_list_remove(&seat->swipe_begin.link);
	wl_list_remove(&seat->swipe_update.link);
	wl_list_remove(&seat->swipe_end.link);
	wl_list_remove(&seat->hold_begin.link);
	wl_list_remove(&seat->hold_end.link);
}
