// SPDX-License-Identifier: GPL-2.0-only
/*
 * action-ipc.c - unix-socket bridge for running labwc window actions from
 * external programs (used by the DMS window menu).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>

#include "action.h"
#include "action-ipc.h"
#include <wlr/types/wlr_scene.h>
#include "config/rcxml.h"
#include "animation.h"
#include "blur.h"
#include "common/mem.h"
#include "foreign-toplevel/foreign.h"
#include "input/cursor.h"
#include "labwc.h"
#include "lock-snap.h"
#include "output.h"
#include "shortcuts-inhibit.h"
#include "view.h"
#include "workspaces.h"

static int sock_fd = -1;
static char sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static struct wl_event_source *sock_source;
static struct wl_list clients;
static size_t client_count;

#define ACTION_IPC_REQUEST_MAX 8192
#define ACTION_IPC_CLIENT_TIMEOUT_MS 5000
#define ACTION_IPC_MAX_CLIENTS 32

struct action_ipc_client {
	struct wl_list link;
	int fd;
	struct wl_event_source *io_source;
	struct wl_event_source *timeout_source;
	char request[ACTION_IPC_REQUEST_MAX];
	size_t request_length;
	char *response;
	size_t response_length;
	size_t response_offset;
};

static void
run_action_line(char *line)
{
	/*
	 * No focused view is a valid state (e.g. the desktop is empty or
	 * ToggleShowDesktop just minimized everything). run_action() handles
	 * a NULL view the same way keybind dispatch does, so view-independent
	 * actions (ToggleShowDesktop, Execute, ShowMenu, ...) still work.
	 */
	struct view *view = server.active_view;

	char *saveptr = NULL;
	char *name = strtok_r(line, " \t\n", &saveptr);
	if (!name) {
		return;
	}


	/* [paper-mode] live SetPaper IPC bridge from DMS PaperModeService */
	if (strcmp(name, "SetPaper") == 0) {
		struct wlr_scene_paper_options opts = {
			.enabled = rc.paper.enabled,
			.roughness = rc.paper.roughness > 0.0f ? rc.paper.roughness : 5.0f,
			.grain = rc.paper.grain,
			.tape = rc.paper.tape,
		};
		char *kv_p;
		while ((kv_p = strtok_r(NULL, " \t\n", &saveptr))) {
			char *eq = strchr(kv_p, '=');
			if (!eq) continue;
			*eq = '\0';
			const char *val = eq + 1;
			if (strcmp(kv_p, "enabled") == 0) {
				opts.enabled = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_p, "roughness") == 0) {
				opts.roughness = strtof(val, NULL);
			} else if (strcmp(kv_p, "grain") == 0) {
				opts.grain = strtof(val, NULL);
			} else if (strcmp(kv_p, "tape") == 0) {
				opts.tape = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_p, "exclude") == 0) {
				snprintf(rc.paper.exclude, sizeof(rc.paper.exclude), "%s", val);
			}
		}
		rc.paper.enabled = opts.enabled;
		rc.paper.roughness = opts.roughness;
		rc.paper.grain = opts.grain;
		rc.paper.tape = opts.tape;
		wlr_scene_set_paper_options(server.scene, &opts);
		struct output *out;
		wl_list_for_each(out, &server.outputs, link) {
			if (out->scene_output) {
				wlr_damage_ring_add_whole(&out->scene_output->damage_ring);
				wlr_output_schedule_frame(out->wlr_output);
			}
		}
		return;
	}
	if (strcmp(name, "ForceClose") == 0) {
		if (view) {
			pid_t pid = view->impl && view->impl->get_pid
				? view->impl->get_pid(view) : -1;
			if (pid <= 0 || pid == getpid() || kill(pid, SIGKILL) != 0) {
				view_close(view);
			}
		}
		return;
	}
	if (strcmp(name, "ToggleLockSnapLeft") == 0) {
		if (view) {
			lock_snap_toggle(view, LAB_EDGE_LEFT);
		}
		return;
	}
	if (strcmp(name, "ToggleLockSnapRight") == 0) {
		if (view) {
			lock_snap_toggle(view, LAB_EDGE_RIGHT);
		}
		return;
	}

	/* [rain-glass] live SetRain IPC bridge from DMS RainGlassService */
	if (strcmp(name, "SetRain") == 0) {
		struct wlr_scene_rain_options opts = {
			.enabled = rc.rain.enabled,
			.animate = rc.rain.animate,
			.intensity = rc.rain.intensity > 0.0f ? rc.rain.intensity : 0.85f,
			.drop_size = rc.rain.drop_size > 0.0f ? rc.rain.drop_size : 13.0f,
			.drop_speed = rc.rain.drop_speed > 0.0f ? rc.rain.drop_speed : 1.0f,
			.blur_strength = rc.rain.blur_strength > 0.0f ? rc.rain.blur_strength : 0.58f,
			.outdoor_rain = rc.rain.outdoor_rain,
			.wind_angle = rc.rain.wind_angle,
		};
		char *kv_r;
		while ((kv_r = strtok_r(NULL, " \t\n", &saveptr))) {
			char *eq = strchr(kv_r, '=');
			if (!eq) continue;
			*eq = '\0';
			const char *val = eq + 1;
			if (strcmp(kv_r, "enabled") == 0) {
				opts.enabled = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_r, "animate") == 0) {
				opts.animate = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_r, "intensity") == 0) {
				opts.intensity = strtof(val, NULL);
			} else if (strcmp(kv_r, "dropSize") == 0) {
				opts.drop_size = strtof(val, NULL);
			} else if (strcmp(kv_r, "dropSpeed") == 0) {
				opts.drop_speed = strtof(val, NULL);
			} else if (strcmp(kv_r, "blurStrength") == 0) {
				opts.blur_strength = strtof(val, NULL);
			} else if (strcmp(kv_r, "outdoorRain") == 0) {
				opts.outdoor_rain = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_r, "windAngle") == 0) {
				opts.wind_angle = strtof(val, NULL);
			}
		}
		if (opts.intensity < 0.0f) opts.intensity = 0.0f;
		if (opts.intensity > 1.0f) opts.intensity = 1.0f;
		if (opts.drop_size < 4.0f) opts.drop_size = 4.0f;
		if (opts.drop_size > 36.0f) opts.drop_size = 36.0f;
		if (opts.drop_speed < 0.0f) opts.drop_speed = 0.0f;
		if (opts.drop_speed > 5.0f) opts.drop_speed = 5.0f;
		if (opts.blur_strength < 0.0f) opts.blur_strength = 0.0f;
		if (opts.blur_strength > 1.0f) opts.blur_strength = 1.0f;
		if (opts.wind_angle < -35.0f) opts.wind_angle = -35.0f;
		if (opts.wind_angle > 35.0f) opts.wind_angle = 35.0f;

		rc.rain.enabled = opts.enabled;
		rc.rain.animate = opts.animate;
		rc.rain.intensity = opts.intensity;
		rc.rain.drop_size = opts.drop_size;
		rc.rain.drop_speed = opts.drop_speed;
		rc.rain.blur_strength = opts.blur_strength;
		rc.rain.outdoor_rain = opts.outdoor_rain;
		rc.rain.wind_angle = opts.wind_angle;

		wlr_scene_set_rain_options(server.scene, &opts);
		rain_update_timer();
		return;
	}

	/* [snow-glass] live SetSnow IPC bridge from DMS SnowGlassService */
	if (strcmp(name, "SetSnow") == 0) {
		struct wlr_scene_snow_options opts = {
			.enabled = rc.snow.enabled,
			.animate = rc.snow.animate,
			.intensity = rc.snow.intensity > 0.0f ? rc.snow.intensity : 0.75f,
			.flake_size = rc.snow.flake_size > 0.0f ? rc.snow.flake_size : 6.0f,
			.fall_speed = rc.snow.fall_speed > 0.0f ? rc.snow.fall_speed : 1.0f,
			.frost_strength = rc.snow.frost_strength > 0.0f ? rc.snow.frost_strength : 0.65f,
			.snow_cap = rc.snow.snow_cap,
			.snow_cap_height = rc.snow.snow_cap_height > 0.0f ? rc.snow.snow_cap_height : 8.0f,
			.outdoor_snow = rc.snow.outdoor_snow,
			.wind_angle = rc.snow.wind_angle,
		};
		char *kv_s;
		while ((kv_s = strtok_r(NULL, " \t\n", &saveptr))) {
			char *eq = strchr(kv_s, '=');
			if (!eq) continue;
			*eq = '\0';
			const char *val = eq + 1;
			if (strcmp(kv_s, "enabled") == 0) {
				opts.enabled = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_s, "animate") == 0) {
				opts.animate = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_s, "intensity") == 0) {
				opts.intensity = strtof(val, NULL);
			} else if (strcmp(kv_s, "flakeSize") == 0) {
				opts.flake_size = strtof(val, NULL);
			} else if (strcmp(kv_s, "fallSpeed") == 0) {
				opts.fall_speed = strtof(val, NULL);
			} else if (strcmp(kv_s, "frostStrength") == 0) {
				opts.frost_strength = strtof(val, NULL);
			} else if (strcmp(kv_s, "snowCap") == 0) {
				opts.snow_cap = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_s, "snowCapHeight") == 0) {
				opts.snow_cap_height = strtof(val, NULL);
			} else if (strcmp(kv_s, "outdoorSnow") == 0) {
				opts.outdoor_snow = (strcmp(val, "yes") == 0 || strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
			} else if (strcmp(kv_s, "windAngle") == 0) {
				opts.wind_angle = strtof(val, NULL);
			}
		}
		if (opts.intensity < 0.0f) opts.intensity = 0.0f;
		if (opts.intensity > 1.0f) opts.intensity = 1.0f;
		if (opts.flake_size < 2.0f) opts.flake_size = 2.0f;
		if (opts.flake_size > 16.0f) opts.flake_size = 16.0f;
		if (opts.fall_speed < 0.0f) opts.fall_speed = 0.0f;
		if (opts.fall_speed > 3.0f) opts.fall_speed = 3.0f;
		if (opts.frost_strength < 0.0f) opts.frost_strength = 0.0f;
		if (opts.frost_strength > 1.0f) opts.frost_strength = 1.0f;
		if (opts.snow_cap_height < 2.0f) opts.snow_cap_height = 2.0f;
		if (opts.snow_cap_height > 20.0f) opts.snow_cap_height = 20.0f;
		if (opts.wind_angle < -35.0f) opts.wind_angle = -35.0f;
		if (opts.wind_angle > 35.0f) opts.wind_angle = 35.0f;

		rc.snow.enabled = opts.enabled;
		rc.snow.animate = opts.animate;
		rc.snow.intensity = opts.intensity;
		rc.snow.flake_size = opts.flake_size;
		rc.snow.fall_speed = opts.fall_speed;
		rc.snow.frost_strength = opts.frost_strength;
		rc.snow.snow_cap = opts.snow_cap;
		rc.snow.snow_cap_height = opts.snow_cap_height;
		rc.snow.outdoor_snow = opts.outdoor_snow;
		rc.snow.wind_angle = opts.wind_angle;

		wlr_scene_set_snow_options(server.scene, &opts);
		snow_update_timer();
		return;
	}
	struct action *action = action_create(name);
	if (!action) {
		wlr_log(WLR_ERROR, "action-ipc: unknown action '%s'", name);
		return;
	}

	char *kv;
	while ((kv = strtok_r(NULL, " \t\n", &saveptr))) {
		char *eq = strchr(kv, '=');
		if (!eq) {
			continue;
		}
		*eq = '\0';
		action_arg_add_str(action, kv, eq + 1);
	}

	struct wl_list actions;
	wl_list_init(&actions);
	wl_list_insert(&actions, &action->link);
	actions_run(view, &actions, /*cursor_ctx*/ NULL);
	wl_list_remove(&action->link);
	action_free(action);
}

static int
set_nonblocking_cloexec(int fd)
{
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		return -1;
	}
	flags = fcntl(fd, F_GETFD, 0);
	if (flags < 0 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
		return -1;
	}
	return 0;
}

static void
client_destroy(struct action_ipc_client *client)
{
	if (client->io_source) {
		wl_event_source_remove(client->io_source);
	}
	if (client->timeout_source) {
		wl_event_source_remove(client->timeout_source);
	}
	if (!wl_list_empty(&client->link)) {
		wl_list_remove(&client->link);
		client_count--;
	}
	close(client->fd);
	free(client->response);
	free(client);
}

static bool
client_queue_response(struct action_ipc_client *client, const char *response,
		size_t length)
{
	client->response = malloc(length);
	if (!client->response) {
		client_destroy(client);
		return false;
	}
	memcpy(client->response, response, length);
	client->response_length = length;
	client->response_offset = 0;
	if (wl_event_source_fd_update(client->io_source, WL_EVENT_WRITABLE) < 0) {
		client_destroy(client);
		return false;
	}
	return true;
}

/*
 * Overview bridge (local patch): state dump + per-window move/activate.
 *
 * Used by ~/.local/bin/aorus-labwc-overview-state and
 * ~/.local/bin/aorus-labwc-overview-activate (DMS overview in labwc session).
 *   ?state              -> JSON {focusedOutput, workspaces[{index,name,active,windows[]}]}
 *   ?activate <id>      -> focus window (switch workspace if needed)
 *   ?move <id> <index>  -> move window to workspace (without switching to it)
 */
struct json_buf {
	char *data;
	size_t length;
	size_t capacity;
	bool failed;
};

static bool
jb_reserve(struct json_buf *b, size_t extra)
{
	if (b->failed) {
		return false;
	}
	size_t need = b->length + extra + 1;
	if (need <= b->capacity) {
		return true;
	}
	size_t capacity = b->capacity ? b->capacity : 8192;
	while (capacity < need) {
		capacity *= 2;
	}
	char *data = realloc(b->data, capacity);
	if (!data) {
		b->failed = true;
		return false;
	}
	b->data = data;
	b->capacity = capacity;
	return true;
}

static void
jb_write(struct json_buf *b, const char *text, size_t length)
{
	if (!jb_reserve(b, length)) {
		return;
	}
	memcpy(b->data + b->length, text, length);
	b->length += length;
	b->data[b->length] = '\0';
}

static void
jb_puts(struct json_buf *b, const char *text)
{
	jb_write(b, text, strlen(text));
}

static void
jb_printf(struct json_buf *b, const char *fmt, ...)
{
	char stack[256];
	va_list args;
	va_start(args, fmt);
	int length = vsnprintf(stack, sizeof(stack), fmt, args);
	va_end(args);
	if (length < 0) {
		b->failed = true;
		return;
	}
	if ((size_t)length < sizeof(stack)) {
		jb_write(b, stack, (size_t)length);
		return;
	}
	if (!jb_reserve(b, (size_t)length)) {
		return;
	}
	va_start(args, fmt);
	vsnprintf(b->data + b->length, b->capacity - b->length, fmt, args);
	va_end(args);
	b->length += (size_t)length;
	b->data[b->length] = '\0';
}

static void
jb_string(struct json_buf *b, const char *text)
{
	if (!text) {
		text = "";
	}
	jb_puts(b, "\"");
	for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
		switch (*p) {
		case '"':
			jb_puts(b, "\\\"");
			break;
		case '\\':
			jb_puts(b, "\\\\");
			break;
		case '\n':
			jb_puts(b, "\\n");
			break;
		case '\r':
			jb_puts(b, "\\r");
			break;
		case '\t':
			jb_puts(b, "\\t");
			break;
		default:
			if (*p < 0x20) {
				jb_printf(b, "\\u%04x", *p);
			} else {
				jb_write(b, (const char *)p, 1);
			}
			break;
		}
	}
	jb_puts(b, "\"");
}

static const char *
view_output_name(struct view *view)
{
	if (view->output && view->output->wlr_output) {
		return view->output->wlr_output->name;
	}
	return "";
}

static void
append_view_json(struct json_buf *b, struct view *view)
{
	const char *identifier = foreign_toplevel_identifier(view->foreign_toplevel);
	pid_t pid = view->impl && view->impl->get_pid ? view->impl->get_pid(view) : -1;
	jb_puts(b, "{\"id\":");
	jb_printf(b, "\"%lu\"", (unsigned long)view);
	jb_puts(b, ",\"identifier\":");
	jb_string(b, identifier ? identifier : "");
	jb_puts(b, ",\"title\":");
	jb_string(b, view->title);
	jb_puts(b, ",\"appId\":");
	jb_string(b, view->app_id);
	jb_puts(b, ",\"output\":");
	jb_string(b, view_output_name(view));
	jb_printf(b, ",\"pid\":%d", (int)pid);
	jb_printf(b, ",\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d",
		view->current.x, view->current.y,
		view->current.width, view->current.height);
	jb_printf(b, ",\"focused\":%s",
		view == server.active_view ? "true" : "false");
	jb_printf(b, ",\"minimized\":%s",
		view->minimized ? "true" : "false");
	jb_printf(b, ",\"omnipresent\":%s}",
		view->visible_on_all_workspaces ? "true" : "false");
}

static bool
build_state_json(struct json_buf *b)
{
	struct output *focused = NULL;
	if (server.active_view && server.active_view->output) {
		focused = server.active_view->output;
	} else {
		struct output *output;
		wl_list_for_each(output, &server.outputs, link) {
			focused = output;
			break;
		}
	}
	jb_puts(b, "{\"focusedOutput\":");
	jb_string(b, focused && focused->wlr_output
		? focused->wlr_output->name : "");
	jb_puts(b, ",\"workspaces\":[");

	int index = 0;
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		index++;
		if (index > 1) {
			jb_puts(b, ",");
		}
		jb_printf(b, "{\"index\":%d,\"name\":", index);
		jb_string(b, workspace->name ? workspace->name : "");
		jb_printf(b, ",\"active\":%s,\"windows\":[",
			workspace == server.workspaces.current ? "true" : "false");
		int count = 0;
		struct view *view;
		wl_list_for_each(view, &server.views, link) {
			if (!view->mapped) {
				continue;
			}
			if (!view->visible_on_all_workspaces
					&& view->workspace != workspace) {
				continue;
			}
			if (count++) {
				jb_puts(b, ",");
			}
			append_view_json(b, view);
		}
		jb_puts(b, "]}");
	}
	jb_puts(b, "]}\n");
	return !b->failed;
}

static struct view *
view_from_id(unsigned long id)
{
	struct view *view;
	wl_list_for_each(view, &server.views, link) {
		if ((unsigned long)view == id) {
			return view;
		}
	}
	return NULL;
}

static struct workspace *
workspace_from_index(int index)
{
	if (index < 1) {
		return NULL;
	}
	int current = 0;
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		if (++current == index) {
			return workspace;
		}
	}
	return NULL;
}

static bool
handle_request(struct action_ipc_client *client)
{
	char *request = client->request;
	if (strncmp(request, "?blur", 5) == 0) {
		const char *query = request + 5;
		while (*query == ' ') {
			query++;
		}
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: bad blur request\n";
		if (*query == '\0' || *query == '\n' || !blur_apply_query(query)) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?anim", 5) == 0 && (request[5] == ' ' || request[5] == '\0')) {
		const char *query = request + 5;
		while (*query == ' ') {
			query++;
		}
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: bad anim request\n";
		if (*query == '\0' || *query == '\n' || !animation_apply_query(query)) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?dock-icons", 11) == 0 && (request[11] == ' ' || request[11] == '\0')) {
		const char *payload = request + 11;
		while (*payload == ' ') {
			payload++;
		}
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: bad dock-icons request\n";
		if (!animation_set_dock_icons(payload)) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?launch-busy", 12) == 0
			&& (request[12] == ' ' || request[12] == '\0')) {
		const char *arg = request + 12;
		while (*arg == ' ') {
			arg++;
		}
		static const char ok_response[] = "ok\n";
		if (strcmp(arg, "clear") == 0) {
			cursor_clear_launch_busy();
		} else {
			uint32_t timeout_ms = 0;
			if (*arg != '\0') {
				unsigned long parsed = strtoul(arg, NULL, 10);
				timeout_ms = (uint32_t)parsed;
			}
			cursor_set_launch_busy(timeout_ms);
		}
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?cursor", 7) == 0) {
		struct wlr_cursor *cursor = server.seat.cursor;
		char response[64];
		int length = snprintf(response, sizeof(response), "%d %d\n",
			(int)cursor->x, (int)cursor->y);
		return length > 0 && client_queue_response(client, response,
			(size_t)length);
	}
	if (strncmp(request, "?actions", 8) == 0) {
		static const char response[] = "showdesktop\n";
		return client_queue_response(client, response, sizeof(response) - 1);
	}
	if (strncmp(request, "?shortcuts-inhibited", 20) == 0) {
		/*
		 * For helpers which read keys from evdev and thus can't see
		 * that keybinds are currently left to the focused surface
		 * (VM, remote desktop, Lan Mouse, ToggleKeybinds).
		 */
		bool inhibited = shortcuts_inhibit_is_active()
			|| (server.active_view && server.active_view->inhibits_keybinds);
		return client_queue_response(client, inhibited ? "1\n" : "0\n", 2);
	}
	if (strncmp(request, "?active-window", 14) == 0) {
		struct view *view = server.active_view;
		char response[192];
		if (!view) {
			static const char empty[] =
				"{\"id\":\"\",\"alwaysOnTop\":false,\"lockSnap\":\"none\"}\n";
			return client_queue_response(client, empty, sizeof(empty) - 1);
		}
		enum lab_edge lock_edge = lock_snap_get_edge(view);
		const char *lock_str = lock_edge == LAB_EDGE_LEFT ? "left"
			: (lock_edge == LAB_EDGE_RIGHT ? "right" : "none");
		int length = snprintf(response, sizeof(response),
			"{\"id\":\"%lu\",\"alwaysOnTop\":%s,\"lockSnap\":\"%s\"}\n",
			(unsigned long)view,
			view->layer == VIEW_LAYER_ALWAYS_ON_TOP ? "true" : "false",
			lock_str);
		return length > 0 && (size_t)length < sizeof(response)
			&& client_queue_response(client, response, (size_t)length);
	}
	if (strncmp(request, "?state", 6) == 0) {
		struct json_buf buffer = {0};
		bool ok = build_state_json(&buffer);
		if (!ok || !buffer.data) {
			free(buffer.data);
			static const char response[] = "{\"error\":\"state unavailable\"}\n";
			return client_queue_response(client, response,
				sizeof(response) - 1);
		}
		ok = client_queue_response(client, buffer.data, buffer.length);
		free(buffer.data);
		return ok;
	}
	if (strncmp(request, "?activate ", 10) == 0) {
		unsigned long id = strtoul(request + 10, NULL, 10);
		struct view *view = view_from_id(id);
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: no such window\n";
		if (!view) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		desktop_focus_view(view, /*raise*/ true);
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?close ", 7) == 0) {
		unsigned long id = strtoul(request + 7, NULL, 10);
		struct view *view = view_from_id(id);
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: no such window\n";
		if (!view) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		view_close(view);
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?kill ", 6) == 0) {
		unsigned long id = strtoul(request + 6, NULL, 10);
		struct view *view = view_from_id(id);
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: no such window\n";
		if (!view) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		pid_t pid = view->impl && view->impl->get_pid
			? view->impl->get_pid(view) : -1;
		if (pid <= 0 || pid == getpid() || kill(pid, SIGKILL) != 0) {
			view_close(view);
		}
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	if (strncmp(request, "?move ", 6) == 0) {
		unsigned long id = 0;
		int index = 0;
		static const char ok_response[] = "ok\n";
		static const char error_response[] = "error: bad request\n";
		if (sscanf(request + 6, "%lu %d", &id, &index) != 2) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		struct view *view = view_from_id(id);
		struct workspace *workspace = workspace_from_index(index);
		if (!view || !workspace) {
			return client_queue_response(client, error_response,
				sizeof(error_response) - 1);
		}
		view_move_to_workspace(view, workspace);
		return client_queue_response(client, ok_response,
			sizeof(ok_response) - 1);
	}
	run_action_line(request);
	client_destroy(client);
	return false;
}

static bool
client_read_request(struct action_ipc_client *client)
{
	for (;;) {
		if (client->request_length >= sizeof(client->request) - 1) {
			client_destroy(client);
			return false;
		}
		ssize_t length = recv(client->fd,
			client->request + client->request_length,
			sizeof(client->request) - client->request_length - 1, 0);
		if (length > 0) {
			size_t old_length = client->request_length;
			client->request_length += (size_t)length;
			char *newline = memchr(client->request + old_length, '\n',
				(size_t)length);
			if (newline) {
				*newline = '\0';
				if (newline > client->request && newline[-1] == '\r') {
					newline[-1] = '\0';
				}
				return handle_request(client);
			}
			continue;
		}
		if (length == 0) {
			client->request[client->request_length] = '\0';
			if (client->request_length == 0) {
				client_destroy(client);
				return false;
			}
			return handle_request(client);
		}
		if (errno == EINTR) {
			continue;
		}
		if (errno == EAGAIN) {
			return true;
		}
		client_destroy(client);
		return false;
	}
}

static int
handle_client_io(int fd, uint32_t mask, void *data)
{
	struct action_ipc_client *client = data;
	if (fd != client->fd || (mask & WL_EVENT_ERROR)) {
		client_destroy(client);
		return 0;
	}
	if ((mask & WL_EVENT_READABLE) && !client_read_request(client)) {
		return 0;
	}
	if (mask & WL_EVENT_WRITABLE) {
		while (client->response_offset < client->response_length) {
			ssize_t length = send(client->fd,
				client->response + client->response_offset,
				client->response_length - client->response_offset,
				MSG_NOSIGNAL);
			if (length > 0) {
				client->response_offset += (size_t)length;
				continue;
			}
			if (length < 0 && errno == EINTR) {
				continue;
			}
			if (length < 0 && errno == EAGAIN) {
				return 0;
			}
			client_destroy(client);
			return 0;
		}
		client_destroy(client);
		return 0;
	}
	if ((mask & WL_EVENT_HANGUP) && !client->response) {
		client_destroy(client);
	}
	return 0;
}

static int
handle_client_timeout(void *data)
{
	struct action_ipc_client *client = data;
	client->timeout_source = NULL;
	client_destroy(client);
	return 0;
}

static int
handle_accept(int fd, uint32_t mask, void *data)
{
	(void)mask;
	(void)data;

	for (;;) {
		int cfd = accept(fd, NULL, NULL);
		if (cfd < 0) {
			if (errno == EINTR) {
				continue;
			}
			if (errno != EAGAIN) {
				wlr_log_errno(WLR_ERROR, "action-ipc: accept() failed");
			}
			return 0;
		}
		if (set_nonblocking_cloexec(cfd) < 0) {
			close(cfd);
			continue;
		}
		if (client_count >= ACTION_IPC_MAX_CLIENTS) {
			close(cfd);
			continue;
		}

		struct action_ipc_client *client = calloc(1, sizeof(*client));
		if (!client) {
			close(cfd);
			continue;
		}
		wl_list_init(&client->link);
		client->fd = cfd;
		client->io_source = wl_event_loop_add_fd(server.wl_event_loop,
			cfd, WL_EVENT_READABLE, handle_client_io, client);
		client->timeout_source = wl_event_loop_add_timer(server.wl_event_loop,
			handle_client_timeout, client);
		if (!client->io_source || !client->timeout_source) {
			client_destroy(client);
			continue;
		}
		wl_event_source_timer_update(client->timeout_source,
			ACTION_IPC_CLIENT_TIMEOUT_MS);
		wl_list_insert(&clients, &client->link);
		client_count++;
	}
}

void
action_ipc_init(void)
{
	wl_list_init(&clients);
	client_count = 0;
	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	if (!runtime_dir || !*runtime_dir) {
		runtime_dir = "/tmp";
	}

	int path_length = snprintf(sock_path, sizeof(sock_path),
		"%s/labwc-action.sock", runtime_dir);
	if (path_length < 0 || (size_t)path_length >= sizeof(sock_path)) {
		wlr_log(WLR_ERROR, "action-ipc: runtime socket path is too long");
		return;
	}

	unlink(sock_path);
	sock_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (sock_fd < 0) {
		wlr_log_errno(WLR_ERROR, "action-ipc: socket() failed");
		return;
	}

	struct sockaddr_un addr = {0};
	addr.sun_family = AF_UNIX;
	strcpy(addr.sun_path, sock_path);

	if (bind(sock_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		wlr_log_errno(WLR_ERROR, "action-ipc: bind(%s) failed",
			sock_path);
		close(sock_fd);
		sock_fd = -1;
		return;
	}
	if (listen(sock_fd, 16) < 0) {
		wlr_log_errno(WLR_ERROR, "action-ipc: listen() failed");
		close(sock_fd);
		sock_fd = -1;
		return;
	}

	sock_source = wl_event_loop_add_fd(server.wl_event_loop, sock_fd,
		WL_EVENT_READABLE, handle_accept, NULL);
	if (!sock_source) {
		wlr_log(WLR_ERROR, "action-ipc: failed to add event source");
		close(sock_fd);
		unlink(sock_path);
		sock_fd = -1;
		return;
	}

	wlr_log(WLR_INFO, "action-ipc: listening on %s", sock_path);
}
