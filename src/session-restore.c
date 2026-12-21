// SPDX-License-Identifier: GPL-2.0-only
#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L
#include "session-restore.h"
#include <gio/gdesktopappinfo.h>
#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include "input/cursor.h"
#include "animation.h"
#include "labwc.h"
#include "view.h"
#include "workspaces.h"

#define SNAPSHOT_INTERVAL_MS 20000
#define LAUNCH_EARLY_MS 1500
#define SHELL_POLL_MS 500
#define SHELL_MAX_WAIT_MS 60000
#define PENDING_TIMEOUT_MS 60000

struct entry {
	struct wl_list link;
	char *app_id;
	char *desktop_id;  /* may be NULL */
	char **argv;       /* may be NULL */
	struct wlr_box geo;
	enum view_axis maximized;
	bool fullscreen;
	char *workspace;   /* may be NULL */
	bool consumed;
};

static bool enabled = true;
static bool wait_for_shell = true;
static int launch_delay_s = 3;
static char *shell_bus_name;
static int waited_ms;
static bool shell_seen;
static char **exclude_list;
static char **multi_list;
static GKeyFile *config;
static char *state_path;
static struct wl_list pending; /* struct entry, saved windows waiting for a view */
static bool pending_active;
static struct wl_event_source *snapshot_timer;
static struct wl_event_source *launch_timer;
static struct wl_event_source *reveal_timer;
static bool revealed;
static struct wl_list held; /* struct held_view */
static struct wl_event_source *expire_timer;

static void
entry_destroy(struct entry *e)
{
	wl_list_remove(&e->link);
	free(e->app_id);
	free(e->desktop_id);
	g_strfreev(e->argv);
	free(e->workspace);
	free(e);
}

static bool
list_contains(char **list, const char *s)
{
	for (; list && *list; list++) {
		if (!g_ascii_strcasecmp(*list, s)) {
			return true;
		}
	}
	return false;
}

/*
 * Minimal lookup of a scalar value in a flat JSON object (the DMS
 * settings.json). Returns a newly allocated token or NULL.
 */
static char *
json_scalar(const char *json, const char *key)
{
	char *needle = g_strdup_printf("\"%s\"", key);
	const char *p = strstr(json, needle);
	g_free(needle);
	if (!p) {
		return NULL;
	}
	p = strchr(p, ':');
	if (!p) {
		return NULL;
	}
	p++;
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
		p++;
	}
	const char *end = p;
	while (*end && *end != ',' && *end != '}' && *end != '\n'
			&& *end != ' ' && *end != '\r') {
		end++;
	}
	return end > p ? g_strndup(p, end - p) : NULL;
}

/* Settings from the DMS settings UI take precedence over the ini */
static void
load_dms_settings(void)
{
	char *path = g_build_filename(g_get_user_config_dir(), "dms",
		"settings.json", NULL);
	char *json = NULL;
	if (g_file_get_contents(path, &json, NULL, NULL)) {
		char *v;
		if ((v = json_scalar(json, "labwcSessionRestoreEnabled"))) {
			enabled = !strcmp(v, "true");
			g_free(v);
		}
		if ((v = json_scalar(json, "labwcSessionRestoreWaitForShell"))) {
			wait_for_shell = !strcmp(v, "true");
			g_free(v);
		}
		if ((v = json_scalar(json, "labwcSessionRestoreDelay"))) {
			launch_delay_s = atoi(v);
			g_free(v);
		}
	}
	g_free(json);
	g_free(path);
}

static void
load_config(void)
{
	config = g_key_file_new();
	char *path = g_build_filename(g_get_user_config_dir(), "labwc",
		"session-restore.ini", NULL);
	if (g_key_file_load_from_file(config, path, G_KEY_FILE_NONE, NULL)) {
		GError *err = NULL;
		bool v = g_key_file_get_boolean(config, "general", "enabled", &err);
		if (!err) {
			enabled = v;
		} else {
			g_error_free(err);
		}
	}
	g_free(path);
	GError *e2 = NULL;
	int d = g_key_file_get_integer(config, "general", "launch_delay", &e2);
	if (!e2) {
		launch_delay_s = d;
	} else {
		g_error_free(e2);
	}
	e2 = NULL;
	bool w = g_key_file_get_boolean(config, "general", "wait_for_shell", &e2);
	if (!e2) {
		wait_for_shell = w;
	} else {
		g_error_free(e2);
	}
	shell_bus_name = g_key_file_get_string(config, "general", "shell_bus_name", NULL);
	load_dms_settings();
	exclude_list = g_key_file_get_string_list(config, "general", "exclude", NULL, NULL);
	multi_list = g_key_file_get_string_list(config, "general", "multi", NULL, NULL);
	if (!multi_list) {
		/* Apps where every window is a separate process/launch */
		multi_list = g_strsplit(
			"foot;footclient;kitty;Alacritty;org.wezfurlong.wezterm;"
			"com.mitchellh.ghostty;xterm;XTerm;org.gnome.Terminal;"
			"org.kde.konsole;konsole", ";", -1);
	}
}

/* ------------------------------------------------------------------ */
/* Resolving how to launch an app                                       */
/* ------------------------------------------------------------------ */

static char *
resolve_desktop_id(const char *app_id)
{
	char *lower = g_ascii_strdown(app_id, -1);
	const char *candidates[] = { app_id, lower };
	for (int i = 0; i < 2; i++) {
		char *id = g_strdup_printf("%s.desktop", candidates[i]);
		GDesktopAppInfo *info = g_desktop_app_info_new(id);
		if (info) {
			g_object_unref(info);
			g_free(lower);
			return id;
		}
		g_free(id);
	}

	/* Fall back to StartupWMClass / the last component of the id */
	char *found = NULL;
	GList *all = g_app_info_get_all();
	for (GList *l = all; l && !found; l = l->next) {
		if (!G_IS_DESKTOP_APP_INFO(l->data)) {
			continue;
		}
		GDesktopAppInfo *info = G_DESKTOP_APP_INFO(l->data);
		const char *wm = g_desktop_app_info_get_startup_wm_class(info);
		const char *id = g_app_info_get_id(G_APP_INFO(info));
		bool match = wm && !g_ascii_strcasecmp(wm, app_id);
		if (!match && id) {
			char *base = g_strdup(id);
			if (g_str_has_suffix(base, ".desktop")) {
				base[strlen(base) - 8] = '\0';
			}
			const char *dot = strrchr(base, '.');
			match = !g_ascii_strcasecmp(dot ? dot + 1 : base, app_id);
			g_free(base);
		}
		if (match && id) {
			found = g_strdup(id);
		}
	}
	g_list_free_full(all, g_object_unref);
	g_free(lower);
	return found;
}

static char **
read_cmdline(pid_t pid)
{
	char *path = g_strdup_printf("/proc/%d/cmdline", (int)pid);
	gchar *data = NULL;
	gsize len = 0;
	char **argv = NULL;
	if (g_file_get_contents(path, &data, &len, NULL) && len > 0) {
		GPtrArray *arr = g_ptr_array_new();
		gsize i = 0;
		while (i < len) {
			g_ptr_array_add(arr, g_strdup(data + i));
			i += strlen(data + i) + 1;
		}
		g_ptr_array_add(arr, NULL);
		argv = (char **)g_ptr_array_free(arr, false);
	}
	g_free(data);
	g_free(path);

	/*
	 * AppImages run from a throw-away /tmp/.mount_* directory that no
	 * longer exists at the next login: relaunch the .AppImage file itself
	 * (the runtime exports its path in $APPIMAGE).
	 */
	if (argv && argv[0] && g_str_has_prefix(argv[0], "/tmp/.mount_")) {
		char *epath = g_strdup_printf("/proc/%d/environ", (int)pid);
		gchar *env = NULL;
		gsize elen = 0;
		char *image = NULL;
		if (g_file_get_contents(epath, &env, &elen, NULL)) {
			for (gsize i = 0; i < elen; i += strlen(env + i) + 1) {
				if (g_str_has_prefix(env + i, "APPIMAGE=")) {
					image = g_strdup(env + i + strlen("APPIMAGE="));
					break;
				}
			}
			g_free(env);
		}
		g_free(epath);
		if (image && *image) {
			g_strfreev(argv);
			argv = g_new0(char *, 2);
			argv[0] = image;
		} else {
			g_free(image);
		}
	}
	return argv;
}

/* ------------------------------------------------------------------ */
/* Snapshot                                                            */
/* ------------------------------------------------------------------ */

static bool
view_is_restorable(struct view *view)
{
	if (view->type != LAB_XDG_SHELL_VIEW || !view->mapped
			|| !view->app_id || !*view->app_id) {
		return false;
	}
	if (list_contains(exclude_list, view->app_id)) {
		return false;
	}
	struct xdg_toplevel_view *xv = (struct xdg_toplevel_view *)view;
	if (!xv->xdg_surface || !xv->xdg_surface->toplevel
			|| xv->xdg_surface->toplevel->parent) {
		return false; /* dialogs are not restored */
	}
	return true;
}

static void
write_snapshot(void)
{
	if (!enabled || !state_path) {
		return;
	}
	/* Do not clobber the saved state before it has been restored */
	if (pending_active) {
		return;
	}

	GKeyFile *kf = g_key_file_new();
	int n = 0;
	struct view *view;
	wl_list_for_each_reverse(view, &server.views, link) {
		if (!view_is_restorable(view)) {
			continue;
		}
		struct wlr_box geo = view_is_floating(view)
			? view->pending : view->natural_geometry;
		if (wlr_box_empty(&geo)) {
			continue;
		}
		char *desktop_id = resolve_desktop_id(view->app_id);
		char **argv = NULL;
		if (!desktop_id && view->impl && view->impl->get_pid) {
			argv = read_cmdline(view->impl->get_pid(view));
		}
		if (!desktop_id && !argv) {
			continue; /* no way to launch it again */
		}

		char *group = g_strdup_printf("w%d", n++);
		g_key_file_set_string(kf, group, "app_id", view->app_id);
		if (desktop_id) {
			g_key_file_set_string(kf, group, "desktop", desktop_id);
		}
		if (argv) {
			g_key_file_set_string_list(kf, group, "argv",
				(const char *const *)argv, g_strv_length(argv));
		}
		g_key_file_set_integer(kf, group, "x", geo.x);
		g_key_file_set_integer(kf, group, "y", geo.y);
		g_key_file_set_integer(kf, group, "w", geo.width);
		g_key_file_set_integer(kf, group, "h", geo.height);
		g_key_file_set_integer(kf, group, "maximized", view->maximized);
		g_key_file_set_boolean(kf, group, "fullscreen", view->fullscreen);
		if (view->workspace) {
			g_key_file_set_string(kf, group, "workspace",
				view->workspace->name);
		}
		g_free(group);
		g_free(desktop_id);
		g_strfreev(argv);
	}

	gsize len = 0;
	char *data = g_key_file_to_data(kf, &len, NULL);
	char *tmp = g_strdup_printf("%s.tmp", state_path);
	if (g_file_set_contents(tmp, data, len, NULL)) {
		if (g_rename(tmp, state_path) != 0) {
			wlr_log_errno(WLR_ERROR, "cannot rename %s", tmp);
		}
	}
	g_free(tmp);
	g_free(data);
	g_key_file_free(kf);
}

static int
handle_snapshot_timer(void *data)
{
	write_snapshot();
	wl_event_source_timer_update(snapshot_timer, SNAPSHOT_INTERVAL_MS);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Restore                                                             */
/* ------------------------------------------------------------------ */

static void
load_pending(void)
{
	GKeyFile *kf = g_key_file_new();
	if (!g_key_file_load_from_file(kf, state_path, G_KEY_FILE_NONE, NULL)) {
		g_key_file_free(kf);
		return;
	}
	gsize n_groups;
	char **groups = g_key_file_get_groups(kf, &n_groups);
	for (gsize i = 0; i < n_groups; i++) {
		const char *g = groups[i];
		struct entry *e = calloc(1, sizeof(*e));
		if (!e) {
			break;
		}
		e->app_id = g_key_file_get_string(kf, g, "app_id", NULL);
		e->desktop_id = g_key_file_get_string(kf, g, "desktop", NULL);
		e->argv = g_key_file_get_string_list(kf, g, "argv", NULL, NULL);
		e->geo.x = g_key_file_get_integer(kf, g, "x", NULL);
		e->geo.y = g_key_file_get_integer(kf, g, "y", NULL);
		e->geo.width = g_key_file_get_integer(kf, g, "w", NULL);
		e->geo.height = g_key_file_get_integer(kf, g, "h", NULL);
		e->maximized = g_key_file_get_integer(kf, g, "maximized", NULL)
			& VIEW_AXIS_BOTH;
		e->fullscreen = g_key_file_get_boolean(kf, g, "fullscreen", NULL);
		e->workspace = g_key_file_get_string(kf, g, "workspace", NULL);
		wl_list_insert(pending.prev, &e->link);
		if (!e->app_id || (!e->desktop_id && !e->argv)) {
			entry_destroy(e);
		}
	}
	g_strfreev(groups);
	g_key_file_free(kf);
}

/*
 * While the shell is loading, restored apps would fight it for the CPU
 * (the shell's QML load slows down ~3x). Start them at the lowest CPU/IO
 * priority and give them normal priority back when the windows are revealed.
 */
static time_t lowprio_since;

static void
lowprio_child_setup(gpointer data)
{
	setpriority(PRIO_PROCESS, 0, 19);
	/* IOPRIO_WHO_PROCESS=1, class IDLE=3 << 13 */
	syscall(SYS_ioprio_set, 1, 0, 3 << 13);
}

static void
restore_normal_priority(void)
{
	long clk = sysconf(_SC_CLK_TCK);
	double up = 0;
	FILE *f = fopen("/proc/uptime", "r");
	if (f) {
		if (fscanf(f, "%lf", &up) != 1) {
			up = 0;
		}
		fclose(f);
	}
	double max_age = difftime(time(NULL), lowprio_since) + 5.0;
	DIR *proc = opendir("/proc");
	if (!proc || clk <= 0 || up <= 0) {
		if (proc) {
			closedir(proc);
		}
		return;
	}
	uid_t me = getuid();
	struct dirent *de;
	while ((de = readdir(proc))) {
		pid_t pid = (pid_t)atoi(de->d_name);
		if (pid <= 0) {
			continue;
		}
		char path[64];
		snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
		char *statbuf = NULL;
		gsize len = 0;
		if (!g_file_get_contents(path, &statbuf, &len, NULL)) {
			continue;
		}
		/* fields after the last ')': state ppid ... nice(17th) ... starttime(20th) */
		char *rp = strrchr(statbuf, ')');
		long nice = 0;
		unsigned long long start = 0;
		if (rp && sscanf(rp + 2,
				"%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %ld %*d %*d %llu",
				&nice, &start) == 2 && nice == 19
				&& up - (double)start / clk <= max_age) {
			struct stat st;
			char dir[64];
			snprintf(dir, sizeof(dir), "/proc/%d", (int)pid);
			if (stat(dir, &st) == 0 && st.st_uid == me) {
				char tdir[64];
				snprintf(tdir, sizeof(tdir), "/proc/%d/task", (int)pid);
				DIR *tasks = opendir(tdir);
				struct dirent *te;
				while (tasks && (te = readdir(tasks))) {
					int tid = atoi(te->d_name);
					if (tid > 0) {
						setpriority(PRIO_PROCESS, tid, 0);
						syscall(SYS_ioprio_set, 1, tid, 2 << 13 | 4);
					}
				}
				if (tasks) {
					closedir(tasks);
				}
			}
		}
		g_free(statbuf);
	}
	closedir(proc);
}

static void
launch_entry(struct entry *e)
{
	GError *err = NULL;
	GSpawnChildSetupFunc setup = wait_for_shell ? lowprio_child_setup : NULL;
	if (e->desktop_id) {
		GDesktopAppInfo *info = g_desktop_app_info_new(e->desktop_id);
		if (info) {
			if (!g_desktop_app_info_launch_uris_as_manager(info, NULL, NULL,
					G_SPAWN_SEARCH_PATH, setup, NULL, NULL, NULL, &err)) {
				wlr_log(WLR_ERROR, "session-restore: cannot launch %s: %s",
					e->desktop_id, err->message);
				g_error_free(err);
			}
			g_object_unref(info);
			return;
		}
	}
	if (e->argv && e->argv[0]) {
		if (!g_spawn_async(NULL, e->argv, NULL,
				G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL
				| G_SPAWN_STDERR_TO_DEV_NULL,
				setup, NULL, NULL, &err)) {
			wlr_log(WLR_ERROR, "session-restore: cannot run %s: %s",
				e->argv[0], err->message);
			g_error_free(err);
		}
	}
}

/*
 * DMS runs as a Type=notify unit: dms.service only turns "active" once the
 * shell has finished loading (bar, dock, wallpaper). Owning the
 * Notifications bus name happens much earlier, so prefer the unit state.
 * Returns 1 = active, 0 = activating (still loading), -1 = unknown/not used.
 */
static int
shell_unit_state(GDBusConnection *bus)
{
	int result = -1;
	GVariant *ret = g_dbus_connection_call_sync(bus,
		"org.freedesktop.systemd1", "/org/freedesktop/systemd1",
		"org.freedesktop.systemd1.Manager", "LoadUnit",
		g_variant_new("(s)", "dms.service"), G_VARIANT_TYPE("(o)"),
		G_DBUS_CALL_FLAGS_NONE, 200, NULL, NULL);
	if (!ret) {
		return -1;
	}
	const char *path = NULL;
	g_variant_get(ret, "(&o)", &path);
	GVariant *prop = g_dbus_connection_call_sync(bus,
		"org.freedesktop.systemd1", path,
		"org.freedesktop.DBus.Properties", "Get",
		g_variant_new("(ss)", "org.freedesktop.systemd1.Unit", "ActiveState"),
		G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 200, NULL, NULL);
	if (prop) {
		GVariant *v = NULL;
		g_variant_get(prop, "(v)", &v);
		const char *st = g_variant_get_string(v, NULL);
		if (!strcmp(st, "active")) {
			result = 1;
		} else if (!strcmp(st, "activating") || !strcmp(st, "reloading")) {
			result = 0;
		}
		g_variant_unref(v);
		g_variant_unref(prop);
	}
	g_variant_unref(ret);
	return result;
}

static bool
shell_is_ready(void)
{
	const char *name = shell_bus_name && *shell_bus_name
		? shell_bus_name : "org.freedesktop.Notifications";
	GError *err = NULL;
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err);
	if (!bus) {
		g_error_free(err);
		return true; /* cannot tell: do not wait forever */
	}
	if (!(shell_bus_name && *shell_bus_name)) {
		int st = shell_unit_state(bus);
		if (st >= 0) {
			g_object_unref(bus);
			return st == 1;
		}
	}
	GVariant *ret = g_dbus_connection_call_sync(bus,
		"org.freedesktop.DBus", "/org/freedesktop/DBus",
		"org.freedesktop.DBus", "NameHasOwner",
		g_variant_new("(s)", name), G_VARIANT_TYPE("(b)"),
		G_DBUS_CALL_FLAGS_NONE, 200, NULL, NULL);
	bool ready = true;
	if (ret) {
		g_variant_get(ret, "(b)", &ready);
		g_variant_unref(ret);
	}
	g_object_unref(bus);
	return ready;
}

struct held_view {
	struct wl_list link;
	struct view *view;
	struct wl_listener destroy;
};

static void
held_view_free(struct held_view *h)
{
	wl_list_remove(&h->link);
	wl_list_remove(&h->destroy.link);
	free(h);
}

static void
handle_held_destroy(struct wl_listener *listener, void *data)
{
	struct held_view *h = wl_container_of(listener, h, destroy);
	held_view_free(h);
}

/* Show every window that was kept hidden while the shell was loading */
static void
reveal_all(void)
{
	revealed = true;
	restore_normal_priority();
	struct held_view *h, *tmp;
	wl_list_for_each_safe(h, tmp, &held, link) {
		if (h->view->scene_tree) {
			wlr_scene_node_set_enabled(&h->view->scene_tree->node, true);
			/* The map-time open animation ran while hidden: replay it */
			if (!h->view->zoom_animation) {
				h->view->zoom_animation = zoom_animation_start(h->view,
					0.35, animation_curve_overshoot_in);
			}
		}
		held_view_free(h);
	}
	cursor_update_focus();
}

/*
 * Called right after a view was mapped. While the shell is still loading
 * windows of restored apps stay hidden, so everything appears at once.
 */
void
session_restore_view_mapped(struct view *view)
{
	if (revealed || !view->restored || !view->scene_tree) {
		return;
	}
	struct held_view *h = calloc(1, sizeof(*h));
	if (!h) {
		return;
	}
	h->view = view;
	h->destroy.notify = handle_held_destroy;
	wl_signal_add(&view->events.destroy, &h->destroy);
	wl_list_insert(&held, &h->link);
	wlr_scene_node_set_enabled(&view->scene_tree->node, false);
}

static int
handle_reveal_timer(void *data)
{
	/* Wait until the shell (panel/dock) is up, then an extra delay */
	if (wait_for_shell && !shell_seen) {
		if (!shell_is_ready() && waited_ms < SHELL_MAX_WAIT_MS) {
			waited_ms += SHELL_POLL_MS;
			wl_event_source_timer_update(reveal_timer, SHELL_POLL_MS);
			return 0;
		}
		shell_seen = true;
		if (launch_delay_s > 0) {
			wl_event_source_timer_update(reveal_timer,
				launch_delay_s * 1000);
			return 0;
		}
	}
	reveal_all();
	return 0;
}

/* Apps are started early so they load while the shell is loading */
static int
handle_launch_timer(void *data)
{
	lowprio_since = time(NULL);
	GHashTable *launched = g_hash_table_new(g_str_hash, g_str_equal);
	struct entry *e;
	wl_list_for_each(e, &pending, link) {
		bool multi = list_contains(multi_list, e->app_id);
		if (!multi && g_hash_table_contains(launched, e->app_id)) {
			continue;
		}
		g_hash_table_add(launched, e->app_id);
		launch_entry(e);
	}
	g_hash_table_destroy(launched);
	return 0;
}

static int
handle_expire_timer(void *data)
{
	struct entry *e, *tmp;
	wl_list_for_each_safe(e, tmp, &pending, link) {
		entry_destroy(e);
	}
	pending_active = false;
	return 0;
}

static struct workspace *
find_workspace(const char *name)
{
	struct workspace *w;
	wl_list_for_each(w, &server.workspaces.all, link) {
		if (!strcmp(w->name, name)) {
			return w;
		}
	}
	return NULL;
}

void
session_restore_view_initial_commit(struct view *view)
{
	if (!pending_active || view->type != LAB_XDG_SHELL_VIEW
			|| !view->app_id) {
		return;
	}
	struct xdg_toplevel_view *xv = (struct xdg_toplevel_view *)view;
	if (!xv->xdg_surface || !xv->xdg_surface->toplevel
			|| xv->xdg_surface->toplevel->parent) {
		return;
	}

	struct entry *e, *found = NULL;
	wl_list_for_each(e, &pending, link) {
		if (!e->consumed && !strcmp(e->app_id, view->app_id)) {
			found = e;
			break;
		}
	}
	if (!found) {
		return;
	}
	found->consumed = true;
	view->restored = true;

	if (!wlr_box_empty(&found->geo)) {
		wlr_xdg_toplevel_set_size(xv->xdg_surface->toplevel,
			found->geo.width, found->geo.height);
		double cx = found->geo.x + found->geo.width / 2.0;
		double cy = found->geo.y + found->geo.height / 2.0;
		if (wlr_output_layout_contains_point(server.output_layout,
				NULL, cx, cy)) {
			view->pending = found->geo;
		}
	}
	if (found->workspace) {
		struct workspace *w = find_workspace(found->workspace);
		if (w) {
			view_move_to_workspace(view, w);
		}
	}
	if (found->maximized != VIEW_AXIS_NONE) {
		view_maximize(view, found->maximized);
	}
	if (found->fullscreen) {
		view_set_fullscreen(view, true);
	}

	/* Done once every saved window has been placed */
	bool all_done = true;
	wl_list_for_each(e, &pending, link) {
		if (!e->consumed) {
			all_done = false;
			break;
		}
	}
	if (all_done) {
		handle_expire_timer(NULL);
		wl_event_source_timer_update(expire_timer, 0);
	}
}

/* ------------------------------------------------------------------ */

void
session_restore_init(void)
{
	wl_list_init(&pending);
	wl_list_init(&held);
	load_config();
	if (!enabled) {
		return;
	}

	char *dir = g_build_filename(g_get_user_state_dir(), "labwc", NULL);
	g_mkdir_with_parents(dir, 0700);
	state_path = g_build_filename(dir, "restore.ini", NULL);
	g_free(dir);

	load_pending();
	pending_active = !wl_list_empty(&pending);

	struct wl_event_loop *loop = server.wl_event_loop;
	snapshot_timer = wl_event_loop_add_timer(loop, handle_snapshot_timer, NULL);
	wl_event_source_timer_update(snapshot_timer, SNAPSHOT_INTERVAL_MS);
	expire_timer = wl_event_loop_add_timer(loop, handle_expire_timer, NULL);
	if (pending_active) {
		launch_timer = wl_event_loop_add_timer(loop, handle_launch_timer, NULL);
		reveal_timer = wl_event_loop_add_timer(loop, handle_reveal_timer, NULL);
		wl_event_source_timer_update(launch_timer, LAUNCH_EARLY_MS);
		shell_seen = !wait_for_shell;
		int first = wait_for_shell ? SHELL_POLL_MS
			: (launch_delay_s > 0 ? launch_delay_s * 1000 : 1);
		wl_event_source_timer_update(reveal_timer, first);
		/* give up on unmatched entries after everything had time to start */
		wl_event_source_timer_update(expire_timer, SHELL_MAX_WAIT_MS
			+ launch_delay_s * 1000 + PENDING_TIMEOUT_MS);
	} else {
		revealed = true;
	}
}

void
session_restore_finish(void)
{
	if (!enabled) {
		return;
	}
	write_snapshot();
	if (snapshot_timer) {
		wl_event_source_remove(snapshot_timer);
		snapshot_timer = NULL;
	}
	if (launch_timer) {
		wl_event_source_remove(launch_timer);
		launch_timer = NULL;
	}
	if (reveal_timer) {
		wl_event_source_remove(reveal_timer);
		reveal_timer = NULL;
	}
	struct held_view *hv, *hvtmp;
	wl_list_for_each_safe(hv, hvtmp, &held, link) {
		held_view_free(hv);
	}
	if (expire_timer) {
		wl_event_source_remove(expire_timer);
		expire_timer = NULL;
	}
	struct entry *e, *tmp;
	wl_list_for_each_safe(e, tmp, &pending, link) {
		entry_destroy(e);
	}
	g_free(shell_bus_name);
	g_strfreev(exclude_list);
	g_strfreev(multi_list);
	if (config) {
		g_key_file_free(config);
	}
	g_free(state_path);
	state_path = NULL;
	enabled = false;
}
