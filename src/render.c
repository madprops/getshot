/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"

/* The palette: bone for linework, dried blood for the jewels, ink for
 * anything that has to sit behind them. */
#define BONE 0.905, 0.855, 0.745
#define BLOOD 0.70, 0.06, 0.14
#define EMBER 0.93, 0.30, 0.28
#define INK 0.035, 0.028, 0.045

static const char *const hint_parts[] = {
	"DRAG TO SELECT",
	"SPACE TO MOVE",
	"ESC TO CANCEL",
};

#define HINT_COUNT ((int)(sizeof(hint_parts) / sizeof(hint_parts[0])))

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

/* A small blood-red gem with a bone rim. */
static void jewel(cairo_t *cr, const struct render_state *s, double cx, double cy, double r) {
	double lw = line_width(s);

	lozenge(cr, cx, cy, r + lw, r + lw);
	cairo_set_source_rgba(cr, INK, 0.75);
	cairo_fill(cr);

	lozenge(cr, cx, cy, r, r);
	cairo_set_source_rgb(cr, BLOOD);
	cairo_fill_preserve(cr);
	cairo_set_source_rgb(cr, BONE);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);

	/* A glint on the upper left facet. */
	cairo_move_to(cr, cx - r * 0.45, cy - r * 0.05);
	cairo_line_to(cr, cx - r * 0.05, cy - r * 0.45);
	cairo_set_source_rgba(cr, EMBER, 0.9);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);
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

	cairo_select_font_face(cr, s->font ? s->font : "serif",
		CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);

	cairo_set_font_size(cr, size);
}

static int utf8_len(unsigned char c) {
	if (c < 0x80) {
		return 1;
	}

	if ((c & 0xe0) == 0xc0) {
		return 2;
	}

	if ((c & 0xf0) == 0xe0) {
		return 3;
	}

	return 4;
}

/* Measures, and optionally draws, text with extra space between the
 * letters. Returns the width without the trailing gap. */
static double tracked_text(cairo_t *cr, const char *text, double tracking,
		bool draw, double x, double y) {
	double w = 0.0;
	bool any = false;

	while (*text) {
		char glyph[8] = {0};
		int n = utf8_len((unsigned char)*text);

		for (int i = 0; i < n && text[i]; i++) {
			glyph[i] = text[i];
		}

		cairo_text_extents_t ext;
		cairo_text_extents(cr, glyph, &ext);

		if (draw) {
			cairo_move_to(cr, x + w, y);
			cairo_show_text(cr, glyph);
		}

		w += ext.x_advance + tracking;
		text += strlen(glyph);
		any = true;
	}

	return any ? w - tracking : 0.0;
}

/* ------------------------------------------------------------------------
 * Plaques: the pointed dark tablets that carry text
 * --------------------------------------------------------------------- */

struct plaque {
	double x, y, w, h; /* outer box, tips included */
	double size, tracking, gap, pad, tip;
	double widths[4];
	int count;
};

static struct plaque plaque_measure(cairo_t *cr, const struct render_state *s,
		const char *const *parts, int count, double size, double tracking) {
	double u = s->scale;
	struct plaque p = {
		.size = size * u,
		.tracking = tracking * u,
		.gap = 24.0 * u,
		.pad = 9.0 * u,
		.count = count > 4 ? 4 : count,
	};

	set_font(cr, s, p.size);

	double content = 0.0;

	for (int i = 0; i < p.count; i++) {
		p.widths[i] = tracked_text(cr, parts[i], p.tracking, false, 0, 0);
		content += p.widths[i];
	}

	content += p.gap * (p.count - 1);
	p.h = floor(p.size * 2.1);
	p.tip = floor(p.h * 0.5);
	p.w = ceil(content + 2.0 * (p.pad + p.tip));
	return p;
}

static void plaque_path(cairo_t *cr, const struct plaque *p, double inset) {
	double x0 = p->x + inset * 1.6, x1 = p->x + p->w - inset * 1.6;
	double y0 = p->y + inset, y1 = p->y + p->h - inset;
	double ym = p->y + p->h * 0.5;
	double tip = p->tip - inset * 0.6;

	cairo_move_to(cr, x0 + tip, y0);
	cairo_line_to(cr, x1 - tip, y0);
	cairo_line_to(cr, x1, ym);
	cairo_line_to(cr, x1 - tip, y1);
	cairo_line_to(cr, x0 + tip, y1);
	cairo_line_to(cr, x0, ym);
	cairo_close_path(cr);
}

static void plaque_draw(cairo_t *cr, const struct render_state *s,
		const struct plaque *p, const char *const *parts) {
	double u = s->scale, lw = line_width(s);
	double ym = p->y + p->h * 0.5;

	plaque_path(cr, p, 0.5 * lw);
	cairo_set_source_rgba(cr, INK, 0.90);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, BONE, 0.85);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);

	plaque_path(cr, p, 0.5 * lw + 3.0 * u);
	cairo_set_source_rgba(cr, BONE, 0.22);
	cairo_set_line_width(cr, lw);
	cairo_stroke(cr);

	jewel(cr, s, p->x + 0.5 * lw, ym, 3.2 * u);
	jewel(cr, s, p->x + p->w - 0.5 * lw, ym, 3.2 * u);

	set_font(cr, s, p->size);

	double x = p->x + p->tip + p->pad;
	double baseline = ym + p->size * 0.36;

	for (int i = 0; i < p->count; i++) {
		cairo_set_source_rgb(cr, BONE);
		tracked_text(cr, parts[i], p->tracking, true, x, baseline);
		x += p->widths[i];

		if (i + 1 < p->count) {
			lozenge(cr, x + p->gap * 0.5, ym, 2.6 * u, 2.6 * u);
			cairo_set_source_rgb(cr, BLOOD);
			cairo_fill(cr);
			x += p->gap;
		}
	}
}

static void plaque_bounds(struct rectlist *list, const struct render_state *s,
		const struct plaque *p) {
	double m = 6.0 * s->scale + 2.0;
	add_rect(list, s, p->x - m, p->y - m, p->w + 2.0 * m, p->h + 2.0 * m);
}

/* ------------------------------------------------------------------------
 * Hover: the reticle and its guides
 * --------------------------------------------------------------------- */

static struct plaque hint_plaque(cairo_t *cr, const struct render_state *s) {
	struct plaque p = plaque_measure(cr, s, hint_parts, HINT_COUNT, 10.0, 2.2);
	p.x = floor((s->width - p.w) * 0.5);
	p.y = floor(s->height - 64.0 * s->scale - p.h);
	return p;
}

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

	struct plaque p = hint_plaque(cr, s);
	plaque_draw(cr, s, &p, hint_parts);
}

static void hover_bounds(cairo_t *cr, const struct render_state *s, struct rectlist *out) {
	double lw = line_width(s), m = 24.0 * s->scale + 4.0;
	double x = floor(s->hover_x), y = floor(s->hover_y);

	add_rect(out, s, 0, y - lw - 1, s->width, 2 * lw + 3);
	add_rect(out, s, x - lw - 1, 0, 2 * lw + 3, s->height);
	add_rect(out, s, x - m, y - m, 2 * m, 2 * m);

	struct plaque p = hint_plaque(cr, s);
	plaque_bounds(out, s, &p);
}

/* ------------------------------------------------------------------------
 * Selection: the frame, its studs, and the size plaque
 * --------------------------------------------------------------------- */

static double frame_margin(const struct render_state *s) {
	return 6.0 * s->scale + 4.0;
}

static struct plaque size_plaque(cairo_t *cr, const struct render_state *s, char *text, size_t len) {
	snprintf(text, len, "%d \303\227 %d", s->sel.w, s->sel.h);

	const char *parts[] = { text };
	struct plaque p = plaque_measure(cr, s, parts, 1, 12.5, 1.4);
	double u = s->scale, room = 13.0 * u;

	p.x = floor(s->sel.x + (s->sel.w - p.w) * 0.5);
	p.y = s->sel.y + s->sel.h + room;

	if (p.y + p.h > s->height - 6.0 * u) {
		p.y = s->sel.y - room - p.h;
	}

	if (p.y < 6.0 * u) {
		p.y = s->sel.y + s->sel.h - room - p.h;
	}

	double max_x = s->width - p.w - 8.0 * u;

	if (p.x > max_x) {
		p.x = max_x;
	}

	if (p.x < 8.0 * u) {
		p.x = 8.0 * u;
	}

	p.x = floor(p.x);
	p.y = floor(p.y);
	return p;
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
	struct plaque p = size_plaque(cr, s, text, sizeof(text));
	const char *parts[] = { text };
	plaque_draw(cr, s, &p, parts);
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
	struct plaque p = size_plaque(cr, s, text, sizeof(text));
	plaque_bounds(out, s, &p);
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
		hover_bounds(cr, s, out);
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
