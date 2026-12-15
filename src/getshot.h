/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GETSHOT_H
#define GETSHOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct rect {
	int x, y, w, h;
};

#define RECTLIST_MAX 12

struct rectlist {
	int n;
	struct rect r[RECTLIST_MAX];
};

/* Pixels are premultiplied ARGB32 in native byte order (what cairo calls
 * CAIRO_FORMAT_ARGB32, and what a common X server stores). Rows are tightly
 * packed. */
struct image {
	int width, height;
	uint32_t *px;
};

/* Prints "getshot: <message>\n" to stderr. */
void complain(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static inline int clampi(int v, int lo, int hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

#endif
