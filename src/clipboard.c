/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xcb/xcb.h>

#include "clipboard.h"

/* A paste that stops answering is given up on after this long. */
#define STALL_MSEC 10000

/* An image too large for one request is handed over in pieces (ICCCM calls
 * this INCR): the requestor deletes the property to ask for the next one. */
struct transfer {
	struct transfer *next;
	xcb_window_t requestor;
	xcb_atom_t property;
	size_t offset;
};

struct keeper {
	xcb_connection_t *conn;
	xcb_window_t window;
	xcb_atom_t clipboard, targets, timestamp, image_png, incr;
	xcb_timestamp_t time;
	const uint8_t *png;
	size_t len, chunk;
	struct transfer *transfers;
	bool replaced;
};

static xcb_atom_t atom(xcb_connection_t *conn, const char *name) {
	xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(conn,
		xcb_intern_atom(conn, 0, (uint16_t)strlen(name), name), NULL);

	xcb_atom_t result = reply ? reply->atom : XCB_ATOM_NONE;
	free(reply);
	return result;
}

static bool requestor_busy(const struct keeper *k, xcb_window_t requestor) {
	for (const struct transfer *t = k->transfers; t; t = t->next) {
		if (t->requestor == requestor) {
			return true;
		}
	}

	return false;
}

static void transfer_drop(struct keeper *k, struct transfer *gone) {
	for (struct transfer **p = &k->transfers; *p; p = &(*p)->next) {
		if (*p == gone) {
			*p = gone->next;
			break;
		}
	}

	if (!requestor_busy(k, gone->requestor)) {
		xcb_change_window_attributes(k->conn, gone->requestor, XCB_CW_EVENT_MASK,
			(uint32_t[]){ XCB_EVENT_MASK_NO_EVENT });
	}

	free(gone);
}

/* Hands over the next piece. An empty one tells the requestor it has
 * everything. */
static void transfer_step(struct keeper *k, struct transfer *t) {
	size_t n = k->len - t->offset;

	n = n > k->chunk ? k->chunk : n;

	xcb_change_property(k->conn, XCB_PROP_MODE_REPLACE, t->requestor, t->property,
		k->image_png, 8, (uint32_t)n, k->png + t->offset);

	t->offset += n;

	if (n == 0) {
		transfer_drop(k, t);
	}
}

static void answer(struct keeper *k, const xcb_selection_request_event_t *req) {
	/* Clients from before ICCCM leave the property out and mean the target. */
	xcb_atom_t property = req->property ? req->property : req->target;
	bool ok = true;

	if (req->selection != k->clipboard) {
		ok = false;
	}
	else if (req->target == k->targets) {
		xcb_atom_t list[] = { k->targets, k->timestamp, k->image_png };

		xcb_change_property(k->conn, XCB_PROP_MODE_REPLACE, req->requestor, property,
			XCB_ATOM_ATOM, 32, 3, list);
	}
	else if (req->target == k->timestamp) {
		xcb_change_property(k->conn, XCB_PROP_MODE_REPLACE, req->requestor, property,
			XCB_ATOM_INTEGER, 32, 1, &k->time);
	}
	else if (req->target == k->image_png && k->len <= k->chunk) {
		xcb_change_property(k->conn, XCB_PROP_MODE_REPLACE, req->requestor, property,
			k->image_png, 8, (uint32_t)k->len, k->png);
	}
	else if (req->target == k->image_png) {
		struct transfer *t = calloc(1, sizeof(*t));

		if (t) {
			uint32_t size = (uint32_t)k->len;

			t->requestor = req->requestor;
			t->property = property;
			t->next = k->transfers;
			k->transfers = t;

			/* Watch the requestor's properties first, or its first request
			 * for more could slip by. */
			xcb_change_window_attributes(k->conn, req->requestor, XCB_CW_EVENT_MASK,
				(uint32_t[]){ XCB_EVENT_MASK_PROPERTY_CHANGE });

			xcb_change_property(k->conn, XCB_PROP_MODE_REPLACE, req->requestor, property,
				k->incr, 32, 1, &size);
		}
		else {
			ok = false;
		}
	}
	else {
		ok = false;
	}

	/* Events are always 32 bytes on the wire. */
	union {
		xcb_selection_notify_event_t notify;
		char raw[32];
	} event = {0};

	event.notify.response_type = XCB_SELECTION_NOTIFY;
	event.notify.time = req->time;
	event.notify.requestor = req->requestor;
	event.notify.selection = req->selection;
	event.notify.target = req->target;
	event.notify.property = ok ? property : XCB_ATOM_NONE;

	xcb_send_event(k->conn, 0, req->requestor, XCB_EVENT_MASK_NO_EVENT, event.raw);
}

static void handle_event(struct keeper *k, const xcb_generic_event_t *event) {
	switch (event->response_type & 0x7f) {
	case XCB_SELECTION_CLEAR: {
		const xcb_selection_clear_event_t *e = (const xcb_selection_clear_event_t *)event;

		if (e->selection == k->clipboard) {
			k->replaced = true;
		}

		break;
	}
	case XCB_SELECTION_REQUEST:
		answer(k, (const xcb_selection_request_event_t *)event);
		break;
	case XCB_PROPERTY_NOTIFY: {
		const xcb_property_notify_event_t *e = (const xcb_property_notify_event_t *)event;

		if (e->state != XCB_PROPERTY_DELETE) {
			break;
		}

		for (struct transfer *t = k->transfers; t; t = t->next) {
			if (t->requestor == e->window && t->property == e->atom) {
				transfer_step(k, t);
				break;
			}
		}

		break;
	}
	}
}

/* The X server's idea of "now", which is what a selection has to be
 * claimed with. It comes back on any property change of our own. */
static bool fetch_time(struct keeper *k) {
	xcb_change_property(k->conn, XCB_PROP_MODE_REPLACE, k->window, XCB_ATOM_WM_NAME,
		XCB_ATOM_STRING, 8, 17, "getshot-clipboard");

	xcb_flush(k->conn);

	for (;;) {
		xcb_generic_event_t *event = xcb_wait_for_event(k->conn);

		if (!event) {
			return false;
		}

		bool found = (event->response_type & 0x7f) == XCB_PROPERTY_NOTIFY;

		if (found) {
			k->time = ((xcb_property_notify_event_t *)event)->time;
		}

		free(event);

		if (found) {
			return true;
		}
	}
}

static void keeper_main(const uint8_t *png, size_t len, int ready_fd) {
	struct keeper k = { .png = png, .len = len };

	setsid();
	prctl(PR_SET_NAME, "getshot-clip");
	signal(SIGPIPE, SIG_IGN);

	/* Anyone waiting on our stdout (a script capturing the path, say) must
	 * not be kept waiting by this process. */
	int null = open("/dev/null", O_RDWR | O_CLOEXEC);

	if (null >= 0) {
		dup2(null, STDIN_FILENO);
		dup2(null, STDOUT_FILENO);
	}

	int number = 0;

	k.conn = xcb_connect(NULL, &number);

	if (xcb_connection_has_error(k.conn)) {
		complain("clipboard: could not connect to the X server");
		_exit(1);
	}

	xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(k.conn));

	for (int i = 0; i < number && it.rem > 1; i++) {
		xcb_screen_next(&it);
	}

	/* A window nobody sees, which is what owns the clipboard. */
	k.window = xcb_generate_id(k.conn);

	xcb_create_window(k.conn, XCB_COPY_FROM_PARENT, k.window, it.data->root,
		-10, -10, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, it.data->root_visual,
		XCB_CW_EVENT_MASK, (uint32_t[]){ XCB_EVENT_MASK_PROPERTY_CHANGE });

	k.clipboard = atom(k.conn, "CLIPBOARD");
	k.targets = atom(k.conn, "TARGETS");
	k.timestamp = atom(k.conn, "TIMESTAMP");
	k.image_png = atom(k.conn, "image/png");
	k.incr = atom(k.conn, "INCR");

	size_t limit = (size_t)xcb_get_maximum_request_length(k.conn) * 4;

	k.chunk = limit > 8192 ? limit - 4096 : 4096;
	k.chunk = k.chunk > ((size_t)1 << 22) ? ((size_t)1 << 22) : k.chunk;

	if (!fetch_time(&k)) {
		complain("clipboard: lost the connection to the X server");
		_exit(1);
	}

	xcb_set_selection_owner(k.conn, k.window, k.clipboard, k.time);

	xcb_get_selection_owner_reply_t *owner = xcb_get_selection_owner_reply(k.conn,
		xcb_get_selection_owner(k.conn, k.clipboard), NULL);

	if (!owner || owner->owner != k.window) {
		complain("clipboard: the X server did not hand over the clipboard");
		_exit(1);
	}

	free(owner);

	/* Tell the parent it may leave, then go quiet. */
	if (write(ready_fd, "1", 1) < 0) {
		_exit(1);
	}

	close(ready_fd);

	if (null >= 0) {
		dup2(null, STDERR_FILENO);
	}

	/* Serve pastes until someone else copies something, and then only for
	 * as long as it takes to finish the ones under way. */
	for (;;) {
		xcb_generic_event_t *event;

		while ((event = xcb_poll_for_event(k.conn))) {
			handle_event(&k, event);
			free(event);
		}

		xcb_flush(k.conn);

		if (xcb_connection_has_error(k.conn) || (k.replaced && !k.transfers)) {
			break;
		}

		struct pollfd pfd = { .fd = xcb_get_file_descriptor(k.conn), .events = POLLIN };
		int r = poll(&pfd, 1, k.transfers ? STALL_MSEC : -1);

		if (r == 0) {
			while (k.transfers) {
				transfer_drop(&k, k.transfers);
			}
		}
		else if (r < 0 && errno != EINTR) {
			break;
		}
	}

	_exit(0);
}

bool clipboard_offer_png(const uint8_t *png, size_t len) {
	int fds[2];

	if (pipe2(fds, O_CLOEXEC) < 0) {
		complain("clipboard: pipe: %s", strerror(errno));
		return false;
	}

	/* Fork twice so the keeper is nobody's child and never becomes a zombie. */
	pid_t pid = fork();

	if (pid < 0) {
		complain("clipboard: fork: %s", strerror(errno));
		close(fds[0]);
		close(fds[1]);
		return false;
	}

	if (pid == 0) {
		close(fds[0]);

		if (fork() != 0) {
			_exit(0);
		}

		keeper_main(png, len, fds[1]);
		_exit(0);
	}

	close(fds[1]);
	waitpid(pid, NULL, 0);

	struct pollfd pfd = { .fd = fds[0], .events = POLLIN };
	char byte = 0;
	bool ok = false;

	if (poll(&pfd, 1, 3000) > 0) {
		ok = read(fds[0], &byte, 1) == 1;
	}

	close(fds[0]);

	if (!ok) {
		complain("clipboard: the image was not copied");
	}

	return ok;
}
