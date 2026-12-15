/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"

/* The palette: bone for linework, dried blood for the thorns, ink for
 * anything that has to sit behind them. */
#define BONE 0.905, 0.855, 0.745
#define BLOOD 0.70, 0.06, 0.14
#define INK 0.035, 0.028, 0.045

/* The size tab keeps to itself: flat, dark and warm. */
#define TAB_TOP 0.157, 0.157, 0.157
#define TAB_BOTTOM 0.114, 0.125, 0.129
#define TAB_BORDER 0.314, 0.286, 0.271
#define TAB_TEXT 0.922, 0.859, 0.698

/* ------------------------------------------------------------------------
 * Backdrop
 * --------------------------------------------------------------------- */

void render_backdrop(const struct image *shot, uint32_t *dst) {
	int w = shot->width, h = shot->height;
	uint16_t *vx = malloc((size_t)w * sizeof(uint16_t));
	uint16_t *vy = malloc((size_t)h * sizeof(uint16_t));

	if (!vx || !vy) {
		free(vx);
		free(vy);
		memcpy(dst, shot->px, (size_t)w * h * 4);
		return;
	}

	/* A separable vignette: each axis falls off towards its edges and the
	 * two are multiplied, which keeps the corners the darkest. */
	for (int x = 0; x < w; x++) {
		double d = (x + 0.5) / w * 2.0 - 1.0;
		vx[x] = (uint16_t)(256.0 * (1.0 - 0.30 * d * d * d * d));
	}

	for (int y = 0; y < h; y++) {
		double d = (y + 0.5) / h * 2.0 - 1.0;
		vy[y] = (uint16_t)(256.0 * (1.0 - 0.30 * d * d * d * d));
	}

	for (int y = 0; y < h; y++) {
		const uint32_t *src = shot->px + (size_t)y * w;
		uint32_t *out = dst + (size_t)y * w;

		for (int x = 0; x < w; x++) {
			uint32_t p = src[x];
			uint32_t r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
			uint32_t lum = (r * 77 + g * 150 + b * 29) >> 8;

			/* Drain most of the colour... */
			r = (lum * 176 + r * 80) >> 8;
			g = (lum * 176 + g * 80) >> 8;
			b = (lum * 176 + b * 80) >> 8;

			/* ...then sink it into a cold dark, a touch violet. */
			uint32_t v = ((uint32_t)vx[x] * vy[y]) >> 8;
			r = (r * 100 * v) >> 16;
			g = (g * 94 * v) >> 16;
			b = (b * 116 * v) >> 16;

			out[x] = 0xff000000u | (r << 16) | (g << 8) | b;
		}
	}

	free(vx);
	free(vy);
}

/* ------------------------------------------------------------------------
 * Small drawing helpers
 * --------------------------------------------------------------------- */

static double line_width(const struct render_state *s) {
	double lw = floor(s->scale + 0.5);
	return lw < 1.0 ? 1.0 : lw;
}

static void lozenge(cairo_t *cr, double cx, double cy, double rx, double ry) {
	cairo_move_to(cr, cx, cy - ry);
	cairo_line_to(cr, cx + rx, cy);
	cairo_line_to(cr, cx, cy + ry);
	cairo_line_to(cr, cx - rx, cy);
	cairo_close_path(cr);
}

static void add_rect(struct rectlist *list, const struct render_state *s,
		double x, double y, double w, double h) {
	int x0 = clampi((int)floor(x), 0, s->width);
	int y0 = clampi((int)floor(y), 0, s->height);
	int x1 = clampi((int)ceil(x + w), 0, s->width);
	int y1 = clampi((int)ceil(y + h), 0, s->height);

	if (x1 <= x0 || y1 <= y0 || list->n >= RECTLIST_MAX) {
		return;
	}

	list->r[list->n++] = (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

/* ------------------------------------------------------------------------
 * Text
 * --------------------------------------------------------------------- */

static void set_font(cairo_t *cr, const struct render_state *s, double size) {
	cairo_font_options_t *opts = cairo_font_options_create();
	cairo_font_options_set_antialias(opts, CAIRO_ANTIALIAS_GRAY);
	cairo_font_options_set_hint_style(opts, CAIRO_HINT_STYLE_SLIGHT);
	cairo_font_options_set_hint_metrics(opts, CAIRO_HINT_METRICS_OFF);
	cairo_set_font_options(cr, opts);
	cairo_font_options_destroy(opts);

	cairo_select_font_face(cr, s->font ? s->font : "monospace",
		CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);

	cairo_set_font_size(cr, size);
}

/* ------------------------------------------------------------------------
 * Hover: the reticle and its guides
 * --------------------------------------------------------------------- */

static void hover_draw(cairo_t *cr, const struct render_state *s) {
	double u = s->scale, lw = line_width(s);
	double off = fmod(lw, 2.0) > 0.5 ? 0.5 : 0.0;
	double x = floor(s->hover_x) + off, y = floor(s->hover_y) + off;
	double gap = 17.0 * u, r = 10.0 * u;

	cairo_set_line_width(cr, lw);
	cairo_set_source_rgba(cr, BONE, 0.30);
	cairo_move_to(cr, 0, y);
	cairo_line_to(cr, x - gap, y);
	cairo_move_to(cr, x + gap, y);
	cairo_line_to(cr, s->width, y);
	cairo_move_to(cr, x, 0);
	cairo_line_to(cr, x, y - gap);
	cairo_move_to(cr, x, y + gap);
	cairo_line_to(cr, x, s->height);
	cairo_stroke(cr);

	lozenge(cr, x, y, r, r);
	cairo_set_source_rgba(cr, INK, 0.6);
	cairo_set_line_width(cr, 3.0 * lw);
	cairo_stroke_preserve(cr);
	cairo_set_source_rgba(cr, BONE, 0.9);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);

	/* Four small thorns where the guides meet the reticle. */
	static const int dirs[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };

	for (int i = 0; i < 4; i++) {
		double dx = dirs[i][0], dy = dirs[i][1];
		double bx = x + dx * (gap + 5.0 * u), by = y + dy * (gap + 5.0 * u);

		cairo_move_to(cr, x + dx * (gap - 3.0 * u), y + dy * (gap - 3.0 * u));
		cairo_line_to(cr, bx + dy * 1.6 * u, by + dx * 1.6 * u);
		cairo_line_to(cr, bx - dy * 1.6 * u, by - dx * 1.6 * u);
		cairo_close_path(cr);
	}

	cairo_set_source_rgb(cr, BLOOD);
	cairo_fill(cr);
}

static void hover_bounds(const struct render_state *s, struct rectlist *out) {
	double lw = line_width(s), m = 24.0 * s->scale + 4.0;
	double x = floor(s->hover_x), y = floor(s->hover_y);

	add_rect(out, s, 0, y - lw - 1, s->width, 2 * lw + 3);
	add_rect(out, s, x - lw - 1, 0, 2 * lw + 3, s->height);
	add_rect(out, s, x - m, y - m, 2 * m, 2 * m);
}

/* ------------------------------------------------------------------------
 * Selection: the frame, its studs, and the size tab
 * --------------------------------------------------------------------- */

static double frame_margin(const struct render_state *s) {
	return 6.0 * s->scale + 4.0;
}

/* The size tab: a flat dark label sitting on the top left corner of the
 * frame, the way a Haiku window carries its title. */
struct tab {
	double x, y, w, h;
	double size, pad, baseline;
};

static struct tab size_tab(cairo_t *cr, const struct render_state *s, char *text, size_t len) {
	snprintf(text, len, "%d \303\227 %d", s->sel.w, s->sel.h);

	double u = s->scale, lw = line_width(s);
	struct tab t = {
		.size = floor(13.0 * u),
		.pad = floor(5.0 * u),
		.h = floor(22.0 * u),
	};

	set_font(cr, s, t.size);

	cairo_text_extents_t text_ext;
	cairo_font_extents_t font_ext;

	cairo_text_extents(cr, text, &text_ext);
	cairo_font_extents(cr, &font_ext);

	t.w = ceil(text_ext.x_advance) + 2.0 * t.pad + 2.0 * lw;

	/* Standing on the frame, flush with its left edge. When the selection
	 * starts too close to the top of the screen for that, the tab hangs
	 * under the bottom left corner instead, and only when there is no room
	 * there either does it go inside, in the top left corner. */
	t.x = s->sel.x - lw;
	t.y = s->sel.y - lw - t.h;

	if (t.y < 0) {
		t.y = s->sel.y + s->sel.h + lw;
	}

	if (t.y + t.h > s->height) {
		t.y = s->sel.y - lw;
	}

	if (t.x > s->width - t.w) {
		t.x = s->width - t.w;
	}

	if (t.x < 0) {
		t.x = 0;
	}

	t.baseline = floor(t.y + (t.h + font_ext.ascent - font_ext.descent) * 0.5);
	return t;
}

static void tab_draw(cairo_t *cr, const struct render_state *s, const struct tab *t,
		const char *text) {
	double lw = line_width(s);
	cairo_pattern_t *fill = cairo_pattern_create_linear(0, t->y, 0, t->y + t->h);

	cairo_pattern_add_color_stop_rgb(fill, 0.0, TAB_TOP);
	cairo_pattern_add_color_stop_rgb(fill, 1.0, TAB_BOTTOM);
	cairo_rectangle(cr, t->x, t->y, t->w, t->h);
	cairo_set_source(cr, fill);
	cairo_fill(cr);
	cairo_pattern_destroy(fill);

	cairo_rectangle(cr, t->x + lw * 0.5, t->y + lw * 0.5, t->w - lw, t->h - lw);
	cairo_set_source_rgb(cr, TAB_BORDER);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);

	set_font(cr, s, t->size);
	cairo_set_source_rgb(cr, TAB_TEXT);
	cairo_move_to(cr, t->x + lw + t->pad, t->baseline);
	cairo_show_text(cr, text);
}


static void selection_draw(cairo_t *cr, const struct render_state *s) {
	double u = s->scale, lw = line_width(s);
	double x = s->sel.x, y = s->sel.y, w = s->sel.w, h = s->sel.h;

	/* The selection itself: the screenshot, undimmed. */
	cairo_set_source_surface(cr, s->bright, 0, 0);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);

	/* Faint guides that carry each edge out to the ends of the screen. */
	double g0x = x - lw * 0.5, g1x = x + w + lw * 0.5;
	double g0y = y - lw * 0.5, g1y = y + h + lw * 0.5;

	cairo_set_line_width(cr, lw);
	cairo_set_source_rgba(cr, BONE, 0.13);
	cairo_move_to(cr, 0, g0y);
	cairo_line_to(cr, s->width, g0y);
	cairo_move_to(cr, 0, g1y);
	cairo_line_to(cr, s->width, g1y);
	cairo_move_to(cr, g0x, 0);
	cairo_line_to(cr, g0x, s->height);
	cairo_move_to(cr, g1x, 0);
	cairo_line_to(cr, g1x, s->height);
	cairo_stroke(cr);

	/* The frame sits just outside the selected pixels, never on them. */
	cairo_rectangle(cr, x - lw * 1.5, y - lw * 1.5, w + lw * 3.0, h + lw * 3.0);
	cairo_set_source_rgba(cr, INK, 0.65);
	cairo_stroke(cr);

	cairo_rectangle(cr, x - lw * 0.5, y - lw * 0.5, w + lw, h + lw);
	cairo_set_source_rgb(cr, BONE);
	cairo_stroke(cr);

	/* Studs at the middle of every edge that is long enough to carry one. */
	double stud = 3.0 * u;

	if (w >= 150.0 * u) {
		for (int i = 0; i < 2; i++) {
			double sy = i == 0 ? g0y : g1y;
			lozenge(cr, x + w * 0.5, sy, stud + lw, stud + lw);
			cairo_set_source_rgba(cr, INK, 0.7);
			cairo_fill(cr);
			lozenge(cr, x + w * 0.5, sy, stud, stud);
			cairo_set_source_rgb(cr, BONE);
			cairo_fill(cr);
		}
	}

	if (h >= 150.0 * u) {
		for (int i = 0; i < 2; i++) {
			double sx = i == 0 ? g0x : g1x;
			lozenge(cr, sx, y + h * 0.5, stud + lw, stud + lw);
			cairo_set_source_rgba(cr, INK, 0.7);
			cairo_fill(cr);
			lozenge(cr, sx, y + h * 0.5, stud, stud);
			cairo_set_source_rgb(cr, BONE);
			cairo_fill(cr);
		}
	}

	char text[64];
	struct tab t = size_tab(cr, s, text, sizeof(text));
	tab_draw(cr, s, &t, text);
}

static void selection_bounds(cairo_t *cr, const struct render_state *s, struct rectlist *out) {
	double lw = line_width(s), m = frame_margin(s);
	double x = s->sel.x, y = s->sel.y, w = s->sel.w, h = s->sel.h;

	add_rect(out, s, x - m, y - m, w + 2 * m, h + 2 * m);
	add_rect(out, s, 0, y - lw - 1, s->width, lw + 2);
	add_rect(out, s, 0, y + h - 1, s->width, lw + 2);
	add_rect(out, s, x - lw - 1, 0, lw + 2, s->height);
	add_rect(out, s, x + w - 1, 0, lw + 2, s->height);

	char text[64];
	struct tab t = size_tab(cr, s, text, sizeof(text));
	add_rect(out, s, t.x - 1, t.y - 1, t.w + 2, t.h + 2);
}

/* ------------------------------------------------------------------------
 * Entry points
 * --------------------------------------------------------------------- */

void render_bounds(cairo_t *cr, const struct render_state *s, struct rectlist *out) {
	out->n = 0;

	if (s->selecting) {
		selection_bounds(cr, s, out);
	}
	else if (s->hover) {
		hover_bounds(s, out);
	}
}

void render_draw(cairo_t *cr, const struct render_state *s) {
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_set_antialias(cr, CAIRO_ANTIALIAS_DEFAULT);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);

	if (s->selecting) {
		selection_draw(cr, s);
	}
	else if (s->hover) {
		hover_draw(cr, s);
	}
}
