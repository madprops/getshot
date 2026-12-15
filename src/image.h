/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GETSHOT_IMAGE_H
#define GETSHOT_IMAGE_H

#include "getshot.h"

/* How the X server lays out the pixels it hands over. */
struct pixel_layout {
	int bpp;                  /* bits per pixel */
	bool msb_first;           /* byte order of a pixel */
	uint32_t red, green, blue; /* channel masks of the visual */
	bool alpha;               /* the top byte is premultiplied alpha */
};

struct image *image_new(int width, int height);
void image_free(struct image *img);

/* Converts raw ZPixmap data into an image. Returns NULL, after printing the
 * reason, on a layout that is not understood. */
struct image *image_from_x(const struct pixel_layout *layout, int width, int height,
	int stride, const uint8_t *data, size_t len);

struct image *image_crop(const struct image *img, struct rect r);

/* Forces every pixel to be fully opaque. */
void image_make_opaque(struct image *img);

/* Paints premultiplied ARGB pixels over the image with their top left corner
 * at x, y. Whatever falls outside is dropped. */
void image_blend(struct image *dst, const uint32_t *src, int sw, int sh, int x, int y);

/* Encodes to PNG in memory. The caller frees *out. */
bool image_encode_png(const struct image *img, uint8_t **out, size_t *out_len);

#endif
