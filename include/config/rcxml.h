/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_RCXML_H
#define LABWC_RCXML_H

#include <stdbool.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>
#include <libxml/tree.h>

#include "common/border.h"
#include "common/font.h"
#include "common/node-type.h"
#include "config/types.h"

#define BUTTON_MAP_MAX 16

/* max of one button of each type (no repeats) */
#define TITLE_BUTTONS_MAX ((LAB_NODE_BUTTON_LAST + 1) - LAB_NODE_BUTTON_FIRST)

enum adaptive_sync_mode {
	LAB_ADAPTIVE_SYNC_DISABLED,
	LAB_ADAPTIVE_SYNC_ENABLED,
	LAB_ADAPTIVE_SYNC_FULLSCREEN,
};

enum resize_indicator_mode {
	LAB_RESIZE_INDICATOR_NEVER = 0,
	LAB_RESIZE_INDICATOR_ALWAYS,
	LAB_RESIZE_INDICATOR_NON_PIXEL
};

enum tearing_mode {
	LAB_TEARING_DISABLED = 0,
	LAB_TEARING_ENABLED,
	LAB_TEARING_FULLSCREEN,
	LAB_TEARING_FULLSCREEN_FORCED,
};

enum render_bit_depth {
	LAB_RENDER_BIT_DEPTH_DEFAULT = 0,
	LAB_RENDER_BIT_DEPTH_8,
	LAB_RENDER_BIT_DEPTH_10,
};

enum tiling_events_mode {
	LAB_TILING_EVENTS_NEVER = 0,
	LAB_TILING_EVENTS_REGION = 1 << 0,
	LAB_TILING_EVENTS_EDGE = 1 << 1,
	LAB_TILING_EVENTS_ALWAYS =
		(LAB_TILING_EVENTS_REGION | LAB_TILING_EVENTS_EDGE),
};

struct buf;

struct button_map_entry {
	uint32_t from;
	uint32_t to;
};

struct usable_area_override {
	struct border margin;
	char *output;
	struct wl_list link; /* struct rcxml.usable_area_overrides */
};

struct workspace_config {
	struct wl_list link; /* struct rcxml.workspace_config.workspaces */
	char *name;
};

/*
 * Blur settings for ext-background-effect-v1 surfaces.
 *
 * Values are the result of applying <preset> first and then overriding
 * with any explicitly configured elements (tracked by the *_set flags).
 * The *_set flags are only set when the corresponding element is present
 * in rc.xml, making the order of elements irrelevant.
 */
struct blur_config {
	/* [force-transparency] */
	bool force_transparency;
	float force_opacity;
	bool skip_maximized;
	bool enabled;
	char preset[32];
	/* Opt-in specular/inner-shadow rim drawn by the compositor. */
	bool edge_highlights;
	/*
	 * Layer-shell namespaces that always get backdrop blur even without a
	 * client blur region (e.g. a bar that paints translucent widget islands).
	 */
	char layers[8][64];
	int layers_len;
	char apps[16][64];
	int apps_len;

	int passes;
	float radius;
	float noise;
	float brightness;
	float contrast;
	float saturation;
	float tint[4];          /* straight, rgb in [0, 1] */
	float tint_strength;
	float strength;
	float bezel;
	float thickness;
	float ior;
	float dispersion;
	float specular;
	float specular_saturation;
	float scale_ratio;
	float inner_shadow_blur;
	float inner_shadow_spread;
	float inner_shadow_color[4];
	/* Legacy scalar inner shadow, parsed but unused. */
	float inner_shadow;
	float refraction;
	/* [mica] 0 = live backdrop (default), 1 = cached wallpaper blur */
	int source;
	/* [tahoe-glass] */
	bool clear_glass;
	float adaptive_tint;
	float adaptive_darken;
	float rim_crispness;
	float rim_dynamic;
	float meniscus;
	float top_sheen;
	float corner_radius;

	bool enabled_set;
	bool passes_set;
	bool radius_set;
	bool noise_set;
	bool brightness_set;
	bool contrast_set;
	bool saturation_set;
	bool tint_set;
	bool tint_strength_set;
	bool strength_set;
	bool bezel_set;
	bool thickness_set;
	bool ior_set;
	bool dispersion_set;
	bool specular_set;
	bool specular_saturation_set;
	bool scale_ratio_set;
	bool inner_shadow_blur_set;
	bool inner_shadow_spread_set;
	bool inner_shadow_color_set;
	bool inner_shadow_set;
	bool refraction_set;
};

/* [paper-mode] */
struct paper_config {
	bool enabled;
	float roughness;
	float grain;
	bool tape;
	char exclude[256];
};

/* [rain-glass] */
struct rain_config {
	bool enabled;
	bool animate;
	float intensity;
	float drop_size;
	float drop_speed;
	float blur_strength;
	bool outdoor_rain;
	float wind_angle;
};

/* [snow-glass] */
struct snow_config {
	bool enabled;
	bool animate;
	float intensity;
	float flake_size;
	float fall_speed;
	float frost_strength;
	bool snow_cap;
	float snow_cap_height;
	bool outdoor_snow;
	float wind_angle;
};

struct rcxml {
	/* from command line */
	char *config_dir;
	char *config_file;
	bool merge_config;

	/* core */
	bool xdg_shell_server_side_deco;
	bool hide_maximized_window_titlebar;
	int gap;
	enum adaptive_sync_mode adaptive_sync;
	enum tearing_mode allow_tearing;
	enum render_bit_depth target_render_depth;
	bool auto_enable_outputs;
	bool reuse_output_mode;
	uint32_t allowed_interfaces;
	bool xwayland_persistence;
	bool primary_selection;
	char *prompt_command;
	char *error_command;

	/* placement */
	enum lab_placement_policy placement_policy;
	int placement_cascade_offset_x;
	int placement_cascade_offset_y;

	/* focus */
	bool focus_follow_mouse;
	bool focus_follow_mouse_requires_movement;
	bool raise_on_focus;
	uint32_t raise_on_focus_delay_ms;

	/* theme */
	char *theme_name;
	char *icon_theme_name;
	char *fallback_app_icon_name;

	enum lab_node_type title_buttons_left[TITLE_BUTTONS_MAX];
	int nr_title_buttons_left;
	enum lab_node_type title_buttons_right[TITLE_BUTTONS_MAX];
	int nr_title_buttons_right;

	int corner_radius;
	bool show_title;
	bool title_layout_loaded;
	bool ssd_keep_border;
	bool shadows_enabled;
	bool shadows_on_tiled;
	struct font font_activewindow;
	struct font font_inactivewindow;
	struct font font_menuheader;
	struct font font_menuitem;
	struct font font_osd;
	struct font font_regiondrop;

	/* Pointer to current theme */
	struct theme *theme;

	/* <margin top="" bottom="" left="" right="" output="" /> */
	struct wl_list usable_area_overrides;

	/* keyboard */
	int repeat_rate;
	int repeat_delay;
	enum lab_tristate kb_numlock_enable;
	bool kb_layout_per_window;
	struct wl_list keybinds;   /* struct keybind.link */

	/* mouse */
	long doubleclick_time;     /* in ms */
	struct wl_list mousebinds; /* struct mousebind.link */
	bool hide_cursor;
	int hide_cursor_delay;

	/* touch tablet */
	struct wl_list touch_configs;

	/* graphics tablet */
	struct tablet_config {
		bool force_mouse_emulation;
		char *output_name;
		struct wlr_fbox box;
		enum lab_rotation rotation;
		uint16_t button_map_count;
		struct button_map_entry button_map[BUTTON_MAP_MAX];
	} tablet;
	struct tablet_tool_config {
		enum lab_motion motion;
		double relative_motion_sensitivity;
		double min_pressure;
		double max_pressure;
	} tablet_tool;

	/* libinput */
	struct wl_list libinput_categories;

	/* resistance */
	int screen_edge_strength;
	int window_edge_strength;
	int unsnap_threshold;
	int unmaximize_threshold;

	/* window snapping */
	int snap_edge_range_inner;
	int snap_edge_range_outer;
	int snap_edge_corner_range;
	bool snap_overlay_enabled;
	bool snap_overlay_on_top;
	int snap_overlay_delay_inner;
	int snap_overlay_delay_outer;
	bool snap_top_maximize;

	/* Compact un-maximize: cap restored size to % of usable area */
	bool unmaximize_compact;
	int unmaximize_max_width;   /* percent of usable area, 1-100 */
	int unmaximize_max_height;  /* percent of usable area, 1-100 */
	/* Ignore client minimum size (xdg min_size / ICCCM) and clip instead */
	bool ignore_min_size;
	enum tiling_events_mode snap_tiling_events_mode;

	enum resize_indicator_mode resize_indicator;
	bool resize_draw_contents;
	int resize_corner_range;
	int resize_minimum_area;

	struct {
		int popuptime;
		int min_nr_workspaces;
		char *initial_workspace_name;
		char *prefix;
		struct wl_list workspaces;  /* struct workspace_config.link */
	} workspace_config;

	/* Regions */
	struct wl_list regions;  /* struct region.link */
	bool regions_drop_indicator;

	/* Window Switcher */
	struct {
		bool preview;
		bool outlines;
		bool unshade;
		enum window_switcher_order order;
		enum cycle_workspace_filter workspace_filter; /* deprecated */
		struct {
			bool show;
			enum cycle_osd_style style;
			enum cycle_output_filter output_filter;
			char *thumbnail_label_format;
			struct wl_list fields;  /* struct cycle_osd_field.link */
		} osd;
	} window_switcher;

	struct wl_list window_rules; /* struct window_rule.link */

	/* Menu */
	unsigned int menu_ignore_button_release_period;
	bool menu_show_icons;

	/* Magnifier */
	int mag_width;
	int mag_height;
	float mag_scale;
	float mag_increment;
	bool mag_filter;

	/* Background blur (ext-background-effect-v1) */
	struct blur_config blur;
	/* [rain-glass] */
	struct rain_config rain;
	/* [snow-glass] */
	struct snow_config snow;
	/* [paper-mode] */
	struct paper_config paper;

	/* Window animations */
	struct {
		enum minimize_animation_style {
			MINIMIZE_ANIM_WINDOWS = 0,
			MINIMIZE_ANIM_MACOS,
			MINIMIZE_ANIM_CLASSIC,
			MINIMIZE_ANIM_OFF,
		} minimize_style;
		/* Duration in ms (0 = style default) */
		int minimize_duration_ms;
	} animations;
};

/* defined in main.c */
extern struct rcxml rc;

void rcxml_read(const char *filename);
void rcxml_finish(void);

/*
 * Parse the child <action> nodes and append them to the list.
 * FIXME: move this function to somewhere else.
 */
void append_parsed_actions(xmlNode *node, struct wl_list *list);

uint32_t parse_privileged_interface(const char *name);

#endif /* LABWC_RCXML_H */
