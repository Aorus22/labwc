// SPDX-License-Identifier: GPL-2.0-only
/*
 * Socket for external programs: one request line per connection, answered with
 * "ok", "error: <reason>" or one line of data. "?subscribe" keeps the connection
 * open and sends a line whenever the window state changes.
 */
#define _GNU_SOURCE /* accept4() */
#include "action-ipc.h"
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include "action.h"
#include "animation.h"
#include "blur.h"
#include "common/buf.h"
#include "common/macros.h"
#include "common/mem.h"
#include "common/string-helpers.h"
#include "foreign-toplevel/foreign.h"
#include "input/cursor.h"
#include "labwc.h"
#include "lock-snap.h"
#include "output.h"
#include "scene-effects.h"
#include "shortcuts-inhibit.h"
#include "view.h"
#include "workspaces.h"
#include "xwayland.h"

#define MAX_REQUEST 8192
#define MAX_CLIENTS 32
#define REQUEST_TIMEOUT_MS 5000
#define STATE_DELAY_MS 30
#define TITLE_DELAY_MS 500

struct client {
	struct wl_list link; /* clients */
	int fd;
	struct wl_event_source *io_source;
	struct wl_event_source *timeout_source; /* NULL for subscribers */
	char request[MAX_REQUEST];
	size_t request_len;
	struct buf output;
	int output_sent;
	bool subscribed;
	bool outdated; /* state changed while output was still being sent */
};

static int listen_fd = -1;
static char socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static struct wl_event_source *listen_source;
static struct wl_list clients = { &clients, &clients };
static int nr_subscribers;

/* The state that subscribers have, or get as soon as they read */
static struct buf sent_state = { .data = "" };
static struct wl_event_source *state_timer;
static int state_timer_delay; /* 0 when not armed */

static void
add_json_string(struct buf *buf, const char *text)
{
	buf_add_char(buf, '"');
	for (const char *p = text ? text : ""; *p; p++) {
		unsigned char c = *p;
		if (c == '"' || c == '\\') {
			buf_add_char(buf, '\\');
			buf_add_char(buf, c);
		} else if (c < 0x20) {
			buf_add_fmt(buf, "\\u%04x", c);
		} else {
			buf_add_char(buf, c);
		}
	}
	buf_add_char(buf, '"');
}

static const char *
json_bool(bool value)
{
	return value ? "true" : "false";
}

static pid_t
view_pid(struct view *view)
{
	return view->impl->get_pid ? view->impl->get_pid(view) : -1;
}

static void
add_view(struct buf *buf, struct view *view)
{
	struct output *output = view->output;
	buf_add_fmt(buf, "{\"id\":\"%lu\",\"identifier\":", (unsigned long)view);
	add_json_string(buf, foreign_toplevel_identifier(view->foreign_toplevel));
	buf_add(buf, ",\"title\":");
	add_json_string(buf, view->title);
	buf_add(buf, ",\"appId\":");
	add_json_string(buf, view->app_id);
	buf_add(buf, ",\"output\":");
	add_json_string(buf, output && output->wlr_output
		? output->wlr_output->name : "");
	buf_add_fmt(buf, ",\"pid\":%d", (int)view_pid(view));
	buf_add_fmt(buf, ",\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d",
		view->current.x, view->current.y,
		view->current.width, view->current.height);
	buf_add_fmt(buf, ",\"focused\":%s,\"minimized\":%s,\"omnipresent\":%s}",
		json_bool(view == server.active_view),
		json_bool(view->minimized),
		json_bool(view->visible_on_all_workspaces));
}

static struct output *
focused_output(void)
{
	if (server.active_view && server.active_view->output) {
		return server.active_view->output;
	}
	if (wl_list_empty(&server.outputs)) {
		return NULL;
	}
	struct output *first = wl_container_of(server.outputs.next, first, link);
	return first;
}

static void
add_state(struct buf *buf)
{
	struct output *focused = focused_output();
	buf_add(buf, "{\"focusedOutput\":");
	add_json_string(buf, focused && focused->wlr_output
		? focused->wlr_output->name : "");
	buf_add(buf, ",\"workspaces\":[");

	int index = 0;
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		buf_add_fmt(buf, "%s{\"index\":%d,\"name\":", index ? "," : "",
			index + 1);
		index++;
		add_json_string(buf, workspace->name);
		buf_add_fmt(buf, ",\"active\":%s,\"windows\":[",
			json_bool(workspace == server.workspaces.current));
		const char *separator = "";
		struct view *view;
		wl_list_for_each(view, &server.views, link) {
			if (view->mapped && (view->workspace == workspace
					|| view->visible_on_all_workspaces)) {
				buf_add(buf, separator);
				add_view(buf, view);
				separator = ",";
			}
		}
		buf_add(buf, "]}");
	}
	buf_add(buf, "]}\n");
}

/* ------------------------------------------------------------------ */
/* Commands */

static struct view *
view_from_id(const char *text)
{
	unsigned long id = strtoul(text, NULL, 10);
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
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		if (--index == 0) {
			return workspace;
		}
	}
	return NULL;
}

static void
kill_view(struct view *view)
{
	pid_t pid = view_pid(view);
	if (pid <= 0 || pid == getpid() || xwayland_is_server_pid(pid)
			|| kill(pid, SIGKILL) != 0) {
		view_close(view);
	}
}

static const char *
cmd_state(char *args, struct buf *reply)
{
	add_state(reply);
	return NULL;
}

static const char *
cmd_active_window(char *args, struct buf *reply)
{
	struct view *view = server.active_view;
	enum lab_edge edge = view ? lock_snap_get_edge(view) : LAB_EDGE_NONE;
	buf_add(reply, "{\"id\":\"");
	if (view) {
		buf_add_fmt(reply, "%lu", (unsigned long)view);
	}
	buf_add_fmt(reply, "\",\"alwaysOnTop\":%s,\"lockSnap\":\"%s\"}\n",
		json_bool(view && view->layer == VIEW_LAYER_ALWAYS_ON_TOP),
		edge == LAB_EDGE_LEFT ? "left"
			: edge == LAB_EDGE_RIGHT ? "right" : "none");
	return NULL;
}

static const char *
cmd_cursor(char *args, struct buf *reply)
{
	buf_add_fmt(reply, "%d %d\n", (int)server.seat.cursor->x,
		(int)server.seat.cursor->y);
	return NULL;
}

static const char *
cmd_actions(char *args, struct buf *reply)
{
	buf_add(reply, "showdesktop\n");
	return NULL;
}

/*
 * For helpers which read keys from evdev and thus can't see that keybinds are
 * currently left to the focused surface (VM, remote desktop, ToggleKeybinds).
 */
static const char *
cmd_shortcuts_inhibited(char *args, struct buf *reply)
{
	bool inhibited = shortcuts_inhibit_is_active()
		|| (server.active_view && server.active_view->inhibits_keybinds);
	buf_add(reply, inhibited ? "1\n" : "0\n");
	return NULL;
}

static const char *
cmd_blur(char *args, struct buf *reply)
{
	return *args && blur_apply_query(args) ? NULL : "bad blur request";
}

static const char *
cmd_anim(char *args, struct buf *reply)
{
	return *args && animation_apply_query(args) ? NULL : "bad anim request";
}

static const char *
cmd_dock_icons(char *args, struct buf *reply)
{
	return animation_set_dock_icons(args) ? NULL : "bad dock-icons request";
}

static const char *
cmd_launch_busy(char *args, struct buf *reply)
{
	if (!strcmp(args, "clear")) {
		cursor_clear_launch_busy();
	} else {
		cursor_set_launch_busy((uint32_t)strtoul(args, NULL, 10));
	}
	return NULL;
}

static const char *
cmd_activate(char *args, struct buf *reply)
{
	struct view *view = view_from_id(args);
	if (!view) {
		return "no such window";
	}
	desktop_focus_view(view, /*raise*/ true);
	return NULL;
}

static const char *
cmd_close(char *args, struct buf *reply)
{
	struct view *view = view_from_id(args);
	if (!view) {
		return "no such window";
	}
	view_close(view);
	return NULL;
}

static const char *
cmd_kill(char *args, struct buf *reply)
{
	struct view *view = view_from_id(args);
	if (!view) {
		return "no such window";
	}
	kill_view(view);
	return NULL;
}

static const char *
cmd_move(char *args, struct buf *reply)
{
	int index = 0;
	if (sscanf(args, "%*u %d", &index) != 1) {
		return "bad request";
	}
	struct view *view = view_from_id(args);
	struct workspace *workspace = workspace_from_index(index);
	if (!view || !workspace) {
		return "no such window or workspace";
	}
	view_move_to_workspace(view, workspace);
	return NULL;
}

static const char *
cmd_force_close(char *args, struct buf *reply)
{
	if (server.active_view) {
		kill_view(server.active_view);
	}
	return NULL;
}

static const char *
cmd_toggle_lock_snap_left(char *args, struct buf *reply)
{
	lock_snap_toggle(server.active_view, LAB_EDGE_LEFT);
	return NULL;
}

static const char *
cmd_toggle_lock_snap_right(char *args, struct buf *reply)
{
	lock_snap_toggle(server.active_view, LAB_EDGE_RIGHT);
	return NULL;
}

static const char *
cmd_set_paper(char *args, struct buf *reply)
{
	return scene_effects_set_paper(args);
}

static const char *
cmd_set_rain(char *args, struct buf *reply)
{
	return scene_effects_set_rain(args);
}

static const char *
cmd_set_snow(char *args, struct buf *reply)
{
	return scene_effects_set_snow(args);
}

/*
 * Each returns NULL or an error message. A command that answers with data adds
 * it to reply, otherwise the reply is "ok".
 */
static const struct command {
	const char *name;
	const char *(*run)(char *args, struct buf *reply);
} commands[] = {
	{ "?state", cmd_state },
	{ "?active-window", cmd_active_window },
	{ "?cursor", cmd_cursor },
	{ "?actions", cmd_actions },
	{ "?shortcuts-inhibited", cmd_shortcuts_inhibited },
	{ "?activate", cmd_activate },
	{ "?close", cmd_close },
	{ "?kill", cmd_kill },
	{ "?move", cmd_move },
	{ "?blur", cmd_blur },
	{ "?anim", cmd_anim },
	{ "?dock-icons", cmd_dock_icons },
	{ "?launch-busy", cmd_launch_busy },
	{ "SetPaper", cmd_set_paper },
	{ "SetRain", cmd_set_rain },
	{ "SetSnow", cmd_set_snow },
	{ "ForceClose", cmd_force_close },
	{ "ToggleLockSnapLeft", cmd_toggle_lock_snap_left },
	{ "ToggleLockSnapRight", cmd_toggle_lock_snap_right },
};

/* Any rc.xml action by name, on the active window if there is one */
static const char *
run_action(const char *name, char *args)
{
	if (!action_exists(name)) {
		return "unknown command";
	}
	struct action *action = action_create(name);
	if (!action) {
		return NULL; /* the action "None" */
	}
	char *saveptr = NULL;
	for (char *arg = strtok_r(args, " \t", &saveptr); arg;
			arg = strtok_r(NULL, " \t", &saveptr)) {
		char *value = strchr(arg, '=');
		if (value) {
			*value++ = '\0';
			action_arg_add_str(action, arg, value);
		}
	}

	bool valid = action_is_valid(action);
	if (valid) {
		struct wl_list actions;
		wl_list_init(&actions);
		wl_list_insert(&actions, &action->link);
		actions_run(server.active_view, &actions, /*cursor_ctx*/ NULL);
		wl_list_remove(&action->link);
	}
	action_free(action);
	return valid ? NULL : "missing argument";
}

static const char *
run_command(char *name, char *args, struct buf *reply)
{
	for (size_t i = 0; i < ARRAY_SIZE(commands); i++) {
		if (!strcmp(commands[i].name, name)) {
			return commands[i].run(args, reply);
		}
	}
	return *name == '?' ? "unknown command" : run_action(name, args);
}

/* ------------------------------------------------------------------ */
/* Connections. Functions returning bool return false once client is gone. */

static void
client_destroy(struct client *client)
{
	if (client->subscribed) {
		nr_subscribers--;
	}
	if (client->io_source) {
		wl_event_source_remove(client->io_source);
	}
	if (client->timeout_source) {
		wl_event_source_remove(client->timeout_source);
	}
	wl_list_remove(&client->link);
	close(client->fd);
	buf_reset(&client->output);
	free(client);
}

/* Output replaces what was there, so call it only when nothing is unsent */
static void
client_send(struct client *client, const char *text)
{
	buf_clear(&client->output);
	buf_add(&client->output, text);
	client->output_sent = 0;
	client->outdated = false;
	wl_event_source_fd_update(client->io_source, WL_EVENT_WRITABLE
		| (client->subscribed ? WL_EVENT_READABLE : 0));
}

static bool
client_write(struct client *client)
{
	while (client->output_sent < client->output.len) {
		ssize_t len = send(client->fd,
			client->output.data + client->output_sent,
			client->output.len - client->output_sent, MSG_NOSIGNAL);
		if (len > 0) {
			client->output_sent += len;
		} else if (len < 0 && errno == EAGAIN) {
			return true;
		} else if (len == 0 || errno != EINTR) {
			client_destroy(client);
			return false;
		}
	}
	if (!client->subscribed) {
		client_destroy(client);
		return false;
	}
	if (client->outdated) {
		client_send(client, sent_state.data);
	} else {
		buf_clear(&client->output);
		wl_event_source_fd_update(client->io_source, WL_EVENT_READABLE);
	}
	return true;
}

static void
publish_state(void)
{
	struct buf state = BUF_INIT;
	add_state(&state);
	if (!strcmp(state.data, sent_state.data)) {
		buf_reset(&state);
		return;
	}
	buf_move(&sent_state, &state);

	struct client *client;
	wl_list_for_each(client, &clients, link) {
		if (!client->subscribed) {
			continue;
		}
		if (client->output.len) {
			client->outdated = true;
		} else {
			client_send(client, sent_state.data);
		}
	}
}

static int
handle_state_timer(void *data)
{
	state_timer_delay = 0;
	publish_state();
	return 0;
}

static void
schedule_state(int delay)
{
	if (!nr_subscribers || (state_timer_delay && state_timer_delay <= delay)) {
		return;
	}
	state_timer_delay = delay;
	wl_event_source_timer_update(state_timer, delay);
}

void
action_ipc_state_changed(void)
{
	schedule_state(STATE_DELAY_MS);
}

void
action_ipc_title_changed(void)
{
	schedule_state(TITLE_DELAY_MS);
}

static void
client_subscribe(struct client *client)
{
	publish_state();
	client->subscribed = true;
	nr_subscribers++;
	wl_event_source_remove(client->timeout_source);
	client->timeout_source = NULL;
	client_send(client, sent_state.data);
}

static void
client_handle_request(struct client *client)
{
	char *name = string_strip(client->request);
	char *args = name + strcspn(name, " \t");
	if (*args) {
		*args++ = '\0';
		args += strspn(args, " \t");
	}
	if (!strcmp(name, "?subscribe")) {
		client_subscribe(client);
		return;
	}

	struct buf reply = BUF_INIT;
	const char *error = run_command(name, args, &reply);
	if (error) {
		wlr_log(WLR_ERROR, "action-ipc: %s: %s", name, error);
		buf_clear(&reply);
		buf_add_fmt(&reply, "error: %s\n", error);
	} else if (!reply.len) {
		buf_add(&reply, "ok\n");
	}
	client_send(client, reply.data);
	buf_reset(&reply);
}

static bool
client_read(struct client *client)
{
	for (;;) {
		size_t space = sizeof(client->request) - 1 - client->request_len;
		char *end = client->request + client->request_len;
		ssize_t len = recv(client->fd, end, space, 0);
		if (len < 0 && errno == EINTR) {
			continue;
		}
		if (len < 0 && errno == EAGAIN) {
			return true;
		}
		if (len > 0 && client->subscribed) {
			continue; /* nothing more to ask for */
		}
		/* The end of the stream also ends a request without a newline */
		if (len < 0 || (len == 0 && (client->subscribed
				|| !space || !client->request_len))) {
			client_destroy(client);
			return false;
		}
		client->request_len += len;
		client->request[client->request_len] = '\0';
		char *newline = strchr(end, '\n');
		if (newline || len == 0) {
			if (newline) {
				*newline = '\0';
			}
			client_handle_request(client);
			return true;
		}
	}
}

static int
handle_client_io(int fd, uint32_t mask, void *data)
{
	struct client *client = data;
	if (mask & WL_EVENT_ERROR) {
		client_destroy(client);
		return 0;
	}
	if ((mask & WL_EVENT_READABLE) && !client_read(client)) {
		return 0;
	}
	if ((mask & WL_EVENT_WRITABLE) && !client_write(client)) {
		return 0;
	}
	if ((mask & WL_EVENT_HANGUP)
			&& (client->subscribed || !client->output.len)) {
		client_destroy(client);
	}
	return 0;
}

static int
handle_client_timeout(void *data)
{
	client_destroy(data);
	return 0;
}

static int
handle_connection(int fd, uint32_t mask, void *data)
{
	for (;;) {
		int client_fd = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
		if (client_fd < 0) {
			if (errno == EINTR) {
				continue;
			}
			if (errno != EAGAIN) {
				wlr_log_errno(WLR_ERROR, "action-ipc: accept() failed");
			}
			return 0;
		}
		if (wl_list_length(&clients) >= MAX_CLIENTS) {
			close(client_fd);
			continue;
		}

		struct client *client = znew(*client);
		client->fd = client_fd;
		client->output = BUF_INIT;
		client->io_source = wl_event_loop_add_fd(server.wl_event_loop,
			client_fd, WL_EVENT_READABLE, handle_client_io, client);
		client->timeout_source = wl_event_loop_add_timer(
			server.wl_event_loop, handle_client_timeout, client);
		wl_event_source_timer_update(client->timeout_source,
			REQUEST_TIMEOUT_MS);
		wl_list_insert(&clients, &client->link);
	}
}

void
action_ipc_init(void)
{
	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	int len = snprintf(addr.sun_path, sizeof(addr.sun_path),
		"%s/labwc-action.sock",
		runtime_dir && *runtime_dir ? runtime_dir : "/tmp");
	if (len < 0 || (size_t)len >= sizeof(addr.sun_path)) {
		wlr_log(WLR_ERROR, "action-ipc: runtime socket path is too long");
		return;
	}

	unlink(addr.sun_path);
	listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (listen_fd < 0
			|| bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0
			|| listen(listen_fd, 16) < 0) {
		wlr_log_errno(WLR_ERROR, "action-ipc: cannot listen on %s",
			addr.sun_path);
		if (listen_fd >= 0) {
			close(listen_fd);
			listen_fd = -1;
		}
		return;
	}
	strcpy(socket_path, addr.sun_path);

	listen_source = wl_event_loop_add_fd(server.wl_event_loop, listen_fd,
		WL_EVENT_READABLE, handle_connection, NULL);
	state_timer = wl_event_loop_add_timer(server.wl_event_loop,
		handle_state_timer, NULL);
	wlr_log(WLR_INFO, "action-ipc: listening on %s", socket_path);
}

void
action_ipc_finish(void)
{
	if (listen_fd < 0) {
		return;
	}
	struct client *client, *tmp;
	wl_list_for_each_safe(client, tmp, &clients, link) {
		client_destroy(client);
	}
	wl_event_source_remove(state_timer);
	wl_event_source_remove(listen_source);
	close(listen_fd);
	listen_fd = -1;
	unlink(socket_path);
	buf_reset(&sent_state);
}
