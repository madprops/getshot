/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <png.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#include "image.h"

struct image *image_new(int width, int height) {
	if (width <= 0 || height <= 0 || width > 65535 || height > 65535) {
		return NULL;
	}

	struct image *img = calloc(1, sizeof(*img));

	if (!img) {
		return NULL;
	}

	img->width = width;
	img->height = height;
	img->px = malloc((size_t)width * height * sizeof(uint32_t));

	if (!img->px) {
		free(img);
		return NULL;
	}

	return img;
}

void image_free(struct image *img) {
	if (!img) {
		return;
	}

	free(img->px);
	free(img);
}

struct channel {
	int shift, bits;
};

static struct channel channel_of(uint32_t mask) {
	struct channel c = {0, 0};

	if (!mask) {
		return c;
	}

	while (!((mask >> c.shift) & 1)) {
		c.shift++;
	}

	while (c.shift + c.bits < 32 && ((mask >> (c.shift + c.bits)) & 1)) {
		c.bits++;
	}

	return c;
}

static inline uint32_t extract(uint32_t p, uint32_t mask, struct channel c) {
	uint32_t v = (p & mask) >> c.shift;

	if (c.bits == 8) {
		return v;
	}

	if (c.bits > 8) {
		return v >> (c.bits - 8);
	}

	return c.bits ? v * 255 / ((1u << c.bits) - 1) : 0;
}

static inline uint32_t swap32(uint32_t p) {
	return (p >> 24) | ((p >> 8) & 0xff00) | ((p << 8) & 0xff0000) | (p << 24);
}

struct image *image_from_x(const struct pixel_layout *l, int width, int height,
		int stride, const uint8_t *data, size_t len) {
	if (l->bpp != 32) {
		complain("the X server uses %d bits per pixel, which getshot does not understand", l->bpp);
		return NULL;
	}

	if (width <= 0 || height <= 0 || stride < width * 4 ||
			len < (size_t)stride * (height - 1) + (size_t)width * 4) {
		complain("the X server sent a truncated image (%dx%d, stride %d, %zu bytes)",
			width, height, stride, len);
		return NULL;
	}

	struct image *img = image_new(width, height);

	if (!img) {
		complain("out of memory for a %dx%d image", width, height);
		return NULL;
	}

	const uint16_t probe = 1;
	bool host_msb = *(const uint8_t *)&probe == 0;
	bool swap = host_msb != l->msb_first;

	/* What nearly every server hands out: already our own layout. */
	bool plain = !swap && l->red == 0xff0000 && l->green == 0xff00 && l->blue == 0xff;
	struct channel cr = channel_of(l->red);
	struct channel cg = channel_of(l->green);
	struct channel cb = channel_of(l->blue);

	for (int y = 0; y < height; y++) {
		const uint8_t *src = data + (size_t)y * stride;
		uint32_t *dst = img->px + (size_t)y * width;

		if (plain) {
			memcpy(dst, src, (size_t)width * 4);

			if (!l->alpha) {
				for (int x = 0; x < width; x++) {
					dst[x] |= 0xff000000u;
				}
			}

			continue;
		}

		for (int x = 0; x < width; x++) {
			uint32_t p;
			memcpy(&p, src + (size_t)x * 4, 4);

			if (swap) {
				p = swap32(p);
			}

			uint32_t a = l->alpha ? p >> 24 : 255;

			dst[x] = (a << 24) | (extract(p, l->red, cr) << 16) |
				(extract(p, l->green, cg) << 8) | extract(p, l->blue, cb);
		}
	}

	return img;
}

struct image *image_crop(const struct image *img, struct rect r) {
	int x0 = clampi(r.x, 0, img->width);
	int y0 = clampi(r.y, 0, img->height);
	int x1 = clampi(r.x + r.w, 0, img->width);
	int y1 = clampi(r.y + r.h, 0, img->height);

	struct image *out = image_new(x1 - x0, y1 - y0);

	if (!out) {
		return NULL;
	}

	for (int y = 0; y < out->height; y++) {
		memcpy(out->px + (size_t)y * out->width,
			img->px + (size_t)(y0 + y) * img->width + x0,
			(size_t)out->width * 4);
	}

	return out;
}

void image_make_opaque(struct image *img) {
	size_t n = (size_t)img->width * img->height;

	for (size_t i = 0; i < n; i++) {
		img->px[i] |= 0xff000000u;
	}
}

void image_blend(struct image *dst, const uint32_t *src, int sw, int sh, int x, int y) {
	for (int sy = 0; sy < sh; sy++) {
		int dy = y + sy;

		if (dy < 0 || dy >= dst->height) {
			continue;
		}

		for (int sx = 0; sx < sw; sx++) {
			int dx = x + sx;

			if (dx < 0 || dx >= dst->width) {
				continue;
			}

			uint32_t s = src[(size_t)sy * sw + sx];
			uint32_t inv = 255 - (s >> 24);
			uint32_t *out = dst->px + (size_t)dy * dst->width + dx;
			uint32_t d = *out, result = 0;

			if (inv == 255) {
				continue;
			}

			/* Both sides are premultiplied: source over destination. */
			for (int shift = 0; shift < 32; shift += 8) {
				uint32_t c = ((s >> shift) & 0xff) + (((d >> shift) & 0xff) * inv + 127) / 255;
				result |= (c > 255 ? 255 : c) << shift;
			}

			*out = result;
		}
	}
}

struct membuf {
	uint8_t *data;
	size_t len, cap;
};

static void mem_write(png_structp png, png_bytep bytes, png_size_t n) {
	struct membuf *mb = png_get_io_ptr(png);

	if (mb->len + n > mb->cap) {
		size_t cap = mb->cap ? mb->cap * 2 : (1 << 16);

		while (cap < mb->len + n) {
			cap *= 2;
		}

		uint8_t *data = realloc(mb->data, cap);

		if (!data) {
			png_error(png, "out of memory");
		}

		mb->data = data;
		mb->cap = cap;
	}

	memcpy(mb->data + mb->len, bytes, n);
	mb->len += n;
}

static void mem_flush(png_structp png) {
	(void)png;
}

static bool is_opaque(const struct image *img) {
	size_t count = (size_t)img->width * img->height;

	for (size_t i = 0; i < count; i++) {
		if ((img->px[i] >> 24) != 0xff) {
			return false;
		}
	}

	return true;
}

bool image_encode_png(const struct image *img, uint8_t **out, size_t *out_len) {
	/* volatile: read again after libpng's longjmp-based error handling is armed. */
	volatile bool opaque = is_opaque(img);
	struct membuf mb = {0};
	uint8_t *row = malloc((size_t)img->width * 4);
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop info = png ? png_create_info_struct(png) : NULL;

	if (!row || !png || !info) {
		goto fail;
	}

	if (setjmp(png_jmpbuf(png))) {
		goto fail;
	}

	png_set_write_fn(png, &mb, mem_write, mem_flush);

	png_set_IHDR(png, info, img->width, img->height, 8,
		opaque ? PNG_COLOR_TYPE_RGB : PNG_COLOR_TYPE_RGB_ALPHA,
		PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);

	/* Favour speed: the file should exist before the key is released. */
	png_set_compression_level(png, 3);
	png_set_filter(png, 0, PNG_FILTER_NONE | PNG_FILTER_SUB | PNG_FILTER_UP);
	png_write_info(png, info);

	for (int y = 0; y < img->height; y++) {
		const uint32_t *src = img->px + (size_t)y * img->width;
		uint8_t *dst = row;

		for (int x = 0; x < img->width; x++) {
			uint32_t p = src[x];
			uint32_t a = p >> 24;
			uint32_t r = (p >> 16) & 0xff;
			uint32_t g = (p >> 8) & 0xff;
			uint32_t b = p & 0xff;

			if (opaque) {
				*dst++ = r;
				*dst++ = g;
				*dst++ = b;
				continue;
			}

			if (a != 0 && a != 255) {
				r = r * 255 / a;
				g = g * 255 / a;
				b = b * 255 / a;
				r = r > 255 ? 255 : r;
				g = g > 255 ? 255 : g;
				b = b > 255 ? 255 : b;
			}

			*dst++ = r;
			*dst++ = g;
			*dst++ = b;
			*dst++ = a;
		}

		png_write_row(png, row);
	}

	png_write_end(png, info);
	png_destroy_write_struct(&png, &info);
	free(row);
	*out = mb.data;
	*out_len = mb.len;
	return true;

fail:
	if (png) {
		png_destroy_write_struct(&png, info ? &info : NULL);
	}

	free(row);
	free(mb.data);
	complain("could not encode the PNG");
	return false;
}
