// SPDX-License-Identifier: GPL-2.0-only
#define _POSIX_C_SOURCE 200809L

#include "blur.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_ext_background_effect_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include "config/rcxml.h"
#include "labwc.h"
#include "output.h"

static struct wlr_scene_blur_options
blur_options_from_config(void)
{
	struct wlr_scene_blur_options options = {
		/* [force-transparency] */
		.force_transparency = rc.blur.force_transparency,
		.force_opacity = rc.blur.force_opacity > 0.0f ? rc.blur.force_opacity : 0.88f,
		.skip_maximized = rc.blur.skip_maximized,
		/*
		 * <radius>0</radius> from the settings sliders means "auto": a
		 * zero radius makes the two kawase taps collapse onto the same
		 * texel, so the pass would grade the backdrop without blurring it.
		 */
		.passes = rc.blur.passes > 0 ? rc.blur.passes : 2,
		.radius = rc.blur.radius > 0.5f ? rc.blur.radius : 1.5f,
		.noise = rc.blur.noise,
		.brightness = rc.blur.brightness,
		.contrast = rc.blur.contrast,
		.saturation = rc.blur.saturation,
		.tint_strength = rc.blur.tint_strength,
		.strength = rc.blur.strength,
		.edge_highlights = rc.blur.edge_highlights,
		.bezel = rc.blur.bezel,
		.thickness = rc.blur.thickness,
		.ior = rc.blur.ior,
		.dispersion = rc.blur.dispersion,
		.specular = rc.blur.specular,
		.specular_saturation = rc.blur.specular_saturation,
		.scale_ratio = rc.blur.scale_ratio,
		.inner_shadow_blur = rc.blur.inner_shadow_blur,
		.inner_shadow_spread = rc.blur.inner_shadow_spread,
		/*
		 * The settings slider "inner shadow" (0..1) is the opacity of the
		 * inner shadow; color, blur and spread come from rc.xml. Folding it
		 * into the alpha keeps the slider honest: 0 means no inner shadow at
		 * all, which is what the panel implies.
		 */
		.inner_shadow_color = {
			rc.blur.inner_shadow_color[0],
			rc.blur.inner_shadow_color[1],
			rc.blur.inner_shadow_color[2],
			rc.blur.inner_shadow_color[3] *
				(rc.blur.inner_shadow < 0.0f ? 0.0f :
				(rc.blur.inner_shadow > 1.0f ? 1.0f :
				rc.blur.inner_shadow)),
		},
		.refraction = rc.blur.refraction,
		.source = rc.blur.source == 1 ? WLR_SCENE_BLUR_SOURCE_WALLPAPER
			: WLR_SCENE_BLUR_SOURCE_BACKDROP,
		/* [tahoe-glass] */
		.clear_glass = rc.blur.clear_glass,
		.adaptive_tint = rc.blur.adaptive_tint,
		.adaptive_darken = rc.blur.adaptive_darken,
		.rim_crispness = rc.blur.rim_crispness,
		.rim_dynamic = rc.blur.rim_dynamic,
		.meniscus = rc.blur.meniscus,
		.top_sheen = rc.blur.top_sheen,
		.corner_radius = rc.blur.corner_radius,
	};
	memcpy(options.tint, rc.blur.tint, sizeof(options.tint));

	for (int i = 0; i < rc.blur.layers_len &&
			i < (int)(sizeof(options.blur_namespaces) /
				sizeof(options.blur_namespaces[0])); i++) {
		snprintf(options.blur_namespaces[i],
			sizeof(options.blur_namespaces[0]), "%s",
			rc.blur.layers[i]);
		options.blur_namespaces_len++;
	}
	for (int i = 0; i < rc.blur.apps_len &&
			i < (int)(sizeof(options.blur_apps) /
				sizeof(options.blur_apps[0])); i++) {
		snprintf(options.blur_apps[i],
			sizeof(options.blur_apps[0]), "%s",
			rc.blur.apps[i]);
		options.blur_apps_len++;
	}
	return options;
}

static void
blur_damage_all_outputs(void)
{
	struct output *output;
	wl_list_for_each(output, &server.outputs, link) {
		if (!output->scene_output) {
			continue;
		}
		wlr_damage_ring_add_whole(&output->scene_output->damage_ring);
		wlr_output_schedule_frame(output->wlr_output);
	}
}

void
blur_init(void)
{
	if (!rc.blur.enabled) {
		/* [force-transparency] apply even when blur itself is disabled */
		if (rc.blur.force_transparency) {
			struct wlr_scene_blur_options ft_opts = {
				.force_transparency = rc.blur.force_transparency,
				.force_opacity = rc.blur.force_opacity > 0.0f ? rc.blur.force_opacity : 0.88f,
				.skip_maximized = rc.blur.skip_maximized,
			};
			wlr_scene_set_blur_options(server.scene, &ft_opts);
		}
		return;
	}

	if (!server.renderer->features.blur) {
		wlr_log(WLR_INFO,
			"background blur disabled: renderer has no blur support");
		return;
	}

	server.background_effect = wlr_ext_background_effect_manager_v1_create(
		server.wl_display, 1,
		EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);
	if (!server.background_effect) {
		wlr_log(WLR_ERROR,
			"unable to create ext-background-effect manager");
		return;
	}

	struct wlr_scene_blur_options options = blur_options_from_config();
	wlr_scene_set_blur_options(server.scene, &options);

	wlr_log(WLR_INFO,
		"background blur enabled (preset '%s', passes %d, radius %.0f)",
		rc.blur.preset, rc.blur.passes, (double)rc.blur.radius);
}

void
blur_reconfigure(void)
{
	/* [force-transparency] apply even when background_effect or blur is disabled */
	struct wlr_scene_blur_options options = { 0 };
	if (rc.blur.enabled && server.background_effect) {
		options = blur_options_from_config();
	} else {
		options.force_transparency = rc.blur.force_transparency;
		options.force_opacity = rc.blur.force_opacity > 0.0f ? rc.blur.force_opacity : 0.88f;
		options.skip_maximized = rc.blur.skip_maximized;
	}
	wlr_scene_set_blur_options(server.scene, &options);
	blur_damage_all_outputs();
}

void
blur_finish(void)
{
	/* The manager itself is destroyed together with the display */
	server.background_effect = NULL;
}

static float
clamp_float(float value, float min, float max)
{
	if (value < min) {
		return min;
	}
	if (value > max) {
		return max;
	}
	return value;
}

static int
clamp_int(int value, int min, int max)
{
	if (value < min) {
		return min;
	}
	if (value > max) {
		return max;
	}
	return value;
}

/* Parse '#rrggbb' / 'rrggbb' from a live query into straight float RGBA. */
static bool
parse_query_color(const char *value, float color[4])
{
	if (!value) {
		return false;
	}
	if (*value == '#') {
		value++;
	}
	if (strlen(value) != 6) {
		return false;
	}
	float rgb[3];
	for (int i = 0; i < 3; i++) {
		char buf[3] = { value[i * 2], value[i * 2 + 1], '\0' };
		char *end = NULL;
		long channel = strtol(buf, &end, 16);
		if (!end || *end != '\0' || channel < 0 || channel > 255) {
			return false;
		}
		rgb[i] = (float)channel / 255.0f;
	}
	color[0] = rgb[0];
	color[1] = rgb[1];
	color[2] = rgb[2];
	color[3] = 1.0f;
	return true;
}

bool
blur_apply_query(const char *query)
{
	bool changed = false;

	char *copy = strdup(query);
	if (!copy) {
		return false;
	}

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

		if (!strcmp(key, "passes")) {
			rc.blur.passes = clamp_int(atoi(value), 0, 5);
		} else if (!strcmp(key, "radius")) {
			rc.blur.radius = clamp_float(atof(value), 0.0f, 128.0f);
		} else if (!strcmp(key, "noise")) {
			rc.blur.noise = clamp_float(atof(value), 0.0f, 0.2f);
		} else if (!strcmp(key, "brightness")) {
			rc.blur.brightness = clamp_float(atof(value), 0.5f, 1.5f);
		} else if (!strcmp(key, "contrast")) {
			rc.blur.contrast = clamp_float(atof(value), 0.5f, 1.5f);
		} else if (!strcmp(key, "saturation")) {
			rc.blur.saturation = clamp_float(atof(value), 0.0f, 2.0f);
		} else if (!strcmp(key, "strength")) {
			rc.blur.strength = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "tintStrength")) {
			rc.blur.tint_strength = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "bezel")) {
			rc.blur.bezel = clamp_float(atof(value), 0.0f, 128.0f);
		} else if (!strcmp(key, "thickness")) {
			rc.blur.thickness = clamp_float(atof(value), 0.0f, 256.0f);
		} else if (!strcmp(key, "ior")) {
			rc.blur.ior = clamp_float(atof(value), 1.0f, 4.0f);
		} else if (!strcmp(key, "dispersion")) {
			rc.blur.dispersion = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "specular")) {
			rc.blur.specular = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "specularSaturation")) {
			rc.blur.specular_saturation = clamp_float(atof(value), 1.0f, 8.0f);
		} else if (!strcmp(key, "innerShadow")) {
			rc.blur.inner_shadow = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "scaleRatio")) {
			rc.blur.scale_ratio = clamp_float(atof(value), 0.0f, 2.0f);
		} else if (!strcmp(key, "innerShadowBlur")) {
			rc.blur.inner_shadow_blur =
				clamp_float(atof(value), 0.0f, 128.0f);
		} else if (!strcmp(key, "innerShadowSpread")) {
			rc.blur.inner_shadow_spread =
				clamp_float(atof(value), -64.0f, 64.0f);
		} else if (!strcmp(key, "innerShadowColor")) {
			if (!parse_query_color(value,
					rc.blur.inner_shadow_color)) {
				continue;
			}
		/* [force-transparency] */
		} else if (!strcmp(key, "forceTransparency")) {
			rc.blur.force_transparency = !strcmp(value, "yes")
				|| !strcmp(value, "true") || !strcmp(value, "1");
		} else if (!strcmp(key, "forceOpacity")) {
			rc.blur.force_opacity = clamp_float(atof(value), 0.30f, 1.0f);
		} else if (!strcmp(key, "skipMaximized")) {
			rc.blur.skip_maximized = !strcmp(value, "yes")
				|| !strcmp(value, "true") || !strcmp(value, "1");
		} else if (!strcmp(key, "tint")) {
			if (!parse_query_color(value, rc.blur.tint)) {
				continue;
			}
		} else if (!strcmp(key, "edgeHighlights")) {
			rc.blur.edge_highlights = !strcmp(value, "yes")
				|| !strcmp(value, "true") || !strcmp(value, "1");
		} else if (!strcmp(key, "source")) {
			rc.blur.source = !strcmp(value, "wallpaper") ? 1 : 0;
		} else if (!strcmp(key, "refraction")) {
			rc.blur.refraction = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "clearGlass")) {
			rc.blur.clear_glass = !strcmp(value, "yes")
				|| !strcmp(value, "true") || !strcmp(value, "1");
		} else if (!strcmp(key, "adaptiveTint")) {
			rc.blur.adaptive_tint = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "adaptiveDarken")) {
			rc.blur.adaptive_darken = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "rimCrispness")) {
			rc.blur.rim_crispness = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "rimDynamic")) {
			rc.blur.rim_dynamic = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "meniscus")) {
			rc.blur.meniscus = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "topSheen")) {
			rc.blur.top_sheen = clamp_float(atof(value), 0.0f, 1.0f);
		} else if (!strcmp(key, "cornerRadius")) {
			rc.blur.corner_radius = clamp_float(atof(value), 0.0f, 64.0f);
		} else {
			continue;
		}
		changed = true;
	}

	free(copy);
	if (changed) {
		wlr_log(WLR_DEBUG, "blur: applied live parameters");
		blur_reconfigure();
	}
	return changed;
}
