/* SPDX-License-Identifier: GPL-3.0-or-later */

/* Renders the region overlay to PNG files without touching the screen, so
 * its look can be worked on from a terminal. Not installed.
 *
 * Usage: getshot-preview OUTPUT_DIR [SCALE] [FONT] */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"
#include "render.h"

void complain(const char *fmt, ...) {
	va_list args;

	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);
	fputc('\n', stderr);
}

/* Something desktop-like to select from: a wallpaper gradient, two windows
 * with rows of pretend text, a panel along the bottom. */
static struct image *fake_desktop(int w, int h) {
	struct image *img = image_new(w, h);

	if (!img) {
		return NULL;
	}

	cairo_surface_t *surface = cairo_image_surface_create_for_data(
		(unsigned char *)img->px, CAIRO_FORMAT_RGB24, w, h, w * 4);

	cairo_t *cr = cairo_create(surface);
	cairo_pattern_t *sky = cairo_pattern_create_linear(0, 0, w, h);

	cairo_pattern_add_color_stop_rgb(sky, 0.0, 0.16, 0.36, 0.62);
	cairo_pattern_add_color_stop_rgb(sky, 0.6, 0.78, 0.46, 0.34);
	cairo_pattern_add_color_stop_rgb(sky, 1.0, 0.95, 0.80, 0.45);
	cairo_set_source(cr, sky);
	cairo_paint(cr);
	cairo_pattern_destroy(sky);

	double wins[2][4] = {
		{ 0.08 * w, 0.10 * h, 0.46 * w, 0.62 * h },
		{ 0.48 * w, 0.26 * h, 0.44 * w, 0.56 * h },
	};

	for (int i = 0; i < 2; i++) {
		double x = wins[i][0], y = wins[i][1], ww = wins[i][2], wh = wins[i][3];
		double bar = 0.04 * h;

		cairo_set_source_rgb(cr, i ? 0.97 : 0.13, i ? 0.97 : 0.14, i ? 0.96 : 0.17);
		cairo_rectangle(cr, x, y, ww, wh);
		cairo_fill(cr);

		cairo_set_source_rgb(cr, i ? 0.86 : 0.20, i ? 0.87 : 0.22, i ? 0.90 : 0.27);
		cairo_rectangle(cr, x, y, ww, bar);
		cairo_fill(cr);

		for (int row = 0; row < 14; row++) {
			double len = ww * (0.30 + 0.55 * fabs(sin(row * 1.7 + i)));

			cairo_set_source_rgb(cr,
				i ? 0.25 : 0.55 + 0.3 * (row % 3 == 0),
				i ? 0.27 : 0.70,
				i ? 0.33 : 0.60 + 0.3 * (row % 4 == 1));

			cairo_rectangle(cr, x + 0.03 * ww, y + bar * 1.6 + row * 0.033 * h, len, 0.012 * h);
			cairo_fill(cr);
		}
	}

	cairo_set_source_rgb(cr, 0.10, 0.10, 0.12);
	cairo_rectangle(cr, 0, h - 0.05 * h, w, 0.05 * h);
	cairo_fill(cr);

	cairo_destroy(cr);
	cairo_surface_destroy(surface);
	image_make_opaque(img);
	return img;
}

static int shoot(const char *dir, const char *name, const struct image *shot,
		const uint32_t *backdrop, struct render_state *state, const struct rect *crop) {
	int w = shot->width, h = shot->height;
	uint32_t *canvas = malloc((size_t)w * h * 4);

	if (!canvas) {
		return 1;
	}

	memcpy(canvas, backdrop, (size_t)w * h * 4);

	cairo_surface_t *surface = cairo_image_surface_create_for_data(
		(unsigned char *)canvas, CAIRO_FORMAT_RGB24, w, h, w * 4);

	cairo_t *cr = cairo_create(surface);
	struct rectlist bounds;

	render_bounds(cr, state, &bounds);

	/* Clip exactly as the real overlay does, so anything drawn outside the
	 * declared bounds is missing here too. */
	for (int i = 0; i < bounds.n; i++) {
		cairo_rectangle(cr, bounds.r[i].x, bounds.r[i].y, bounds.r[i].w, bounds.r[i].h);
	}

	cairo_clip(cr);
	render_draw(cr, state);
	cairo_destroy(cr);

	char path[4096];
	snprintf(path, sizeof(path), "%s/%s.png", dir, name);

	cairo_surface_t *view = crop ?
		cairo_surface_create_for_rectangle(surface, crop->x, crop->y, crop->w, crop->h) :
		cairo_surface_reference(surface);

	cairo_status_t status = cairo_surface_write_to_png(view, path);
	cairo_surface_destroy(view);
	cairo_surface_destroy(surface);
	free(canvas);

	if (status != CAIRO_STATUS_SUCCESS) {
		fprintf(stderr, "%s: %s\n", path, cairo_status_to_string(status));
		return 1;
	}

	printf("%s\n", path);
	return 0;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: %s OUTPUT_DIR [SCALE] [FONT]\n", argv[0]);
		return 1;
	}

	double scale = argc > 2 ? atof(argv[2]) : 1.0;
	const char *font = argc > 3 ? argv[3] : NULL;

	if (scale < 0.5 || scale > 4.0) {
		scale = 1.0;
	}

	int w = (int)(1280 * scale), h = (int)(720 * scale);
	struct image *shot = fake_desktop(w, h);
	uint32_t *backdrop = shot ? malloc((size_t)w * h * 4) : NULL;

	if (!backdrop) {
		return 1;
	}

	render_backdrop(shot, backdrop);

	cairo_surface_t *bright = cairo_image_surface_create_for_data(
		(unsigned char *)shot->px, CAIRO_FORMAT_RGB24, w, h, w * 4);

	struct render_state base = {
		.width = w, .height = h, .scale = scale, .bright = bright, .font = font,
	};

	int failed = 0;
	struct render_state s;

	s = base;
	s.hover = true;
	s.hover_x = 0.42 * w;
	s.hover_y = 0.40 * h;
	failed |= shoot(argv[1], "hover", shot, backdrop, &s, NULL);

	s = base;
	s.selecting = true;
	s.sel = (struct rect){ (int)(0.30 * w), (int)(0.22 * h), (int)(0.42 * w), (int)(0.46 * h) };
	failed |= shoot(argv[1], "select", shot, backdrop, &s, NULL);

	s = base;
	s.selecting = true;
	s.sel = (struct rect){ (int)(0.62 * w), (int)(0.70 * h), (int)(0.07 * w), (int)(0.28 * h) };
	failed |= shoot(argv[1], "edge", shot, backdrop, &s, NULL);

	s = base;
	s.selecting = true;
	s.sel = (struct rect){ (int)(0.50 * w), (int)(0.50 * h), (int)(22 * scale), (int)(14 * scale) };
	failed |= shoot(argv[1], "tiny", shot, backdrop, &s, NULL);

	/* The size tab's fallbacks: no room above, then no room below either. */
	s = base;
	s.selecting = true;
	s.sel = (struct rect){ (int)(0.20 * w), (int)(8 * scale), (int)(0.30 * w), (int)(0.40 * h) };
	failed |= shoot(argv[1], "top", shot, backdrop, &s, NULL);

	s = base;
	s.selecting = true;
	s.sel = (struct rect){ (int)(0.20 * w), (int)(8 * scale), (int)(0.30 * w), h - (int)(16 * scale) };
	failed |= shoot(argv[1], "tall", shot, backdrop, &s, NULL);

	/* Close-ups of the ornaments, where the detail can actually be judged. */
	struct rect corner = { (int)(0.30 * w - 150 * scale), (int)(0.22 * h - 90 * scale),
		(int)(420 * scale), (int)(240 * scale) };

	struct rect label = { (int)(0.51 * w - 210 * scale), (int)(0.68 * h - 150 * scale),
		(int)(420 * scale), (int)(240 * scale) };

	s = base;
	s.selecting = true;
	s.sel = (struct rect){ (int)(0.30 * w), (int)(0.22 * h), (int)(0.42 * w), (int)(0.46 * h) };
	failed |= shoot(argv[1], "detail-corner", shot, backdrop, &s, &corner);
	failed |= shoot(argv[1], "detail-label", shot, backdrop, &s, &label);

	cairo_surface_destroy(bright);
	free(backdrop);
	image_free(shot);
	return failed;
}
