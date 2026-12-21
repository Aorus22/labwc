/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_BLUR_H
#define LABWC_BLUR_H

#include <stdbool.h>

void blur_init(void);
/* [rain-glass] */
void rain_update_timer(void);
/* [snow-glass] */
void snow_update_timer(void);
void blur_reconfigure(void);
void blur_finish(void);

/*
 * Apply a "key=value&key=value" query from the aorus-labwc-action socket and refresh
 * the scene. Used by the DMS settings UI.
 */
bool blur_apply_query(const char *query);

#endif /* LABWC_BLUR_H */
