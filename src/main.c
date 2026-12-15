/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "clipboard.h"
#include "image.h"
#include "x11.h"
#include "region.h"

enum {
	EXIT_OK = 0,
	EXIT_ERROR = 1,
	EXIT_CANCELLED = 2,
};

enum {
	OPT_SHADOW = 256,
	OPT_NO_DECORATION,
	OPT_FONT,
	OPT_SCALE,
};

struct config {
	const char *mode;
	const char *dir;
	const char *file;
	const char *monitor;
	const char *font;
	double wait, scale;
	bool save, no_clipboard;
	bool cursor, shadow, no_decoration;
};

void complain(const char *fmt, ...) {
	va_list args;

	fputs("getshot: ", stderr);
	va_start(args, fmt);
	vfprintf(stderr, fmt, args);
	va_end(args);
	fputc('\n', stderr);
}

static void usage(FILE *out) {
	fputs(
		"Usage: getshot <mode> [options]\n"
		"\n"
		"Modes:\n"
		"  region    Freeze the screen and drag out a rectangle\n"
		"  window    The active window\n"
		"  monitor   The active monitor (or the one named with --monitor)\n"
		"  all       Every monitor in one image\n"
		"\n"
		"Options:\n"
		"  -s, --save           Also save a file, into <Pictures>/Screenshots\n"
		"  -d, --dir DIR        Also save a file, into DIR\n"
		"  -f, --file FILE      Also save a file, to exactly FILE\n"
		"  -c, --no-clipboard   Do not copy the image to the clipboard\n"
		"  -m, --monitor NAME   Monitor to capture in monitor mode (e.g. DP-1)\n"
		"  -p, --pointer        Include the mouse pointer\n"
		"  -w, --wait SECONDS   Wait before capturing\n"
		"      --shadow         Window mode: include the window's shadow\n"
		"      --no-decoration  Window mode: leave out the title bar and borders\n"
		"      --font FAMILY    Region mode: font of the size label (default: monospace)\n"
		"      --scale FACTOR   Region mode: size of the overlay (default: Xft.dpi / 96)\n"
		"  -h, --help           Show this help\n"
		"  -V, --version        Show the version\n"
		"\n"
		"In region mode: drag to select, hold Space to move the selection,\n"
		"Escape or right click to cancel.\n"
		"\n"
		"The image goes to the clipboard. When a file is saved as well, its\n"
		"path is printed on standard output.\n"
		"Exit status: 0 captured, 1 error, 2 cancelled.\n",
		out);
}

/* ------------------------------------------------------------------------
 * Where the file goes
 * --------------------------------------------------------------------- */

static char *pictures_dir(void) {
	const char *home = getenv("HOME");
	const char *config = getenv("XDG_CONFIG_HOME");
	char *path = NULL, *result = NULL;

	if (!home || !*home) {
		return strdup(".");
	}

	if (config && *config) {
		if (asprintf(&path, "%s/user-dirs.dirs", config) < 0) {
			path = NULL;
		}
	}
	else if (asprintf(&path, "%s/.config/user-dirs.dirs", home) < 0) {
		path = NULL;
	}

	FILE *fp = path ? fopen(path, "r") : NULL;
	free(path);

	if (fp) {
		static const char key[] = "XDG_PICTURES_DIR=\"";
		char line[4096];

		while (!result && fgets(line, sizeof(line), fp)) {
			char *value = line + strspn(line, " \t");

			if (strncmp(value, key, sizeof(key) - 1) != 0) {
				continue;
			}

			value += sizeof(key) - 1;
			char *end = strchr(value, '"');

			if (!end) {
				continue;
			}

			*end = '\0';

			if (strncmp(value, "$HOME", 5) == 0) {
				if (asprintf(&result, "%s%s", home, value + 5) < 0) {
					result = NULL;
				}
			}
			else if (value[0] == '/') {
				result = strdup(value);
			}
		}

		fclose(fp);
	}

	if (!result && asprintf(&result, "%s/Pictures", home) < 0) {
		result = NULL;
	}

	return result;
}

static bool make_dirs(const char *dir) {
	if (!*dir) {
		errno = ENOENT;
		return false;
	}

	char *copy = strdup(dir);

	if (!copy) {
		return false;
	}

	for (char *p = copy + 1; *p; p++) {
		if (*p == '/') {
			*p = '\0';
			mkdir(copy, 0755);
			*p = '/';
		}
	}

	bool ok = mkdir(copy, 0755) == 0 || errno == EEXIST;
	free(copy);
	return ok;
}

static bool write_all(int fd, const uint8_t *data, size_t len) {
	while (len > 0) {
		ssize_t n = write(fd, data, len);

		if (n < 0 && errno == EINTR) {
			continue;
		}

		if (n <= 0) {
			return false;
		}

		data += n;
		len -= (size_t)n;
	}

	return true;
}

/* Returns the path written to, or NULL. */
static char *save(const struct config *cfg, const uint8_t *png, size_t len) {
	char *path = NULL;
	int fd = -1;

	if (cfg->file) {
		path = strdup(cfg->file);
		fd = path ? open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644) : -1;
	}
	else {
		char *dir = NULL;

		if (cfg->dir) {
			dir = strdup(cfg->dir);
		}
		else {
			char *pictures = pictures_dir();

			if (pictures && asprintf(&dir, "%s/Screenshots", pictures) < 0) {
				dir = NULL;
			}

			free(pictures);
		}

		if (!dir || !make_dirs(dir)) {
			complain("could not create %s: %s", dir ? dir : "the screenshot folder", strerror(errno));
			free(dir);
			return NULL;
		}

		char stamp[64];
		time_t now = time(NULL);
		struct tm tm;

		localtime_r(&now, &tm);
		strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M", &tm);

		/* Two captures in the same minute get a suffix, nothing is ever
		 * overwritten. */
		for (int i = 1; i < 1000 && fd < 0; i++) {
			free(path);
			path = NULL;

			int r = i == 1 ?
				asprintf(&path, "%s/ss_%s.png", dir, stamp) :
				asprintf(&path, "%s/ss_%s_%d.png", dir, stamp, i);

			if (r < 0) {
				path = NULL;
				break;
			}

			fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);

			if (fd < 0 && errno != EEXIST) {
				break;
			}
		}

		free(dir);
	}

	if (fd < 0) {
		complain("could not create %s: %s", path ? path : "the file", strerror(errno));
		free(path);
		return NULL;
	}

	bool ok = write_all(fd, png, len);

	if (close(fd) != 0) {
		ok = false;
	}

	if (!ok) {
		complain("could not write %s: %s", path, strerror(errno));
		free(path);
		return NULL;
	}

	return path;
}

/* ------------------------------------------------------------------------
 * Main
 * --------------------------------------------------------------------- */

static bool parse(int argc, char **argv, struct config *cfg, int *status) {
	static const struct option options[] = {
		{ "dir", required_argument, NULL, 'd' },
		{ "file", required_argument, NULL, 'f' },
		{ "save", no_argument, NULL, 's' },
		{ "no-clipboard", no_argument, NULL, 'c' },
		{ "monitor", required_argument, NULL, 'm' },
		{ "pointer", no_argument, NULL, 'p' },
		{ "wait", required_argument, NULL, 'w' },
		{ "shadow", no_argument, NULL, OPT_SHADOW },
		{ "no-decoration", no_argument, NULL, OPT_NO_DECORATION },
		{ "font", required_argument, NULL, OPT_FONT },
		{ "scale", required_argument, NULL, OPT_SCALE },
		{ "help", no_argument, NULL, 'h' },
		{ "version", no_argument, NULL, 'V' },
		{ 0 },
	};

	int opt;

	while ((opt = getopt_long(argc, argv, "sd:f:cm:pw:hV", options, NULL)) != -1) {
		switch (opt) {
		case 'd':
			cfg->dir = optarg;
			cfg->save = true;
			break;
		case 'f':
			cfg->file = optarg;
			cfg->save = true;
			break;
		case 's':
			cfg->save = true;
			break;
		case 'c':
			cfg->no_clipboard = true;
			break;
		case 'm':
			cfg->monitor = optarg;
			break;
		case 'p':
			cfg->cursor = true;
			break;
		case 'w': {
			char *end = NULL;
			cfg->wait = strtod(optarg, &end);

			if (end == optarg || *end || cfg->wait < 0 || cfg->wait > 3600) {
				complain("--wait wants a number of seconds, not \"%s\"", optarg);
				*status = EXIT_ERROR;
				return false;
			}

			break;
		}
		case OPT_SHADOW:
			cfg->shadow = true;
			break;
		case OPT_NO_DECORATION:
			cfg->no_decoration = true;
			break;
		case OPT_FONT:
			cfg->font = optarg;
			break;
		case OPT_SCALE: {
			char *end = NULL;
			cfg->scale = strtod(optarg, &end);

			if (end == optarg || *end || cfg->scale < 0.5 || cfg->scale > 8) {
				complain("--scale wants a factor between 0.5 and 8, not \"%s\"", optarg);
				*status = EXIT_ERROR;
				return false;
			}

			break;
		}
		case 'h':
			usage(stdout);
			*status = EXIT_OK;
			return false;
		case 'V':
			puts("getshot " GETSHOT_VERSION);
			*status = EXIT_OK;
			return false;
		default:
			fputs("Try 'getshot --help'.\n", stderr);
			*status = EXIT_ERROR;
			return false;
		}
	}

	if (optind >= argc) {
		usage(stderr);
		*status = EXIT_ERROR;
		return false;
	}

	cfg->mode = argv[optind];

	if (cfg->no_clipboard && !cfg->save) {
		complain("--no-clipboard without --save, --dir or --file leaves nothing to do");
		*status = EXIT_ERROR;
		return false;
	}

	if (optind + 1 < argc) {
		complain("unexpected argument \"%s\"", argv[optind + 1]);
		*status = EXIT_ERROR;
		return false;
	}

	return true;
}

int main(int argc, char **argv) {
	struct config cfg = {0};
	int status = EXIT_ERROR;

	if (!parse(argc, argv, &cfg, &status)) {
		return status;
	}

	bool is_region = strcmp(cfg.mode, "region") == 0;
	bool is_window = strcmp(cfg.mode, "window") == 0;
	bool is_monitor = strcmp(cfg.mode, "monitor") == 0;
	bool is_all = strcmp(cfg.mode, "all") == 0;

	if (!is_region && !is_window && !is_monitor && !is_all) {
		complain("unknown mode \"%s\" (expected region, window, monitor or all)", cfg.mode);
		return EXIT_ERROR;
	}

	if (cfg.wait > 0) {
		struct timespec ts = {
			.tv_sec = (time_t)cfg.wait,
			.tv_nsec = (long)((cfg.wait - (double)(time_t)cfg.wait) * 1e9),
		};

		nanosleep(&ts, NULL);
	}

	struct image *img = NULL;

	if (is_region) {
		enum region_result r = region_select(cfg.cursor, cfg.font, cfg.scale, &img);

		if (r == REGION_CANCELLED) {
			x11_close();
			region_settle();
			return EXIT_CANCELLED;
		}
	}
	else if (is_window) {
		img = x11_capture_window(cfg.cursor, !cfg.no_decoration, cfg.shadow);
	}
	else if (is_monitor) {
		img = x11_capture_screen(cfg.monitor, cfg.cursor);
	}
	else {
		img = x11_capture_workspace(cfg.cursor);
	}

	/* Nothing of ours is left on the server from here on, and the process
	 * that stays behind for the clipboard opens a connection of its own. */
	x11_close();

	if (!img) {
		return EXIT_ERROR;
	}

	uint8_t *png = NULL;
	size_t png_len = 0;

	if (!image_encode_png(img, &png, &png_len)) {
		image_free(img);
		return EXIT_ERROR;
	}

	image_free(img);
	status = EXIT_OK;

	if (cfg.save) {
		char *path = save(&cfg, png, png_len);

		if (path) {
			puts(path);
			fflush(stdout);
			free(path);
		}
		else {
			status = EXIT_ERROR;
		}
	}

	if (!cfg.no_clipboard && !clipboard_offer_png(png, png_len)) {
		status = EXIT_ERROR;
	}

	free(png);

	if (is_region) {
		region_settle();
	}

	return status;
}
