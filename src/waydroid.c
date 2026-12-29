// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "waydroid.h"
#include <linux/input-event-codes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_seat.h>
#include "labwc.h"
#include "view.h"

bool
waydroid_is_app(const struct view *view)
{
	return view && view->app_id && !strncmp(view->app_id, "waydroid.", 9);
}

bool
waydroid_is_view(const struct view *view)
{
	return waydroid_is_app(view)
		|| (view && view->app_id && !strcmp(view->app_id, "Waydroid"));
}

void
waydroid_view_focused(const struct view *view)
{
	if (!waydroid_is_view(view)) {
		return;
	}
	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	if (!runtime_dir || !*runtime_dir) {
		return;
	}

	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	int n = snprintf(addr.sun_path, sizeof(addr.sun_path),
		"%s/waydroid-tray.sock", runtime_dir);
	if (n <= 0 || (size_t)n >= sizeof(addr.sun_path)) {
		return;
	}

	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		return;
	}
	const char *msg = waydroid_is_app(view) ? "app" : "full";
	(void)sendto(fd, msg, strlen(msg), MSG_DONTWAIT,
		(struct sockaddr *)&addr, sizeof(addr));
	close(fd);
}

void
waydroid_go_back(struct view *view)
{
	if (!view || !view->surface) {
		return;
	}
	desktop_focus_view(view, /*raise*/ true);
	struct wlr_seat *seat = server.seat.wlr_seat;
	struct wlr_keyboard *keyboard = server.seat.keyboard_group
		? &server.seat.keyboard_group->keyboard
		: wlr_seat_get_keyboard(seat);
	if (!keyboard) {
		return;
	}
	struct timespec now = {0};
	clock_gettime(CLOCK_MONOTONIC, &now);
	uint32_t msec = (uint32_t)((uint64_t)now.tv_sec * 1000
		+ (uint64_t)now.tv_nsec / 1000000);
	wlr_seat_set_keyboard(seat, keyboard);
	wlr_seat_keyboard_notify_key(seat, msec, KEY_BACK,
		WL_KEYBOARD_KEY_STATE_PRESSED);
	wlr_seat_keyboard_notify_key(seat, msec + 1, KEY_BACK,
		WL_KEYBOARD_KEY_STATE_RELEASED);
}
