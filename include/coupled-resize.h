/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef LABWC_COUPLED_RESIZE_H
#define LABWC_COUPLED_RESIZE_H

#include <stdbool.h>
#include "common/edge.h"

struct cursor_context;
struct view;

/**
 * coupled_resize_begin() - Try to start a coupled tiled resize.
 * @view: grabbed view being resized
 * @edges: resize edges requested on @view
 * @keep_tiled: set to true if @view should keep its tiled state
 *
 * Returns true if at least one coupled peer view was found.
 */
bool coupled_resize_begin(struct view *view, enum lab_edge edges,
	bool *keep_tiled);

bool coupled_resize_active(void);
void coupled_resize_process(double dx, double dy);
void coupled_resize_finish_outlines(void);
void coupled_resize_end(void);
bool coupled_resize_view_edge(struct view *view, enum lab_edge edge);

/**
 * coupled_resize_gap_context() - Hit-test empty gap between coupled tiled views.
 */
bool coupled_resize_gap_context(double x, double y, struct cursor_context *ctx);

#endif /* LABWC_COUPLED_RESIZE_H */
