/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GETSHOT_RENDER_H
#define GETSHOT_RENDER_H

#include <cairo.h>

#include "getshot.h"

/* Everything the region overlay looks like lives in render.c. It knows
 * nothing about X11: it draws one frame into a cairo context whose
 * target already holds the backdrop. All coordinates are buffer pixels. */

struct render_state {
	int width, height;       /* buffer size in pixels */
	double scale;            /* buffer pixels per logical pixel */
	cairo_surface_t *bright; /* the untouched screenshot */
	const char *font;

	bool hover;              /* pointer is here and nothing is being dragged */
	double hover_x, hover_y;

	bool selecting;
	struct rect sel;
};

/* Fills dst (width * height pixels) with the darkened, drained version of
 * the screenshot that sits behind the selection. */
void render_backdrop(const struct image *shot, uint32_t *dst);

/* Lists the areas render_draw() is going to touch for this state. */
void render_bounds(cairo_t *cr, const struct render_state *s, struct rectlist *out);

void render_draw(cairo_t *cr, const struct render_state *s);

#endif
