/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GETSHOT_X11_H
#define GETSHOT_X11_H

#include <xcb/xcb.h>

#include "getshot.h"

/* Capture backend: plain X11 requests against the root window, plus the
 * Composite extension for a window on its own. Every capture function
 * returns a new image, or NULL after printing the reason. */

struct monitor {
	char name[64];
	struct rect geo; /* in root window pixels */
	bool primary;
};

/* Connects on first use. Everything below does this by itself. */
bool x11_open(void);
void x11_close(void);

xcb_connection_t *x11_connection(void);
xcb_screen_t *x11_screen(void);
bool x11_has_shm(void);

/* Whether a compositing manager (xfwm4's own, picom, ...) is drawing the
 * screen. */
bool x11_compositing(void);

/* Whether XFixes (the pointer's picture, regions) can be used. */
bool x11_xfixes(void);

/* Bits per pixel the server uses for a depth, 0 when it has no such depth. */
int x11_bits_per_pixel(int depth);
bool x11_msb_first(void);

/* The monitors, without duplicates (mirrored outputs count once). The caller
 * frees *out. Never returns less than one. */
int x11_monitors(struct monitor **out);

/* How much larger than a 96 dpi screen things are meant to be drawn,
 * from the Xft.dpi resource. */
double x11_scale(void);

/* A rectangle of the screen as it is displayed right now. */
struct image *x11_capture_root(struct rect r, bool cursor);

/* One monitor. A NULL name means the active one. */
struct image *x11_capture_screen(const char *name, bool cursor);

/* The active window. */
struct image *x11_capture_window(bool cursor, bool decoration, bool shadow);

/* Every monitor, as one image. */
struct image *x11_capture_workspace(bool cursor);

#endif
