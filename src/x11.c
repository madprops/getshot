/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/composite.h>
#include <xcb/randr.h>
#include <xcb/shape.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

#include "image.h"
#include "x11.h"

static xcb_connection_t *conn;
static xcb_screen_t *screen;
static int screen_number;
static bool has_shm;
static bool xfixes_ready;

/* ------------------------------------------------------------------------
 * Connection
 * --------------------------------------------------------------------- */

static bool has_extension(xcb_extension_t *ext) {
	const xcb_query_extension_reply_t *reply = xcb_get_extension_data(conn, ext);
	return reply && reply->present;
}

bool x11_open(void) {
	if (conn) {
		return true;
	}

	conn = xcb_connect(NULL, &screen_number);

	if (xcb_connection_has_error(conn)) {
		complain("could not connect to the X server. Is this an X11 session?");
		xcb_disconnect(conn);
		conn = NULL;
		return false;
	}

	xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));

	for (int i = 0; i < screen_number && it.rem > 1; i++) {
		xcb_screen_next(&it);
	}

	screen = it.data;

	if (has_extension(&xcb_shm_id)) {
		xcb_shm_query_version_reply_t *version =
			xcb_shm_query_version_reply(conn, xcb_shm_query_version(conn), NULL);

		has_shm = version != NULL;
		free(version);
	}

	return true;
}

void x11_close(void) {
	if (conn) {
		xcb_disconnect(conn);
		conn = NULL;
		screen = NULL;
		has_shm = false;
		xfixes_ready = false;
	}
}

xcb_connection_t *x11_connection(void) {
	return conn;
}

xcb_screen_t *x11_screen(void) {
	return screen;
}

bool x11_has_shm(void) {
	return has_shm;
}

int x11_bits_per_pixel(int depth) {
	xcb_format_iterator_t it = xcb_setup_pixmap_formats_iterator(xcb_get_setup(conn));

	for (; it.rem; xcb_format_next(&it)) {
		if (it.data->depth == depth) {
			return it.data->bits_per_pixel;
		}
	}

	return 0;
}

bool x11_msb_first(void) {
	return xcb_get_setup(conn)->image_byte_order == XCB_IMAGE_ORDER_MSB_FIRST;
}

bool x11_compositing(void) {
	char name[32];
	snprintf(name, sizeof(name), "_NET_WM_CM_S%d", screen_number);

	xcb_intern_atom_reply_t *selection = xcb_intern_atom_reply(conn,
		xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name), NULL);

	if (!selection) {
		return false;
	}

	xcb_get_selection_owner_reply_t *owner = xcb_get_selection_owner_reply(conn,
		xcb_get_selection_owner(conn, selection->atom), NULL);

	bool compositing = owner && owner->owner != XCB_WINDOW_NONE;

	free(selection);
	free(owner);
	return compositing;
}

/* ------------------------------------------------------------------------
 * Small helpers
 * --------------------------------------------------------------------- */

static xcb_atom_t atom(const char *name) {
	xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn,
		xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name), NULL);

	xcb_atom_t result = reply ? reply->atom : XCB_ATOM_NONE;
	free(reply);
	return result;
}

/* Reads up to max 32-bit items of a property. Returns how many there were. */
static int prop_u32(xcb_window_t win, const char *name, uint32_t *out, int max) {
	xcb_get_property_reply_t *reply = xcb_get_property_reply(conn,
		xcb_get_property(conn, 0, win, atom(name), XCB_GET_PROPERTY_TYPE_ANY, 0, (uint32_t)max),
		NULL);

	int n = 0;

	if (reply && reply->format == 32) {
		n = xcb_get_property_value_length(reply) / 4;
		n = n > max ? max : n;
		memcpy(out, xcb_get_property_value(reply), (size_t)n * 4);
	}

	free(reply);
	return n;
}

static const xcb_visualtype_t *find_visual(xcb_visualid_t id, int *depth) {
	xcb_depth_iterator_t d = xcb_screen_allowed_depths_iterator(screen);

	for (; d.rem; xcb_depth_next(&d)) {
		xcb_visualtype_iterator_t v = xcb_depth_visuals_iterator(d.data);

		for (; v.rem; xcb_visualtype_next(&v)) {
			if (v.data->visual_id == id) {
				*depth = d.data->depth;
				return v.data;
			}
		}
	}

	return NULL;
}

static struct rect intersect(struct rect a, struct rect b) {
	int x0 = a.x > b.x ? a.x : b.x;
	int y0 = a.y > b.y ? a.y : b.y;
	int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
	int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;

	if (x1 <= x0 || y1 <= y0) {
		return (struct rect){ x0, y0, 0, 0 };
	}

	return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

static struct rect screen_rect(void) {
	return (struct rect){ 0, 0, screen->width_in_pixels, screen->height_in_pixels };
}

/* ------------------------------------------------------------------------
 * Reading pixels
 * --------------------------------------------------------------------- */

/* Reads a rectangle of a window or pixmap whose pixels follow the given
 * visual. Shared memory is used when the server is on this machine; the
 * plain request is the fallback. */
static struct image *grab(xcb_drawable_t drawable, xcb_visualid_t visual_id,
		struct rect r, bool quiet) {
	int depth = 0;
	const xcb_visualtype_t *visual = find_visual(visual_id, &depth);

	if (!visual || r.w <= 0 || r.h <= 0) {
		if (!quiet) {
			complain("there is nothing to capture there");
		}

		return NULL;
	}

	struct pixel_layout layout = {
		.bpp = x11_bits_per_pixel(depth),
		.msb_first = x11_msb_first(),
		.red = visual->red_mask,
		.green = visual->green_mask,
		.blue = visual->blue_mask,
		.alpha = depth == 32,
	};

	size_t size = (size_t)r.w * r.h * 4;
	struct image *img = NULL;

	if (has_shm && layout.bpp == 32) {
		int id = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
		void *addr = id >= 0 ? shmat(id, NULL, 0) : (void *)-1;

		if (addr != (void *)-1) {
			xcb_shm_seg_t seg = xcb_generate_id(conn);
			xcb_generic_error_t *err =
				xcb_request_check(conn, xcb_shm_attach_checked(conn, seg, (uint32_t)id, 0));

			if (err) {
				/* The server cannot see our memory (it is remote, or in
				 * another namespace). No point in trying again. */
				has_shm = false;
				free(err);
			}
			else {
				xcb_shm_get_image_reply_t *reply = xcb_shm_get_image_reply(conn,
					xcb_shm_get_image(conn, drawable, (int16_t)r.x, (int16_t)r.y,
						(uint16_t)r.w, (uint16_t)r.h, ~0u, XCB_IMAGE_FORMAT_Z_PIXMAP, seg, 0),
					NULL);

				if (reply) {
					img = image_from_x(&layout, r.w, r.h, r.w * 4, addr, size);
					free(reply);
				}

				xcb_shm_detach(conn, seg);
			}
		}

		if (id >= 0) {
			shmctl(id, IPC_RMID, NULL);
		}

		if (addr != (void *)-1) {
			shmdt(addr);
		}

		if (img) {
			return img;
		}
	}

	xcb_get_image_reply_t *reply = xcb_get_image_reply(conn,
		xcb_get_image(conn, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable, (int16_t)r.x, (int16_t)r.y,
			(uint16_t)r.w, (uint16_t)r.h, ~0u),
		NULL);

	if (!reply) {
		if (!quiet) {
			complain("the X server refused to hand over the pixels");
		}

		return NULL;
	}

	img = image_from_x(&layout, r.w, r.h, r.w * 4, xcb_get_image_data(reply),
		(size_t)xcb_get_image_data_length(reply));

	free(reply);
	return img;
}

bool x11_xfixes(void) {
	if (!xfixes_ready && has_extension(&xcb_xfixes_id)) {
		/* The extension stays shut until it has been told a version. */
		xcb_xfixes_query_version_reply_t *version = xcb_xfixes_query_version_reply(conn,
			xcb_xfixes_query_version(conn, 4, 0), NULL);

		xfixes_ready = version != NULL;
		free(version);
	}

	return xfixes_ready;
}

/* Paints the mouse pointer into an image whose top left corner sits at
 * ox, oy on the screen. */
static void draw_cursor(struct image *img, int ox, int oy) {
	if (!x11_xfixes()) {
		return;
	}

	xcb_xfixes_get_cursor_image_reply_t *reply = xcb_xfixes_get_cursor_image_reply(conn,
		xcb_xfixes_get_cursor_image(conn), NULL);

	if (!reply) {
		return;
	}

	if (xcb_xfixes_get_cursor_image_cursor_image_length(reply) >= reply->width * reply->height) {
		image_blend(img, xcb_xfixes_get_cursor_image_cursor_image(reply),
			reply->width, reply->height,
			reply->x - reply->xhot - ox, reply->y - reply->yhot - oy);
	}

	free(reply);
}

struct image *x11_capture_root(struct rect r, bool cursor) {
	if (!x11_open()) {
		return NULL;
	}

	r = intersect(r, screen_rect());

	struct image *img = grab(screen->root, screen->root_visual, r, false);

	if (!img) {
		return NULL;
	}

	image_make_opaque(img);

	if (cursor) {
		draw_cursor(img, r.x, r.y);
	}

	return img;
}

/* ------------------------------------------------------------------------
 * Monitors
 * --------------------------------------------------------------------- */

int x11_monitors(struct monitor **out) {
	struct monitor *list = NULL;
	int n = 0;

	if (has_extension(&xcb_randr_id)) {
		xcb_randr_query_version_reply_t *version = xcb_randr_query_version_reply(conn,
			xcb_randr_query_version(conn, 1, 5), NULL);

		bool recent = version && (version->major_version > 1 ||
			(version->major_version == 1 && version->minor_version >= 5));

		free(version);

		xcb_randr_get_monitors_reply_t *reply = recent ?
			xcb_randr_get_monitors_reply(conn,
				xcb_randr_get_monitors(conn, screen->root, 1), NULL) :
			NULL;

		if (reply) {
			xcb_randr_monitor_info_iterator_t it = xcb_randr_get_monitors_monitors_iterator(reply);

			list = calloc((size_t)it.rem + 1, sizeof(*list));

			for (; list && it.rem; xcb_randr_monitor_info_next(&it)) {
				struct rect geo = intersect(screen_rect(),
					(struct rect){ it.data->x, it.data->y, it.data->width, it.data->height });

				bool known = geo.w == 0;

				for (int i = 0; i < n && !known; i++) {
					known = memcmp(&list[i].geo, &geo, sizeof(geo)) == 0;
				}

				if (known) {
					continue;
				}

				struct monitor *m = &list[n++];
				m->geo = geo;
				m->primary = it.data->primary;

				xcb_get_atom_name_reply_t *name = xcb_get_atom_name_reply(conn,
					xcb_get_atom_name(conn, it.data->name), NULL);

				if (name) {
					snprintf(m->name, sizeof(m->name), "%.*s",
						xcb_get_atom_name_name_length(name), xcb_get_atom_name_name(name));

					free(name);
				}
			}

			free(reply);
		}
	}

	if (!list) {
		list = calloc(1, sizeof(*list));

		if (!list) {
			*out = NULL;
			return 0;
		}
	}

	if (n == 0) {
		/* No RandR 1.5: the screen is the only monitor there is. */
		snprintf(list[0].name, sizeof(list[0].name), "screen");
		list[0].geo = screen_rect();
		list[0].primary = true;
		n = 1;
	}

	*out = list;
	return n;
}

static xcb_window_t active_window(void) {
	uint32_t win = XCB_WINDOW_NONE;

	if (prop_u32(screen->root, "_NET_ACTIVE_WINDOW", &win, 1) != 1) {
		return XCB_WINDOW_NONE;
	}

	return win;
}

/* The desktop and the panels can hold the focus, but they say nothing about
 * which monitor the user is working on. */
static bool is_backdrop(xcb_window_t win) {
	uint32_t types[16];
	int n = prop_u32(win, "_NET_WM_WINDOW_TYPE", types, 16);
	xcb_atom_t desktop = atom("_NET_WM_WINDOW_TYPE_DESKTOP");
	xcb_atom_t dock = atom("_NET_WM_WINDOW_TYPE_DOCK");

	for (int i = 0; i < n; i++) {
		if (types[i] == desktop || types[i] == dock) {
			return true;
		}
	}

	return false;
}

/* Where a window's contents are on the screen, borders left out. */
static bool window_rect(xcb_window_t win, struct rect *out) {
	xcb_get_geometry_reply_t *geo = xcb_get_geometry_reply(conn,
		xcb_get_geometry(conn, win), NULL);

	xcb_translate_coordinates_reply_t *pos = xcb_translate_coordinates_reply(conn,
		xcb_translate_coordinates(conn, win, screen->root, 0, 0), NULL);

	bool ok = geo && pos;

	if (ok) {
		*out = (struct rect){ pos->dst_x, pos->dst_y, geo->width, geo->height };
	}

	free(geo);
	free(pos);
	return ok;
}

static int monitor_at(const struct monitor *list, int n, int x, int y) {
	for (int i = 0; i < n; i++) {
		struct rect g = list[i].geo;

		if (x >= g.x && y >= g.y && x < g.x + g.w && y < g.y + g.h) {
			return i;
		}
	}

	return -1;
}

/* The monitor holding the active window, or failing that the pointer. */
static int active_monitor(const struct monitor *list, int n) {
	xcb_window_t win = active_window();
	struct rect r;
	int found = -1;

	if (win && !is_backdrop(win) && window_rect(win, &r)) {
		found = monitor_at(list, n, r.x + r.w / 2, r.y + r.h / 2);
	}

	if (found < 0) {
		xcb_query_pointer_reply_t *pointer = xcb_query_pointer_reply(conn,
			xcb_query_pointer(conn, screen->root), NULL);

		if (pointer) {
			found = monitor_at(list, n, pointer->root_x, pointer->root_y);
			free(pointer);
		}
	}

	for (int i = 0; i < n && found < 0; i++) {
		if (list[i].primary) {
			found = i;
		}
	}

	return found < 0 ? 0 : found;
}

struct image *x11_capture_screen(const char *name, bool cursor) {
	if (!x11_open()) {
		return NULL;
	}

	struct monitor *list = NULL;
	int n = x11_monitors(&list);
	int which = -1;

	if (n == 0) {
		complain("out of memory");
		return NULL;
	}

	if (!name) {
		which = active_monitor(list, n);
	}

	for (int i = 0; i < n && which < 0; i++) {
		if (strcmp(list[i].name, name) == 0) {
			which = i;
		}
	}

	if (which < 0) {
		complain("there is no monitor called \"%s\". The monitors are:", name);

		for (int i = 0; i < n; i++) {
			fprintf(stderr, "      %s (%dx%d)\n", list[i].name, list[i].geo.w, list[i].geo.h);
		}

		free(list);
		return NULL;
	}

	struct rect geo = list[which].geo;
	free(list);
	return x11_capture_root(geo, cursor);
}

struct image *x11_capture_workspace(bool cursor) {
	if (!x11_open()) {
		return NULL;
	}

	return x11_capture_root(screen_rect(), cursor);
}

/* ------------------------------------------------------------------------
 * The active window
 * --------------------------------------------------------------------- */

/* Makes everything outside a window's shape transparent, which is what
 * gives a theme's rounded corners clean edges. The image covers the window
 * with its border, bw pixels wide. */
static void apply_shape(struct image *img, xcb_window_t win, int bw) {
	if (!has_extension(&xcb_shape_id)) {
		return;
	}

	xcb_shape_query_extents_reply_t *extents = xcb_shape_query_extents_reply(conn,
		xcb_shape_query_extents(conn, win), NULL);

	bool shaped = extents && extents->bounding_shaped;
	free(extents);

	if (!shaped) {
		return;
	}

	xcb_shape_get_rectangles_reply_t *reply = xcb_shape_get_rectangles_reply(conn,
		xcb_shape_get_rectangles(conn, win, XCB_SHAPE_SK_BOUNDING), NULL);

	uint8_t *inside = reply ? calloc((size_t)img->width * img->height, 1) : NULL;

	if (!inside) {
		free(reply);
		return;
	}

	const xcb_rectangle_t *rects = xcb_shape_get_rectangles_rectangles(reply);
	int count = xcb_shape_get_rectangles_rectangles_length(reply);

	for (int i = 0; i < count; i++) {
		int x0 = clampi(rects[i].x + bw, 0, img->width);
		int y0 = clampi(rects[i].y + bw, 0, img->height);
		int x1 = clampi(rects[i].x + bw + rects[i].width, 0, img->width);
		int y1 = clampi(rects[i].y + bw + rects[i].height, 0, img->height);

		for (int y = y0; y < y1 && x1 > x0; y++) {
			memset(inside + (size_t)y * img->width + x0, 1, (size_t)(x1 - x0));
		}
	}

	size_t total = (size_t)img->width * img->height;

	for (size_t i = 0; i < total; i++) {
		if (!inside[i]) {
			img->px[i] = 0;
		}
	}

	free(inside);
	free(reply);
}

/* With a compositing manager running, every top level window is kept in a
 * pixmap of its own. Reading that gives the window alone: nothing that
 * overlaps it, and its transparency intact. */
static struct image *grab_alone(xcb_window_t top, xcb_visualid_t visual, struct rect outer, int bw) {
	if (!has_extension(&xcb_composite_id) || !x11_compositing()) {
		return NULL;
	}

	free(xcb_composite_query_version_reply(conn,
		xcb_composite_query_version(conn, 0, 4), NULL));

	xcb_pixmap_t pixmap = xcb_generate_id(conn);
	xcb_generic_error_t *err = xcb_request_check(conn,
		xcb_composite_name_window_pixmap_checked(conn, top, pixmap));

	if (err) {
		free(err);
		return NULL;
	}

	struct image *img = grab(pixmap, visual, (struct rect){ 0, 0, outer.w, outer.h }, true);
	xcb_free_pixmap(conn, pixmap);

	if (img) {
		apply_shape(img, top, bw);
	}

	return img;
}

struct image *x11_capture_window(bool cursor, bool decoration, bool shadow) {
	if (!x11_open()) {
		return NULL;
	}

	xcb_window_t client = active_window();

	if (!client) {
		complain("there is no active window");
		return NULL;
	}

	/* The window manager wraps a window in a frame of its own, which is
	 * what carries the title bar. It is the ancestor just below the root. */
	xcb_window_t top = client;

	for (;;) {
		xcb_query_tree_reply_t *tree = xcb_query_tree_reply(conn,
			xcb_query_tree(conn, top), NULL);

		if (!tree) {
			complain("the active window went away");
			return NULL;
		}

		xcb_window_t parent = tree->parent;
		free(tree);

		if (parent == screen->root || parent == XCB_WINDOW_NONE) {
			break;
		}

		top = parent;
	}

	xcb_get_geometry_reply_t *geo = xcb_get_geometry_reply(conn,
		xcb_get_geometry(conn, top), NULL);

	xcb_get_window_attributes_reply_t *attr = xcb_get_window_attributes_reply(conn,
		xcb_get_window_attributes(conn, top), NULL);

	struct rect inner;

	if (!geo || !attr || !window_rect(client, &inner)) {
		complain("the active window went away");
		free(geo);
		free(attr);
		return NULL;
	}

	if (attr->map_state != XCB_MAP_STATE_VIEWABLE) {
		complain("the active window is not on screen");
		free(geo);
		free(attr);
		return NULL;
	}

	int bw = geo->border_width;
	xcb_visualid_t visual = attr->visual;

	struct rect outer = {
		geo->x, geo->y, geo->width + 2 * bw, geo->height + 2 * bw,
	};

	free(geo);
	free(attr);

	struct rect want = decoration ? outer : inner;

	/* A window that draws its own decorations keeps its shadow inside its
	 * own pixels and says how wide it is. */
	uint32_t ext[4];

	if (!shadow && prop_u32(client, "_GTK_FRAME_EXTENTS", ext, 4) == 4) {
		struct rect body = {
			inner.x + (int)ext[0], inner.y + (int)ext[2],
			inner.w - (int)ext[0] - (int)ext[1], inner.h - (int)ext[2] - (int)ext[3],
		};

		if (body.w > 0 && body.h > 0) {
			want = body;
		}
	}

	want = intersect(want, outer);

	if (want.w == 0 || want.h == 0) {
		want = outer;
	}

	struct image *img = NULL;
	struct image *alone = grab_alone(top, visual, outer, bw);

	if (alone) {
		img = image_crop(alone, (struct rect){ want.x - outer.x, want.y - outer.y, want.w, want.h });
		image_free(alone);
	}
	else {
		/* No compositing manager: the screen is the only place the window
		 * exists, so take what is visible of it. */
		want = intersect(want, screen_rect());
		img = grab(screen->root, screen->root_visual, want, false);

		if (img) {
			image_make_opaque(img);
		}
	}

	if (img && cursor) {
		draw_cursor(img, want.x, want.y);
	}

	return img;
}

/* ------------------------------------------------------------------------
 * Scale
 * --------------------------------------------------------------------- */

double x11_scale(void) {
	if (!x11_open()) {
		return 1.0;
	}

	xcb_get_property_reply_t *reply = xcb_get_property_reply(conn,
		xcb_get_property(conn, 0, screen->root, XCB_ATOM_RESOURCE_MANAGER,
			XCB_ATOM_STRING, 0, 1 << 18),
		NULL);

	double scale = 1.0;

	if (reply && reply->format == 8) {
		int len = xcb_get_property_value_length(reply);
		char *text = malloc((size_t)len + 1);

		if (text) {
			memcpy(text, xcb_get_property_value(reply), (size_t)len);
			text[len] = '\0';

			static const char key[] = "Xft.dpi:";

			for (char *line = text; line; line = strchr(line, '\n')) {
				line += *line == '\n';

				if (strncmp(line, key, sizeof(key) - 1) == 0) {
					double dpi = strtod(line + sizeof(key) - 1, NULL);

					if (dpi >= 48.0) {
						scale = dpi / 96.0;
					}
				}
			}

			free(text);
		}
	}

	free(reply);

	if (scale < 1.0) {
		scale = 1.0;
	}

	return scale > 4.0 ? 4.0 : scale;
}
