/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GETSHOT_REGION_H
#define GETSHOT_REGION_H

#include "getshot.h"

enum region_result {
	REGION_OK,
	REGION_CANCELLED,
	REGION_ERROR,
};

/* Freezes every monitor, lets the user drag a rectangle on one of them, and
 * hands back exactly those pixels. A scale of 0 means "ask the X server". */
enum region_result region_select(bool cursor, const char *font, double scale,
	struct image **out);

/* A compositing manager takes a frame or so to paint the overlay away after
 * it is closed. This waits out what is left of that, so that whatever runs
 * right after getshot (another capture, say) finds a clean screen. */
void region_settle(void);

#endif
