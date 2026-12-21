// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L
#include "session-management.h"
#include <assert.h>
#include <errno.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include "common/mem.h"
#include "labwc.h"
#include "output.h"
#include "view.h"
#include "workspaces.h"
#include "xdg-session-management-v1-protocol.h"

#define MAX_STORED_SESSIONS 100
#define MAX_STRING_LEN 4000
#define FLUSH_DELAY_MS 3000

/* ------------------------------------------------------------------ */
/* Persistent store                                                    */
/* ------------------------------------------------------------------ */

struct saved_toplevel {
	struct wlr_box geo;
	enum view_axis maximized;
	bool fullscreen;
	char *workspace; /* may be NULL */
};

static GKeyFile *store;
static char *store_path;
static bool store_dirty;
static struct wl_event_source *flush_timer;

static char *
hex_encode(const char *str)
{
	size_t len = strlen(str);
	char *out = xzalloc(len * 2 + 1);
	for (size_t i = 0; i < len; i++) {
		sprintf(out + i * 2, "%02x", (unsigned char)str[i]);
	}
	return out;
}

static char *
toplevel_key(const char *name)
{
	char *hex = hex_encode(name);
	char *key = g_strdup_printf("t.%s", hex);
	free(hex);
	return key;
}

static void
store_open(void)
{
	const char *state_home = g_get_user_state_dir();
	char *dir = g_build_filename(state_home, "labwc", NULL);
	g_mkdir_with_parents(dir, 0700);
	store_path = g_build_filename(dir, "sessions.ini", NULL);
	g_free(dir);

	store = g_key_file_new();
	GError *err = NULL;
	if (!g_key_file_load_from_file(store, store_path, G_KEY_FILE_NONE, &err)) {
		if (!g_error_matches(err, G_FILE_ERROR, G_FILE_ERROR_NOENT)) {
			wlr_log(WLR_ERROR, "cannot load %s: %s", store_path, err->message);
		}
		g_error_free(err);
	}
}

static void
store_flush(void)
{
	if (!store || !store_dirty) {
		return;
	}
	store_dirty = false;

	gsize len = 0;
	char *data = g_key_file_to_data(store, &len, NULL);
	char *tmp = g_strdup_printf("%s.tmp", store_path);
	GError *err = NULL;
	if (!g_file_set_contents(tmp, data, len, &err)) {
		wlr_log(WLR_ERROR, "cannot write %s: %s", tmp, err->message);
		g_error_free(err);
	} else if (g_rename(tmp, store_path) != 0) {
		wlr_log_errno(WLR_ERROR, "cannot rename %s", tmp);
	}
	g_free(tmp);
	g_free(data);
}

static int
handle_flush_timer(void *data)
{
	store_flush();
	return 0;
}

static void
store_schedule_flush(void)
{
	store_dirty = true;
	if (flush_timer) {
		wl_event_source_timer_update(flush_timer, FLUSH_DELAY_MS);
	}
}

static bool
store_has_session(const char *id)
{
	return g_key_file_has_group(store, id);
}

static void
store_touch(const char *id)
{
	g_key_file_set_int64(store, id, "last_used", (gint64)time(NULL));
}

/* Drop the least recently used sessions beyond MAX_STORED_SESSIONS */
static void
store_prune(void)
{
	gsize n = 0;
	char **groups = g_key_file_get_groups(store, &n);
	while (n > MAX_STORED_SESSIONS) {
		gint64 oldest = G_MAXINT64;
		const char *victim = NULL;
		for (gsize i = 0; i < n; i++) {
			if (!groups[i]) {
				continue;
			}
			gint64 t = g_key_file_get_int64(store, groups[i], "last_used", NULL);
			if (t < oldest) {
				oldest = t;
				victim = groups[i];
			}
		}
		if (!victim) {
			break;
		}
		g_key_file_remove_group(store, victim, NULL);
		for (gsize i = 0; i < n; i++) {
			if (groups[i] == victim) {
				groups[i] = NULL;
			}
		}
		n--;
	}
	g_strfreev(groups);
}

static void
saved_toplevel_finish(struct saved_toplevel *s)
{
	zfree(s->workspace);
}

static bool
store_get_toplevel(const char *id, const char *name, struct saved_toplevel *out)
{
	char *key = toplevel_key(name);
	char *value = g_key_file_get_string(store, id, key, NULL);
	g_free(key);
	if (!value) {
		return false;
	}

	/* x;y;width;height;maximized;fullscreen;workspace */
	char **parts = g_strsplit(value, ";", 7);
	bool ok = g_strv_length(parts) >= 6;
	if (ok) {
		*out = (struct saved_toplevel){
			.geo = {
				.x = atoi(parts[0]),
				.y = atoi(parts[1]),
				.width = atoi(parts[2]),
				.height = atoi(parts[3]),
			},
			.maximized = atoi(parts[4]) & VIEW_AXIS_BOTH,
			.fullscreen = atoi(parts[5]) != 0,
			.workspace = (parts[6] && *parts[6]) ? xstrdup(parts[6]) : NULL,
		};
	}
	g_strfreev(parts);
	g_free(value);
	return ok;
}

static void
store_set_toplevel(const char *id, const char *name, const struct saved_toplevel *s)
{
	char *key = toplevel_key(name);
	char *value = g_strdup_printf("%d;%d;%d;%d;%d;%d;%s",
		s->geo.x, s->geo.y, s->geo.width, s->geo.height,
		(int)s->maximized, s->fullscreen ? 1 : 0,
		s->workspace ? s->workspace : "");
	g_key_file_set_string(store, id, key, value);
	g_free(key);
	g_free(value);
	store_touch(id);
	store_schedule_flush();
}

static void
store_remove_toplevel(const char *id, const char *name)
{
	char *key = toplevel_key(name);
	g_key_file_remove_key(store, id, key, NULL);
	g_free(key);
	store_schedule_flush();
}

static void
store_remove_session(const char *id)
{
	g_key_file_remove_group(store, id, NULL);
	store_schedule_flush();
}

/* ------------------------------------------------------------------ */
/* Live objects                                                        */
/* ------------------------------------------------------------------ */

struct xdg_session {
	struct wl_resource *resource;
	struct wl_client *client;
	char *id;
	struct wl_list toplevels; /* session_toplevel.link */
	struct wl_list link;      /* sessions */
};

struct session_toplevel {
	struct xdg_session *session; /* NULL once the session is destroyed/replaced */
	struct wl_resource *resource;
	char *name;
	struct wlr_xdg_toplevel *toplevel; /* NULL once the toplevel is gone */
	bool restore_pending;
	struct saved_toplevel restore;
	struct wl_list link; /* xdg_session.toplevels */
	struct wl_listener toplevel_destroy;
};

static struct wl_list sessions;
static struct wl_global *global;
static struct wl_listener display_destroy;

static struct xdg_toplevel_view *
toplevel_get_view(struct wlr_xdg_toplevel *toplevel)
{
	struct view *view = toplevel->base->data;
	if (!view || view->type != LAB_XDG_SHELL_VIEW) {
		return NULL;
	}
	return (struct xdg_toplevel_view *)view;
}

static struct session_toplevel *
view_get_binding(struct view *view)
{
	if (!view || view->type != LAB_XDG_SHELL_VIEW) {
		return NULL;
	}
	return ((struct xdg_toplevel_view *)view)->session_toplevel;
}

static struct session_toplevel *
session_find_toplevel(struct xdg_session *session, const char *name)
{
	struct session_toplevel *st;
	wl_list_for_each(st, &session->toplevels, link) {
		if (!strcmp(st->name, name)) {
			return st;
		}
	}
	return NULL;
}

static struct xdg_session *
find_live_session(const char *id)
{
	struct xdg_session *session;
	wl_list_for_each(session, &sessions, link) {
		if (!strcmp(session->id, id)) {
			return session;
		}
	}
	return NULL;
}

/* Record the current window management state of a bound toplevel */
static void
capture_toplevel(struct session_toplevel *st)
{
	if (!st->session || !st->toplevel || st->restore_pending) {
		return;
	}
	struct xdg_toplevel_view *xv = toplevel_get_view(st->toplevel);
	if (!xv || !xv->base.been_mapped) {
		return;
	}
	struct view *view = &xv->base;

	struct saved_toplevel s = {
		.geo = view_is_floating(view) ? view->pending : view->natural_geometry,
		.maximized = view->maximized,
		.fullscreen = view->fullscreen,
		.workspace = view->workspace ? view->workspace->name : NULL,
	};
	if (wlr_box_empty(&s.geo)) {
		return;
	}
	store_set_toplevel(st->session->id, st->name, &s);
}

/* ------------------------------------------------------------------ */
/* xdg_toplevel_session_v1                                              */
/* ------------------------------------------------------------------ */

static void
toplevel_session_detach_toplevel(struct session_toplevel *st)
{
	if (st->toplevel) {
		struct xdg_toplevel_view *xv = toplevel_get_view(st->toplevel);
		if (xv && xv->session_toplevel == st) {
			xv->session_toplevel = NULL;
		}
		wl_list_remove(&st->toplevel_destroy.link);
		st->toplevel = NULL;
	}
}

static void
toplevel_session_resource_destroy(struct wl_resource *resource)
{
	struct session_toplevel *st = wl_resource_get_user_data(resource);
	toplevel_session_detach_toplevel(st);
	if (st->session) {
		wl_list_remove(&st->link);
	}
	saved_toplevel_finish(&st->restore);
	free(st->name);
	free(st);
}

static void
toplevel_session_handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
toplevel_session_handle_rename(struct wl_client *client,
		struct wl_resource *resource, const char *name)
{
	struct session_toplevel *st = wl_resource_get_user_data(resource);
	if (!st->session) {
		return; /* inert */
	}
	if (!g_utf8_validate(name, -1, NULL) || strlen(name) > MAX_STRING_LEN) {
		wl_resource_post_error(st->session->resource,
			XDG_SESSION_V1_ERROR_INVALID_NAME, "invalid toplevel name");
		return;
	}
	if (session_find_toplevel(st->session, name)) {
		wl_resource_post_error(st->session->resource,
			XDG_SESSION_V1_ERROR_NAME_IN_USE,
			"toplevel name already in use");
		return;
	}
	capture_toplevel(st);
	/* Carry the stored state over to the new name */
	struct saved_toplevel s = {0};
	if (store_get_toplevel(st->session->id, st->name, &s)) {
		store_remove_toplevel(st->session->id, st->name);
		store_set_toplevel(st->session->id, name, &s);
		saved_toplevel_finish(&s);
	}
	free(st->name);
	st->name = xstrdup(name);
}

static const struct xdg_toplevel_session_v1_interface toplevel_session_impl = {
	.destroy = toplevel_session_handle_destroy,
	.rename = toplevel_session_handle_rename,
};

static void
handle_toplevel_destroy(struct wl_listener *listener, void *data)
{
	struct session_toplevel *st = wl_container_of(listener, st, toplevel_destroy);
	/*
	 * The view has normally already been captured through
	 * session_management_view_destroyed(). Just detach.
	 */
	toplevel_session_detach_toplevel(st);
}

/* ------------------------------------------------------------------ */
/* xdg_session_v1                                                       */
/* ------------------------------------------------------------------ */

/* Make all toplevel sessions inert, optionally recording their state */
static void
session_release_toplevels(struct xdg_session *session, bool capture)
{
	struct session_toplevel *st, *tmp;
	wl_list_for_each_safe(st, tmp, &session->toplevels, link) {
		if (capture) {
			capture_toplevel(st);
		}
		wl_list_remove(&st->link);
		st->session = NULL;
	}
}

static void
session_resource_destroy(struct wl_resource *resource)
{
	struct xdg_session *session = wl_resource_get_user_data(resource);
	session_release_toplevels(session, /*capture*/ true);
	wl_list_remove(&session->link);
	free(session->id);
	free(session);
}

static void
session_handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
session_handle_remove(struct wl_client *client, struct wl_resource *resource)
{
	struct xdg_session *session = wl_resource_get_user_data(resource);
	session_release_toplevels(session, /*capture*/ false);
	store_remove_session(session->id);
	wl_resource_destroy(resource);
}

static bool
validate_name(struct xdg_session *session, const char *name)
{
	if (!g_utf8_validate(name, -1, NULL) || strlen(name) > MAX_STRING_LEN) {
		wl_resource_post_error(session->resource,
			XDG_SESSION_V1_ERROR_INVALID_NAME, "invalid toplevel name");
		return false;
	}
	return true;
}

static struct session_toplevel *
bind_toplevel(struct wl_client *client, struct wl_resource *session_resource,
		uint32_t id, struct wl_resource *toplevel_resource, const char *name)
{
	struct xdg_session *session = wl_resource_get_user_data(session_resource);
	struct wlr_xdg_toplevel *toplevel =
		wlr_xdg_toplevel_from_resource(toplevel_resource);
	struct xdg_toplevel_view *xv = toplevel_get_view(toplevel);
	if (!xv || !validate_name(session, name)) {
		return NULL;
	}

	if (xv->session_toplevel) {
		wl_resource_post_error(session_resource,
			XDG_SESSION_V1_ERROR_ALREADY_ADDED,
			"toplevel already added to a session");
		return NULL;
	}
	if (session_find_toplevel(session, name)) {
		wl_resource_post_error(session_resource,
			XDG_SESSION_V1_ERROR_NAME_IN_USE,
			"toplevel name already in use");
		return NULL;
	}

	struct wl_resource *resource = wl_resource_create(client,
		&xdg_toplevel_session_v1_interface,
		wl_resource_get_version(session_resource), id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return NULL;
	}

	struct session_toplevel *st = znew(*st);
	st->session = session;
	st->resource = resource;
	st->name = xstrdup(name);
	st->toplevel = toplevel;
	st->toplevel_destroy.notify = handle_toplevel_destroy;
	wl_signal_add(&toplevel->events.destroy, &st->toplevel_destroy);
	wl_list_insert(&session->toplevels, &st->link);
	xv->session_toplevel = st;

	wl_resource_set_implementation(resource, &toplevel_session_impl, st,
		toplevel_session_resource_destroy);
	return st;
}

static void
session_handle_add_toplevel(struct wl_client *client, struct wl_resource *resource,
		uint32_t id, struct wl_resource *toplevel_resource, const char *name)
{
	struct session_toplevel *st =
		bind_toplevel(client, resource, id, toplevel_resource, name);
	if (st) {
		/* A fresh toplevel replaces whatever was stored under this name */
		store_remove_toplevel(st->session->id, name);
	}
}

static void
session_handle_restore_toplevel(struct wl_client *client, struct wl_resource *resource,
		uint32_t id, struct wl_resource *toplevel_resource, const char *name)
{
	struct wlr_xdg_toplevel *toplevel =
		wlr_xdg_toplevel_from_resource(toplevel_resource);
	if (toplevel->base->initialized) {
		wl_resource_post_error(resource, XDG_SESSION_V1_ERROR_ALREADY_MAPPED,
			"toplevel was already mapped when restored");
		return;
	}

	struct session_toplevel *st =
		bind_toplevel(client, resource, id, toplevel_resource, name);
	if (!st) {
		return;
	}
	if (store_get_toplevel(st->session->id, name, &st->restore)) {
		st->restore_pending = true;
	}
}

static void
session_handle_remove_toplevel(struct wl_client *client,
		struct wl_resource *resource, const char *name)
{
	struct xdg_session *session = wl_resource_get_user_data(resource);
	if (!validate_name(session, name)) {
		return;
	}
	struct session_toplevel *st = session_find_toplevel(session, name);
	if (st) {
		wl_list_remove(&st->link);
		st->session = NULL; /* now inert */
		toplevel_session_detach_toplevel(st);
	}
	store_remove_toplevel(session->id, name);
}

static const struct xdg_session_v1_interface session_impl = {
	.destroy = session_handle_destroy,
	.remove = session_handle_remove,
	.add_toplevel = session_handle_add_toplevel,
	.restore_toplevel = session_handle_restore_toplevel,
	.remove_toplevel = session_handle_remove_toplevel,
};

/* ------------------------------------------------------------------ */
/* xdg_session_manager_v1                                               */
/* ------------------------------------------------------------------ */

static void
manager_handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
	wl_resource_destroy(resource);
}

static void
manager_handle_get_session(struct wl_client *client, struct wl_resource *manager,
		uint32_t id, uint32_t reason, const char *session_id)
{
	if (reason < XDG_SESSION_MANAGER_V1_REASON_LAUNCH
			|| reason > XDG_SESSION_MANAGER_V1_REASON_SESSION_RESTORE) {
		wl_resource_post_error(manager, XDG_SESSION_MANAGER_V1_ERROR_INVALID_REASON,
			"invalid reason %u", reason);
		return;
	}
	if (session_id && (!g_utf8_validate(session_id, -1, NULL)
			|| strlen(session_id) > MAX_STRING_LEN)) {
		wl_resource_post_error(manager,
			XDG_SESSION_MANAGER_V1_ERROR_INVALID_SESSION_ID,
			"invalid session id");
		return;
	}

	/* Only ids we handed out are valid; anything else starts a new session */
	bool restoring = session_id && store_has_session(session_id);

	if (restoring) {
		struct xdg_session *other = find_live_session(session_id);
		if (other) {
			if (other->client == client) {
				wl_resource_post_error(manager,
					XDG_SESSION_MANAGER_V1_ERROR_IN_USE,
					"session already in use");
				return;
			}
			/* Another client takes over: make the old one inert */
			session_release_toplevels(other, /*capture*/ true);
			xdg_session_v1_send_replaced(other->resource);
			free(other->id);
			other->id = xstrdup("");
		}
	}

	struct wl_resource *resource = wl_resource_create(client,
		&xdg_session_v1_interface, wl_resource_get_version(manager), id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	struct xdg_session *session = znew(*session);
	session->resource = resource;
	session->client = client;
	wl_list_init(&session->toplevels);
	wl_list_insert(&sessions, &session->link);
	wl_resource_set_implementation(resource, &session_impl, session,
		session_resource_destroy);

	if (restoring) {
		session->id = xstrdup(session_id);
		store_touch(session->id);
		store_schedule_flush();
		xdg_session_v1_send_restored(resource);
	} else {
		char *uuid = g_uuid_string_random();
		session->id = xstrdup(uuid);
		g_free(uuid);
		store_touch(session->id);
		store_prune();
		store_schedule_flush();
		xdg_session_v1_send_created(resource, session->id);
	}
}

static const struct xdg_session_manager_v1_interface manager_impl = {
	.destroy = manager_handle_destroy,
	.get_session = manager_handle_get_session,
};

static void
manager_bind(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
	struct wl_resource *resource = wl_resource_create(client,
		&xdg_session_manager_v1_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, NULL, NULL);
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

static void
handle_display_destroy(struct wl_listener *listener, void *data)
{
	wl_list_remove(&display_destroy.link);
	wl_global_destroy(global);
	global = NULL;
}

void
session_management_init(void)
{
	wl_list_init(&sessions);
	store_open();
	flush_timer = wl_event_loop_add_timer(server.wl_event_loop,
		handle_flush_timer, NULL);

	global = wl_global_create(server.wl_display,
		&xdg_session_manager_v1_interface, 1, NULL, manager_bind);
	if (!global) {
		wlr_log(WLR_ERROR, "unable to create xdg session manager");
		return;
	}
	display_destroy.notify = handle_display_destroy;
	wl_display_add_destroy_listener(server.wl_display, &display_destroy);
}

void
session_management_finish(void)
{
	struct xdg_session *session;
	wl_list_for_each(session, &sessions, link) {
		struct session_toplevel *st;
		wl_list_for_each(st, &session->toplevels, link) {
			capture_toplevel(st);
		}
	}
	store_flush();
	if (flush_timer) {
		wl_event_source_remove(flush_timer);
		flush_timer = NULL;
	}
	if (store) {
		g_key_file_free(store);
		store = NULL;
	}
	g_free(store_path);
	store_path = NULL;
}

static struct workspace *
find_workspace_by_name(const char *name)
{
	struct workspace *workspace;
	wl_list_for_each(workspace, &server.workspaces.all, link) {
		if (!strcmp(workspace->name, name)) {
			return workspace;
		}
	}
	return NULL;
}

void
session_management_view_initial_commit(struct view *view)
{
	struct session_toplevel *st = view_get_binding(view);
	if (!st || !st->restore_pending) {
		return;
	}
	st->restore_pending = false;

	struct saved_toplevel *s = &st->restore;
	struct wlr_xdg_toplevel *toplevel = st->toplevel;

	/* Must precede the first xdg_toplevel.configure */
	xdg_toplevel_session_v1_send_restored(st->resource);

	if (!wlr_box_empty(&s->geo)) {
		wlr_xdg_toplevel_set_size(toplevel, s->geo.width, s->geo.height);

		/*
		 * Only restore the position if it is still on screen (the
		 * monitor layout may have changed). Otherwise fall back to
		 * the normal placement policy.
		 */
		struct wlr_box center = s->geo;
		double cx = center.x + center.width / 2.0;
		double cy = center.y + center.height / 2.0;
		if (wlr_output_layout_contains_point(server.output_layout, NULL, cx, cy)) {
			view->pending = s->geo;
		}
	}

	if (s->workspace) {
		struct workspace *workspace = find_workspace_by_name(s->workspace);
		if (workspace) {
			view_move_to_workspace(view, workspace);
		}
	}
	if (s->maximized != VIEW_AXIS_NONE) {
		view_maximize(view, s->maximized);
	}
	if (s->fullscreen) {
		view_set_fullscreen(view, true);
	}
	saved_toplevel_finish(s);
}

void
session_management_view_changed(struct view *view)
{
	struct session_toplevel *st = view_get_binding(view);
	if (st && st->session && !st->restore_pending) {
		capture_toplevel(st);
	}
}

void
session_management_view_destroyed(struct view *view)
{
	struct session_toplevel *st = view_get_binding(view);
	if (st) {
		capture_toplevel(st);
		toplevel_session_detach_toplevel(st);
	}
}
