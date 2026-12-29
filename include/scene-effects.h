/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_SCENE_EFFECTS_H
#define LABWC_SCENE_EFFECTS_H

void scene_effects_init(void);

/*
 * Change <paper>, <rain> or <snow> settings of the running session from
 * "name=value name=value ...". Returns NULL or an error message; valid settings
 * next to a bad one are still applied.
 */
const char *scene_effects_set_paper(char *args);
const char *scene_effects_set_rain(char *args);
const char *scene_effects_set_snow(char *args);

#endif /* LABWC_SCENE_EFFECTS_H */
