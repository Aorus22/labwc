// SPDX-License-Identifier: GPL-2.0-only
/*
 * Paper, rain and snow: from the <paper>, <rain> and <snow> config to the scene
 * shaders, at startup and live through the action socket.
 */
#define _POSIX_C_SOURCE 200809L
#include "scene-effects.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include "common/macros.h"
#include "common/parse-bool.h"
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"

#define FRAME_MS 16

/* One "name=value" setting; exactly one of the pointers is set */
struct setting {
	const char *name;
	bool *flag;
	float *number;
	float min, max;
	char *text;
	size_t text_size;
};

static const struct setting paper_settings[] = {
	{ "enabled", .flag = &rc.paper.enabled },
	{ "roughness", .number = &rc.paper.roughness, .min = 0, .max = 12 },
	{ "grain", .number = &rc.paper.grain, .min = 0, .max = 0.15f },
	{ "tape", .flag = &rc.paper.tape },
	{ "exclude", .text = rc.paper.exclude, .text_size = sizeof(rc.paper.exclude) },
};

static const struct setting rain_settings[] = {
	{ "enabled", .flag = &rc.rain.enabled },
	{ "animate", .flag = &rc.rain.animate },
	{ "intensity", .number = &rc.rain.intensity, .min = 0, .max = 1 },
	{ "dropSize", .number = &rc.rain.drop_size, .min = 4, .max = 36 },
	{ "dropSpeed", .number = &rc.rain.drop_speed, .min = 0, .max = 5 },
	{ "blurStrength", .number = &rc.rain.blur_strength, .min = 0, .max = 1 },
	{ "outdoorRain", .flag = &rc.rain.outdoor_rain },
	{ "windAngle", .number = &rc.rain.wind_angle, .min = -35, .max = 35 },
};

static const struct setting snow_settings[] = {
	{ "enabled", .flag = &rc.snow.enabled },
	{ "animate", .flag = &rc.snow.animate },
	{ "intensity", .number = &rc.snow.intensity, .min = 0, .max = 1 },
	{ "flakeSize", .number = &rc.snow.flake_size, .min = 2, .max = 16 },
	{ "fallSpeed", .number = &rc.snow.fall_speed, .min = 0, .max = 3 },
	{ "frostStrength", .number = &rc.snow.frost_strength, .min = 0, .max = 1 },
	{ "snowCap", .flag = &rc.snow.snow_cap },
	{ "snowCapHeight", .number = &rc.snow.snow_cap_height, .min = 2, .max = 20 },
	{ "outdoorSnow", .flag = &rc.snow.outdoor_snow },
	{ "windAngle", .number = &rc.snow.wind_angle, .min = -35, .max = 35 },
};

static struct wl_event_source *animation_timer;

static bool
rain_is_animated(void)
{
	return (rc.rain.enabled || rc.rain.outdoor_rain) && rc.rain.animate;
}

static bool
snow_is_animated(void)
{
	return (rc.snow.enabled || rc.snow.outdoor_snow) && rc.snow.animate;
}

static void
damage_outputs(void)
{
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (output->scene_output && output->wlr_output
				&& output->wlr_output->enabled) {
			wlr_damage_ring_add_whole(&output->scene_output->damage_ring);
			wlr_output_schedule_frame(output->wlr_output);
		}
	}
}

static int
handle_animation_timer(void *data)
{
	if (!rain_is_animated() && !snow_is_animated()) {
		return 0;
	}
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	float seconds = (float)(now.tv_sec % 10000) + (float)now.tv_nsec * 1e-9f;
	if (rain_is_animated()) {
		wlr_scene_set_rain_time(server.scene, seconds);
	}
	if (snow_is_animated()) {
		wlr_scene_set_snow_time(server.scene, seconds);
	}
	damage_outputs();
	wl_event_source_timer_update(animation_timer, FRAME_MS);
	return 0;
}

static void
apply(void)
{
	wlr_scene_set_paper_options(server.scene, &(struct wlr_scene_paper_options){
		.enabled = rc.paper.enabled,
		.roughness = rc.paper.roughness,
		.grain = rc.paper.grain,
		.tape = rc.paper.tape,
	});
	wlr_scene_set_rain_options(server.scene, &(struct wlr_scene_rain_options){
		.enabled = rc.rain.enabled,
		.animate = rc.rain.animate,
		.intensity = rc.rain.intensity,
		.drop_size = rc.rain.drop_size,
		.drop_speed = rc.rain.drop_speed,
		.blur_strength = rc.rain.blur_strength,
		.outdoor_rain = rc.rain.outdoor_rain,
		.wind_angle = rc.rain.wind_angle,
	});
	wlr_scene_set_snow_options(server.scene, &(struct wlr_scene_snow_options){
		.enabled = rc.snow.enabled,
		.animate = rc.snow.animate,
		.intensity = rc.snow.intensity,
		.flake_size = rc.snow.flake_size,
		.fall_speed = rc.snow.fall_speed,
		.frost_strength = rc.snow.frost_strength,
		.snow_cap = rc.snow.snow_cap,
		.snow_cap_height = rc.snow.snow_cap_height,
		.outdoor_snow = rc.snow.outdoor_snow,
		.wind_angle = rc.snow.wind_angle,
	});
	/* A delay of 0 disarms the timer: no wakeups while nothing moves */
	wl_event_source_timer_update(animation_timer,
		rain_is_animated() || snow_is_animated() ? FRAME_MS : 0);
}

static const char *
apply_settings(const struct setting *settings, size_t count, char *args)
{
	const char *error = NULL;
	char *saveptr = NULL;
	for (char *arg = strtok_r(args, " \t", &saveptr); arg;
			arg = strtok_r(NULL, " \t", &saveptr)) {
		char *value = strchr(arg, '=');
		if (!value) {
			error = "expected name=value";
			continue;
		}
		*value++ = '\0';

		const struct setting *setting = NULL;
		for (size_t i = 0; i < count; i++) {
			if (!strcmp(settings[i].name, arg)) {
				setting = &settings[i];
				break;
			}
		}
		if (!setting) {
			error = "unknown setting";
		} else if (setting->flag) {
			*setting->flag = !strcmp(value, "1") || parse_bool(value, false);
		} else if (setting->number) {
			*setting->number = MIN(MAX(strtof(value, NULL),
				setting->min), setting->max);
		} else {
			snprintf(setting->text, setting->text_size, "%s", value);
		}
	}
	apply();
	damage_outputs();
	return error;
}

const char *
scene_effects_set_paper(char *args)
{
	return apply_settings(paper_settings, ARRAY_SIZE(paper_settings), args);
}

const char *
scene_effects_set_rain(char *args)
{
	return apply_settings(rain_settings, ARRAY_SIZE(rain_settings), args);
}

const char *
scene_effects_set_snow(char *args)
{
	return apply_settings(snow_settings, ARRAY_SIZE(snow_settings), args);
}

void
scene_effects_init(void)
{
	animation_timer = wl_event_loop_add_timer(server.wl_event_loop,
		handle_animation_timer, NULL);
	apply();
}
