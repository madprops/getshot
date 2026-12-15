/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GETSHOT_CLIPBOARD_H
#define GETSHOT_CLIPBOARD_H

#include "getshot.h"

/* Puts a PNG on the clipboard. On X11 whoever owns the clipboard has to stay
 * alive to hand the data out, so this leaves a small background process
 * behind that exits as soon as something else is copied. Returns once the
 * clipboard is actually set. The X connection of this process has to be
 * closed before calling. */
bool clipboard_offer_png(const uint8_t *png, size_t len);

#endif
