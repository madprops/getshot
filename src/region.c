/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>
#include <xcb/present.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#include <xcb/xcb_cursor.h>
#include <xcb/xfixes.h>

#include "image.h"
#include "region.h"
#include "render.h"
#include "x11.h"

/* A click that moves less than this many pixels is not a selection. */
#define MIN_DRAG 3

#define KEYSYM_ESCAPE 0xff1b
#define KEYSYM_SPACE 0x0020

/* The pointer is free unless something else has taken it for itself (an
 * open menu, a game), which a little patience rarely changes. */
#define POINTER_TRIES 30

/* Whatever started us from a keyboard shortcut holds the keyboard until the
 * key is let go, so that one is asked for again and again while the overlay
 * is already up. */
#define KEYBOARD_TRIES 300
#define GRAB_PAUSE_MSEC 10

/* A frame the server never reports as shown is given up on after this. */
#define PRESENT_STALL_MSEC 100

/* How long a compositing manager is given to paint the overlay away. */
#define SETTLE_NSEC (50 * 1000 * 1000)

static struct timespec closed_at;
static bool closed_composited;

struct region;

struct output {
	struct region *rg;
	struct rect geo;         /* the monitor, in root window pixels */

	struct image *shot;      /* the frozen monitor */
	uint32_t *backdrop;      /* its darkened twin */
	cairo_surface_t *bright; /* cairo view of shot */

	xcb_window_t win;
	xcb_gcontext_t gc;

	/* With the Present extension frames are put together here, out of
	 * sight, and the server copies them to the window between two
	 * refreshes of the monitor. */
	xcb_pixmap_t back;
	bool pending; /* a frame is on its way to the screen */
	struct timespec presented_at;

	/* What the window shows, kept on our side: the backdrop with the
	 * ornaments drawn in. Shared with the server when that is possible. */
	uint32_t *canvas;
	bool shared;
	xcb_shm_seg_t seg;
	cairo_surface_t *surface;
	cairo_t *cr;

	bool dirty;
	struct rectlist drawn; /* what differs from the plain backdrop */
};

struct region {
	xcb_connection_t *conn;
	xcb_screen_t *screen;
	xcb_visualid_t visual;
	xcb_colormap_t colormap;
	xcb_cursor_t cursor;
	const char *font;
	double scale;

	bool vsync; /* frames go through the Present extension */
	uint8_t present_opcode;
	uint32_t serial;

	bool keyboard;
	int keyboard_tries;

	struct output *outputs;
	int count;

	bool is_escape[256], is_space[256];

	/* Where the pointer is, in the pixels of the output it is over. */
	struct output *focus;
	int px, py;

	/* The rectangle being dragged: an anchor and the corner that follows
	 * the pointer, both inclusive, on a single output. */
	struct output *target;
	bool dragging, moving;
	int ax, ay, cx, cy;

	bool done, cancelled;
	struct rect result;
};

/* ------------------------------------------------------------------------
 * Drawing
 * --------------------------------------------------------------------- */

static struct rect drag_rect(const struct region *rg) {
	int x0 = rg->ax < rg->cx ? rg->ax : rg->cx;
	int y0 = rg->ay < rg->cy ? rg->ay : rg->cy;

	return (struct rect){
		x0, y0, abs(rg->cx - rg->ax) + 1, abs(rg->cy - rg->ay) + 1,
	};
}

static void restore(struct output *o, struct rect r) {
	int w = o->geo.w;

	for (int y = r.y; y < r.y + r.h; y++) {
		memcpy(o->canvas + (size_t)y * w + r.x,
			o->backdrop + (size_t)y * w + r.x, (size_t)r.w * 4);
	}
}

/* Sends a rectangle of the canvas to a window or pixmap of the same size. */
static void present(struct output *o, xcb_drawable_t drawable, struct rect r) {
	xcb_connection_t *conn = o->rg->conn;
	int w = o->geo.w, h = o->geo.h;

	if (o->shared) {
		xcb_shm_put_image(conn, drawable, o->gc, (uint16_t)w, (uint16_t)h,
			(uint16_t)r.x, (uint16_t)r.y, (uint16_t)r.w, (uint16_t)r.h,
			(int16_t)r.x, (int16_t)r.y, 24, XCB_IMAGE_FORMAT_Z_PIXMAP, 0, o->seg, 0);

		return;
	}

	/* Without shared memory whole rows go over the wire, as many at a time
	 * as one request may carry. */
	size_t limit = (size_t)xcb_get_maximum_request_length(conn) * 4 - 64;
	int rows = (int)(limit / ((size_t)w * 4));

	rows = rows < 1 ? 1 : rows;

	for (int y = r.y; y < r.y + r.h; y += rows) {
		int n = r.y + r.h - y < rows ? r.y + r.h - y : rows;

		xcb_put_image(conn, XCB_IMAGE_FORMAT_Z_PIXMAP, drawable, o->gc,
			(uint16_t)w, (uint16_t)n, 0, (int16_t)y, 0, 24,
			(uint32_t)((size_t)n * w * 4), (const uint8_t *)(o->canvas + (size_t)y * w));
	}
}

static void output_draw(struct output *o) {
	struct region *rg = o->rg;

	o->dirty = false;

	struct render_state state = {
		.width = o->geo.w,
		.height = o->geo.h,
		.scale = rg->scale,
		.bright = o->bright,
		.font = rg->font,
	};

	if (rg->dragging && rg->target == o) {
		state.selecting = true;
		state.sel = drag_rect(rg);
	}
	else if (!rg->dragging && rg->focus == o) {
		state.hover = true;
		state.hover_x = rg->px;
		state.hover_y = rg->py;
	}

	/* Put back the backdrop wherever the ornaments were. Only those areas
	 * and the ones about to be drawn change, so only they are sent. */
	cairo_surface_flush(o->surface);

	for (int i = 0; i < o->drawn.n; i++) {
		restore(o, o->drawn.r[i]);
	}

	cairo_surface_mark_dirty(o->surface);

	struct rectlist now;
	render_bounds(o->cr, &state, &now);

	if (now.n > 0) {
		cairo_save(o->cr);

		for (int i = 0; i < now.n; i++) {
			cairo_rectangle(o->cr, now.r[i].x, now.r[i].y, now.r[i].w, now.r[i].h);
		}

		cairo_clip(o->cr);
		render_draw(o->cr, &state);
		cairo_restore(o->cr);
		cairo_surface_flush(o->surface);
	}

	xcb_connection_t *conn = rg->conn;
	xcb_drawable_t target = rg->vsync ? o->back : o->win;
	xcb_rectangle_t changed[2 * RECTLIST_MAX];
	int count = 0;

	for (int pass = 0; pass < 2; pass++) {
		const struct rectlist *list = pass == 0 ? &o->drawn : &now;

		for (int i = 0; i < list->n; i++) {
			struct rect r = list->r[i];

			present(o, target, r);

			changed[count++] = (xcb_rectangle_t){
				(int16_t)r.x, (int16_t)r.y, (uint16_t)r.w, (uint16_t)r.h,
			};
		}
	}

	o->drawn = now;

	if (!rg->vsync || count == 0) {
		/* Straight to the window: every rectangle arrives finished, so
		 * nothing flickers, but the monitor may catch them half way. */
		return;
	}

	/* Hand the whole change over as one frame. The server copies it in
	 * right after the monitor's next refresh and says when that is done.
	 * A copy is asked for, never a swap: the pixmap stays ours to draw
	 * the next frame into. */
	xcb_xfixes_region_t update = XCB_NONE;

	/* A frame the server has not confirmed may get dropped in favour of
	 * this one, and what it changed with it. Then everything is sent. */
	if (!o->pending) {
		update = xcb_generate_id(conn);
		xcb_xfixes_create_region(conn, update, (uint32_t)count, changed);
	}

	xcb_present_pixmap(conn, o->win, o->back, rg->serial++, XCB_NONE, update, 0, 0,
		XCB_NONE, XCB_NONE, XCB_NONE, XCB_PRESENT_OPTION_COPY, 0, 0, 0, 0, NULL);

	if (update != XCB_NONE) {
		xcb_xfixes_destroy_region(conn, update);
	}

	o->pending = true;
	clock_gettime(CLOCK_MONOTONIC, &o->presented_at);
}

/* ------------------------------------------------------------------------
 * Outputs
 * --------------------------------------------------------------------- */

static bool canvas_alloc(struct output *o) {
	xcb_connection_t *conn = o->rg->conn;
	size_t size = (size_t)o->geo.w * o->geo.h * 4;

	if (x11_has_shm()) {
		int id = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
		void *addr = id >= 0 ? shmat(id, NULL, 0) : (void *)-1;

		if (addr != (void *)-1) {
			o->seg = xcb_generate_id(conn);

			xcb_generic_error_t *err = xcb_request_check(conn,
				xcb_shm_attach_checked(conn, o->seg, (uint32_t)id, 1));

			if (!err) {
				o->canvas = addr;
				o->shared = true;
			}
			else {
				free(err);
				shmdt(addr);
			}
		}

		/* Marked for removal now, it goes away with its last user. */
		if (id >= 0) {
			shmctl(id, IPC_RMID, NULL);
		}
	}

	if (!o->canvas) {
		o->canvas = malloc(size);
	}

	return o->canvas != NULL;
}

static bool output_freeze(struct output *o, const struct image *root, struct rect geo) {
	o->shot = image_crop(root, geo);

	if (!o->shot) {
		return false;
	}

	int w = o->shot->width, h = o->shot->height;
	size_t size = (size_t)w * h * 4;

	o->geo = (struct rect){ geo.x, geo.y, w, h };
	o->backdrop = malloc(size);

	if (!o->backdrop || !canvas_alloc(o)) {
		return false;
	}

	render_backdrop(o->shot, o->backdrop);
	memcpy(o->canvas, o->backdrop, size);

	o->bright = cairo_image_surface_create_for_data((unsigned char *)o->shot->px,
		CAIRO_FORMAT_RGB24, w, h, w * 4);

	o->surface = cairo_image_surface_create_for_data((unsigned char *)o->canvas,
		CAIRO_FORMAT_RGB24, w, h, w * 4);

	o->cr = cairo_create(o->surface);

	return cairo_surface_status(o->bright) == CAIRO_STATUS_SUCCESS &&
		cairo_status(o->cr) == CAIRO_STATUS_SUCCESS;
}

static void output_show(struct output *o) {
	struct region *rg = o->rg;
	xcb_connection_t *conn = rg->conn;
	int w = o->geo.w, h = o->geo.h;

	/* Override-redirect: the window manager leaves the window alone, so it
	 * lands exactly on the monitor, above everything, with no frame. */
	uint32_t values[] = { 0, 1, XCB_EVENT_MASK_EXPOSURE, rg->colormap };

	o->win = xcb_generate_id(conn);

	xcb_create_window(conn, 24, o->win, rg->screen->root,
		(int16_t)o->geo.x, (int16_t)o->geo.y, (uint16_t)w, (uint16_t)h, 0,
		XCB_WINDOW_CLASS_INPUT_OUTPUT, rg->visual,
		XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK | XCB_CW_COLORMAP,
		values);

	static const char class[] = "getshot\0GetShot";

	xcb_change_property(conn, XCB_PROP_MODE_REPLACE, o->win, XCB_ATOM_WM_CLASS,
		XCB_ATOM_STRING, 8, sizeof(class), class);

	xcb_change_property(conn, XCB_PROP_MODE_REPLACE, o->win, XCB_ATOM_WM_NAME,
		XCB_ATOM_STRING, 8, 7, "getshot");

	o->gc = xcb_generate_id(conn);
	xcb_create_gc(conn, o->gc, o->win, XCB_GC_GRAPHICS_EXPOSURES, (uint32_t[]){ 0 });

	/* The server paints a window's background by itself the moment it
	 * appears. Making that the backdrop means the very first thing on
	 * screen is already the frozen picture, never a blank window. */
	xcb_pixmap_t pixmap = xcb_generate_id(conn);

	xcb_create_pixmap(conn, 24, pixmap, o->win, (uint16_t)w, (uint16_t)h);
	present(o, pixmap, (struct rect){ 0, 0, w, h });
	xcb_change_window_attributes(conn, o->win, XCB_CW_BACK_PIXMAP, &pixmap);

	if (rg->vsync) {
		/* The same pixmap goes on to be where frames are put together. */
		o->back = pixmap;

		xcb_present_select_input(conn, xcb_generate_id(conn), o->win,
			XCB_PRESENT_EVENT_MASK_COMPLETE_NOTIFY);
	}
	else {
		xcb_free_pixmap(conn, pixmap);
	}

	xcb_configure_window(conn, o->win, XCB_CONFIG_WINDOW_STACK_MODE,
		(uint32_t[]){ XCB_STACK_MODE_ABOVE });

	xcb_map_window(conn, o->win);
}

static void output_finish(struct output *o) {
	xcb_connection_t *conn = o->rg->conn;

	if (o->win) {
		xcb_destroy_window(conn, o->win);
	}

	if (o->back) {
		xcb_free_pixmap(conn, o->back);
	}

	if (o->cr) {
		cairo_destroy(o->cr);
	}

	if (o->surface) {
		cairo_surface_destroy(o->surface);
	}

	if (o->bright) {
		cairo_surface_destroy(o->bright);
	}

	if (o->shared) {
		xcb_shm_detach(conn, o->seg);
		shmdt(o->canvas);
	}
	else {
		free(o->canvas);
	}

	image_free(o->shot);
	free(o->backdrop);
}

/* ------------------------------------------------------------------------
 * Pointer and keyboard
 * --------------------------------------------------------------------- */

static struct output *output_at(struct region *rg, int x, int y) {
	for (int i = 0; i < rg->count; i++) {
		struct rect g = rg->outputs[i].geo;

		if (x >= g.x && y >= g.y && x < g.x + g.w && y < g.y + g.h) {
			return &rg->outputs[i];
		}
	}

	return NULL;
}

/* Takes the pointer's position on the whole screen. */
static void pointer_moved(struct region *rg, int x, int y) {
	struct output *previous = rg->focus;

	rg->focus = output_at(rg, x, y);

	if (rg->focus) {
		rg->px = x - rg->focus->geo.x;
		rg->py = y - rg->focus->geo.y;
	}

	if (!rg->dragging) {
		if (previous) {
			previous->dirty = true;
		}

		if (rg->focus) {
			rg->focus->dirty = true;
		}

		return;
	}

	/* A drag belongs to the monitor it started on, and stops at its edges. */
	struct output *o = rg->target;
	int nx = clampi(x - o->geo.x, 0, o->geo.w - 1);
	int ny = clampi(y - o->geo.y, 0, o->geo.h - 1);

	if (rg->moving) {
		rg->ax = clampi(rg->ax + (nx - rg->cx), 0, o->geo.w - 1);
		rg->ay = clampi(rg->ay + (ny - rg->cy), 0, o->geo.h - 1);
	}

	rg->cx = nx;
	rg->cy = ny;
	o->dirty = true;
}

static void pointer_button(struct region *rg, int button, bool pressed) {
	if (button == 3 && pressed) {
		rg->cancelled = rg->done = true;
		return;
	}

	if (button != 1) {
		return;
	}

	if (pressed) {
		struct output *o = rg->focus;

		if (!o || rg->dragging) {
			return;
		}

		rg->target = o;
		rg->dragging = true;
		rg->ax = rg->cx = rg->px;
		rg->ay = rg->cy = rg->py;
		o->dirty = true;
		return;
	}

	if (!rg->dragging) {
		return;
	}

	struct rect r = drag_rect(rg);

	if (r.w < MIN_DRAG && r.h < MIN_DRAG) {
		/* A stray click. Stay open and wait for a real drag. */
		rg->dragging = false;
		rg->target->dirty = true;

		if (rg->focus) {
			rg->focus->dirty = true;
		}

		return;
	}

	rg->result = r;
	rg->done = true;
}

static void handle_event(struct region *rg, xcb_generic_event_t *event) {
	switch (event->response_type & 0x7f) {
	case XCB_MOTION_NOTIFY: {
		xcb_motion_notify_event_t *e = (xcb_motion_notify_event_t *)event;
		pointer_moved(rg, e->root_x, e->root_y);
		break;
	}
	case XCB_BUTTON_PRESS:
	case XCB_BUTTON_RELEASE: {
		xcb_button_press_event_t *e = (xcb_button_press_event_t *)event;
		pointer_moved(rg, e->root_x, e->root_y);
		pointer_button(rg, e->detail, (event->response_type & 0x7f) == XCB_BUTTON_PRESS);
		break;
	}
	case XCB_KEY_PRESS:
	case XCB_KEY_RELEASE: {
		xcb_key_press_event_t *e = (xcb_key_press_event_t *)event;
		bool pressed = (event->response_type & 0x7f) == XCB_KEY_PRESS;

		if (rg->is_escape[e->detail] && pressed) {
			rg->cancelled = rg->done = true;
		}
		else if (rg->is_space[e->detail]) {
			rg->moving = pressed;
		}

		break;
	}
	case XCB_GE_GENERIC: {
		xcb_ge_generic_event_t *ge = (xcb_ge_generic_event_t *)event;

		if (!rg->vsync || ge->extension != rg->present_opcode ||
				ge->event_type != XCB_PRESENT_COMPLETE_NOTIFY) {
			break;
		}

		xcb_present_complete_notify_event_t *e = (xcb_present_complete_notify_event_t *)event;

		for (int i = 0; i < rg->count; i++) {
			if (rg->outputs[i].win == e->window) {
				rg->outputs[i].pending = false;
			}
		}

		break;
	}
	case XCB_EXPOSE: {
		xcb_expose_event_t *e = (xcb_expose_event_t *)event;

		for (int i = 0; i < rg->count; i++) {
			struct output *o = &rg->outputs[i];

			if (o->win != e->window) {
				continue;
			}

			int x0 = clampi(e->x, 0, o->geo.w), y0 = clampi(e->y, 0, o->geo.h);
			int x1 = clampi(e->x + e->width, 0, o->geo.w);
			int y1 = clampi(e->y + e->height, 0, o->geo.h);

			if (x1 <= x0 || y1 <= y0) {
				continue;
			}

			if (o->back) {
				xcb_copy_area(rg->conn, o->back, o->win, o->gc, (int16_t)x0, (int16_t)y0,
					(int16_t)x0, (int16_t)y0, (uint16_t)(x1 - x0), (uint16_t)(y1 - y0));
			}
			else {
				present(o, o->win, (struct rect){ x0, y0, x1 - x0, y1 - y0 });
			}
		}

		break;
	}
	}
}

/* Finds out which keys are Escape and Space on this keyboard. */
static void read_keymap(struct region *rg) {
	const xcb_setup_t *setup = xcb_get_setup(rg->conn);
	int first = setup->min_keycode;
	int count = setup->max_keycode - first + 1;

	xcb_get_keyboard_mapping_reply_t *reply = xcb_get_keyboard_mapping_reply(rg->conn,
		xcb_get_keyboard_mapping(rg->conn, (xcb_keycode_t)first, (uint8_t)count), NULL);

	if (!reply) {
		return;
	}

	const xcb_keysym_t *syms = xcb_get_keyboard_mapping_keysyms(reply);
	int per = reply->keysyms_per_keycode;
	int total = xcb_get_keyboard_mapping_keysyms_length(reply);

	for (int i = 0; i < total; i++) {
		int code = first + i / per;

		if (syms[i] == KEYSYM_ESCAPE) {
			rg->is_escape[code & 0xff] = true;
		}
		else if (syms[i] == KEYSYM_SPACE) {
			rg->is_space[code & 0xff] = true;
		}
	}

	free(reply);
}

static void load_cursor(struct region *rg) {
	xcb_cursor_context_t *ctx = NULL;

	if (xcb_cursor_context_new(rg->conn, rg->screen, &ctx) >= 0) {
		rg->cursor = xcb_cursor_load_cursor(ctx, "crosshair");
		xcb_cursor_context_free(ctx);
	}

	if (rg->cursor == XCB_CURSOR_NONE) {
		/* No cursor theme: the X server's own crosshair. */
		xcb_font_t font = xcb_generate_id(rg->conn);

		rg->cursor = xcb_generate_id(rg->conn);
		xcb_open_font(rg->conn, font, 6, "cursor");

		xcb_create_glyph_cursor(rg->conn, rg->cursor, font, font, 34, 35,
			0, 0, 0, 0xffff, 0xffff, 0xffff);

		xcb_close_font(rg->conn, font);
	}
}

static bool grab_pointer(struct region *rg) {
	for (int i = 0; i < POINTER_TRIES; i++) {
		if (i > 0) {
			nanosleep(&(struct timespec){ .tv_nsec = GRAB_PAUSE_MSEC * 1000000L }, NULL);
		}

		xcb_grab_pointer_reply_t *reply = xcb_grab_pointer_reply(rg->conn,
			xcb_grab_pointer(rg->conn, 0, rg->screen->root,
				XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE |
					XCB_EVENT_MASK_POINTER_MOTION,
				XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_WINDOW_NONE,
				rg->cursor, XCB_CURRENT_TIME),
			NULL);

		bool ok = reply && reply->status == XCB_GRAB_STATUS_SUCCESS;

		free(reply);

		if (ok) {
			return true;
		}

		if (xcb_connection_has_error(rg->conn)) {
			break;
		}
	}

	return false;
}

/* The keyboard only serves Escape and Space, and a right click cancels just
 * as well, so the overlay does not wait for it. */
static bool grab_keyboard(struct region *rg) {
	xcb_grab_keyboard_reply_t *reply = xcb_grab_keyboard_reply(rg->conn,
		xcb_grab_keyboard(rg->conn, 0, rg->screen->root, XCB_CURRENT_TIME,
			XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC),
		NULL);

	bool ok = reply && reply->status == XCB_GRAB_STATUS_SUCCESS;

	free(reply);
	return ok;
}

/* Frames that land between two refreshes of the monitor need the Present
 * extension, and XFixes to say which part of the window changed. */
static void setup_present(struct region *rg) {
	const xcb_query_extension_reply_t *ext = xcb_get_extension_data(rg->conn, &xcb_present_id);

	if (!ext || !ext->present || !x11_xfixes()) {
		return;
	}

	xcb_present_query_version_reply_t *version = xcb_present_query_version_reply(rg->conn,
		xcb_present_query_version(rg->conn, 1, 0), NULL);

	if (version) {
		rg->vsync = true;
		rg->present_opcode = ext->major_opcode;
		free(version);
	}
}

static long elapsed_msec(const struct timespec *since) {
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long)(now.tv_sec - since->tv_sec) * 1000 + (now.tv_nsec - since->tv_nsec) / 1000000;
}

/* The next event, waiting for it no longer than timeout milliseconds
 * (forever when that is negative). */
static xcb_generic_event_t *next_event(struct region *rg, int timeout, bool *lost) {
	xcb_generic_event_t *event = xcb_poll_for_event(rg->conn);

	if (!event && !xcb_connection_has_error(rg->conn)) {
		/* Waiting does not send what is still queued on our side, and the
		 * frame just drawn is exactly that. */
		xcb_flush(rg->conn);

		if (timeout < 0) {
			event = xcb_wait_for_event(rg->conn);
		}
		else {
			struct pollfd pfd = { .fd = xcb_get_file_descriptor(rg->conn), .events = POLLIN };

			poll(&pfd, 1, timeout);
			event = xcb_poll_for_event(rg->conn);
		}
	}

	if (!event && xcb_connection_has_error(rg->conn)) {
		*lost = true;
	}

	return event;
}

/* The overlay draws 8-bit XRGB. That is the screen's own format nearly
 * everywhere; where it is not, the server has such a visual to offer. */
static bool pick_visual(struct region *rg) {
	xcb_depth_iterator_t d = xcb_screen_allowed_depths_iterator(rg->screen);
	xcb_visualid_t found = XCB_NONE;

	for (; d.rem; xcb_depth_next(&d)) {
		if (d.data->depth != 24) {
			continue;
		}

		xcb_visualtype_iterator_t v = xcb_depth_visuals_iterator(d.data);

		for (; v.rem; xcb_visualtype_next(&v)) {
			bool fits = v.data->_class == XCB_VISUAL_CLASS_TRUE_COLOR &&
				v.data->red_mask == 0xff0000 && v.data->green_mask == 0xff00 &&
				v.data->blue_mask == 0xff;

			if (fits && (found == XCB_NONE || v.data->visual_id == rg->screen->root_visual)) {
				found = v.data->visual_id;
			}
		}
	}

	const uint16_t probe = 1;
	bool host_msb = *(const uint8_t *)&probe == 0;

	if (found == XCB_NONE || x11_bits_per_pixel(24) != 32 || host_msb != x11_msb_first()) {
		return false;
	}

	rg->visual = found;

	if (found == rg->screen->root_visual) {
		rg->colormap = rg->screen->default_colormap;
	}
	else {
		rg->colormap = xcb_generate_id(rg->conn);

		xcb_create_colormap(rg->conn, XCB_COLORMAP_ALLOC_NONE, rg->colormap,
			rg->screen->root, found);
	}

	return true;
}

/* ------------------------------------------------------------------------
 * Entry point
 * --------------------------------------------------------------------- */

enum region_result region_select(bool cursor, const char *font, double scale,
		struct image **out) {
	struct region rg = { .font = font };
	enum region_result result = REGION_ERROR;
	struct monitor *monitors = NULL;
	bool grabbed = false;

	if (!x11_open()) {
		return REGION_ERROR;
	}

	rg.conn = x11_connection();
	rg.screen = x11_screen();
	rg.scale = scale > 0.0 ? scale : x11_scale();

	if (!pick_visual(&rg)) {
		complain("this X server has no plain 24-bit visual for the overlay to draw in");
		return REGION_ERROR;
	}

	/* Freeze the whole screen in one go, before anything of ours is on it,
	 * so every monitor shows the same instant. */
	struct image *root = x11_capture_root(
		(struct rect){ 0, 0, rg.screen->width_in_pixels, rg.screen->height_in_pixels }, cursor);

	if (!root) {
		return REGION_ERROR;
	}

	int count = x11_monitors(&monitors);

	rg.outputs = calloc((size_t)(count > 0 ? count : 1), sizeof(*rg.outputs));

	if (!rg.outputs || count == 0) {
		complain("out of memory");
		image_free(root);
		goto out;
	}

	for (int i = 0; i < count; i++) {
		struct output *o = &rg.outputs[rg.count];

		memset(o, 0, sizeof(*o));
		o->rg = &rg;

		if (output_freeze(o, root, monitors[i].geo)) {
			rg.count++;
		}
		else {
			output_finish(o);
		}
	}

	image_free(root);

	if (rg.count == 0) {
		complain("no monitor could be captured");
		goto out;
	}

	read_keymap(&rg);
	load_cursor(&rg);
	setup_present(&rg);

	/* Before anything is shown: when the pointer cannot be had there is
	 * nothing to select with, and the screen is better left alone. */
	grabbed = grab_pointer(&rg);

	if (!grabbed) {
		complain("could not take hold of the pointer. Something else is holding it: an open "
			"menu, or a game. The window and monitor modes work without it.");

		goto out;
	}

	for (int i = 0; i < rg.count; i++) {
		output_show(&rg.outputs[i]);
	}

	rg.keyboard_tries = KEYBOARD_TRIES;

	xcb_query_pointer_reply_t *pointer = xcb_query_pointer_reply(rg.conn,
		xcb_query_pointer(rg.conn, rg.screen->root), NULL);

	if (pointer) {
		pointer_moved(&rg, pointer->root_x, pointer->root_y);
		free(pointer);
	}

	bool lost = false;

	while (!rg.done && !lost) {
		int timeout = -1;

		if (!rg.keyboard && rg.keyboard_tries > 0) {
			rg.keyboard_tries--;
			rg.keyboard = grab_keyboard(&rg);
			timeout = GRAB_PAUSE_MSEC;
		}

		for (int i = 0; i < rg.count; i++) {
			struct output *o = &rg.outputs[i];

			if (!o->dirty) {
				continue;
			}

			/* One frame at a time: the next is drawn when the server says
			 * the last one is on screen. The pointer motion that piles up
			 * meanwhile ends up in a single frame. */
			if (o->pending && elapsed_msec(&o->presented_at) < PRESENT_STALL_MSEC) {
				timeout = timeout < 0 ? PRESENT_STALL_MSEC : timeout;
				continue;
			}

			output_draw(o);
		}

		if (!rg.vsync) {
			/* Without Present, waiting for the server to catch up is what
			 * keeps us from drawing faster than it can show. */
			free(xcb_get_input_focus_reply(rg.conn, xcb_get_input_focus(rg.conn), NULL));
		}

		xcb_generic_event_t *event = next_event(&rg, timeout, &lost);

		while (event) {
			handle_event(&rg, event);
			free(event);
			event = rg.done ? NULL : xcb_poll_for_event(rg.conn);
		}
	}

	if (!rg.done) {
		complain("lost the connection to the X server");
	}
	else if (rg.cancelled) {
		result = REGION_CANCELLED;
	}
	else {
		*out = image_crop(rg.target->shot, rg.result);
		result = *out ? REGION_OK : REGION_ERROR;
	}

out:
	if (grabbed) {
		xcb_ungrab_pointer(rg.conn, XCB_CURRENT_TIME);
	}

	xcb_ungrab_keyboard(rg.conn, XCB_CURRENT_TIME);

	for (int i = 0; i < rg.count; i++) {
		output_finish(&rg.outputs[i]);
	}

	if (rg.cursor != XCB_CURSOR_NONE) {
		xcb_free_cursor(rg.conn, rg.cursor);
	}

	if (rg.colormap != rg.screen->default_colormap) {
		xcb_free_colormap(rg.conn, rg.colormap);
	}

	/* Once this answer is in, the server has taken the overlay down. */
	closed_composited = x11_compositing();
	clock_gettime(CLOCK_MONOTONIC, &closed_at);

	free(rg.outputs);
	free(monitors);
	return result;
}

void region_settle(void) {
	if (!closed_composited) {
		return;
	}

	struct timespec until = closed_at;

	until.tv_nsec += SETTLE_NSEC;

	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}

	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR) {
		/* Interrupted: go back to waiting for the same moment. */
	}
}
