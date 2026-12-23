/****************************************************************************

    xd2031 filesystem server - curses shell
    Settings that are kept in the dot-file

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.

****************************************************************************/

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "settings.h"

// ----------------------------------------------------------------------------
// strings

static void *check(void *p) {
	if (p == NULL) {
		abort();
	}
	return p;
}

char *xstrdup(const char *s) {
	return check(strdup(s));
}

char *xasprintf(const char *fmt, ...) {

	va_list args;

	va_start(args, fmt);
	int len = vsnprintf(NULL, 0, fmt, args);
	va_end(args);

	char *s = check(malloc(len + 1));

	va_start(args, fmt);
	vsnprintf(s, len + 1, fmt, args);
	va_end(args);

	return s;
}

void set_str(char **var, const char *value) {
	// value may be part of the old string
	char *n = xstrdup(value);
	free(*var);
	*var = n;
}

// ----------------------------------------------------------------------------
// lists

int loclist_find(const loclist_t *l, const char *loc) {
	for (int i = 0; i < l->num; i++) {
		if (!strcmp(l->loc[i], loc)) {
			return i;
		}
	}
	return -1;
}

static void loclist_append(loclist_t *l, const char *loc) {
	l->loc = check(realloc(l->loc, (l->num + 1) * sizeof(char*)));
	l->loc[l->num++] = xstrdup(loc);
}

bool loclist_add(loclist_t *l, const char *loc) {
	if (loclist_find(l, loc) >= 0) {
		return false;
	}
	loclist_append(l, loc);
	return true;
}

void loclist_remove(loclist_t *l, int pos) {
	free(l->loc[pos]);
	l->num--;
	memmove(&l->loc[pos], &l->loc[pos + 1], (l->num - pos) * sizeof(char*));
}

void loclist_use(loclist_t *l, const char *loc, int maxlen) {

	int pos = loclist_find(l, loc);
	if (pos < 0) {
		loclist_append(l, loc);
		pos = l->num - 1;
	}
	// move to the front
	char *p = l->loc[pos];
	memmove(&l->loc[1], &l->loc[0], pos * sizeof(char*));
	l->loc[0] = p;

	while (l->num > maxlen) {
		loclist_remove(l, l->num - 1);
	}
}

static void loclist_free(loclist_t *l) {
	while (l->num > 0) {
		loclist_remove(l, l->num - 1);
	}
	free(l->loc);
	l->loc = NULL;
}

// ----------------------------------------------------------------------------
// file

static const struct {
	const char *key;
	size_t offset;
} str_keys[] = {
	{ "server",	offsetof(settings_t, server) },
	{ "device",	offsetof(settings_t, device) },
	{ "socket",	offsetof(settings_t, socket) },
	{ "tools",	offsetof(settings_t, tools) },
	{ "config",	offsetof(settings_t, config) },
	{ "rundir",	offsetof(settings_t, rundir) },
	{ "xcmd",	offsetof(settings_t, xcmds) },
	{ "iecunit",	offsetof(settings_t, iec_unit) },
	{ "ieeeunit",	offsetof(settings_t, ieee_unit) },
	{ "lastdir",	offsetof(settings_t, lastdir) },
};
#define	NUM_STR_KEYS	((int)(sizeof(str_keys) / sizeof(str_keys[0])))

#define	STR_VAR(s, i)	((char**)((char*)(s) + str_keys[i].offset))

bool is_remote(const char *loc) {

	static const char *providers[] = { "ftp:", "ftps:", "sftp:", "http:", "https:", NULL };

	for (int i = 0; providers[i]; i++) {
		if (!strncasecmp(loc, providers[i], strlen(providers[i]))) {
			return true;
		}
	}
	return false;
}

char *settings_default_name(void) {

	const char *home = getenv("HOME");
	if (home == NULL || *home == 0) {
		struct passwd *pw = getpwuid(getuid());
		home = pw ? pw->pw_dir : ".";
	}
	return xasprintf("%s/.xdshell", home);
}

static void settings_parse(settings_t *s, const char *line) {

	const char *p = line;
	while (isspace((unsigned char)*p)) {
		p++;
	}
	if (*p == 0 || *p == '#') {
		return;
	}

	const char *value = strchr(p, '=');
	if (value != NULL) {
		size_t len = value - p;
		value++;

		for (int i = 0; i < NUM_STR_KEYS; i++) {
			if (len == strlen(str_keys[i].key) && !strncmp(p, str_keys[i].key, len)) {
				set_str(STR_VAR(s, i), value);
				return;
			}
		}
		if (len == 7 && !strncmp(p, "verbose", len)) {
			s->verbose = !strcmp(value, "1");
			return;
		}
		if (len == 10 && !strncmp(p, "verifycert", len)) {
			s->verify_cert = strcmp(value, "0") != 0;
			return;
		}
		if (len == 6 && !strncmp(p, "drive", 5) && isdigit((unsigned char)p[5])) {
			if (*value) {
				set_str(&s->drives[p[5] - '0'], value);
			}
			return;
		}
		if (len == 6 && !strncmp(p, "recent", len)) {
			if (*value && s->recent.num < MAX_RECENT) {
				loclist_add(&s->recent, value);
			}
			return;
		}
		if (len == 8 && !strncmp(p, "favorite", len)) {
			if (*value) {
				loclist_add(&s->favorites, value);
			}
			return;
		}
	}
	loclist_append(&s->unknown, line);
}

int settings_load(settings_t *s, const char *filename) {

	memset(s, 0, sizeof(*s));
	s->verify_cert = true;
	s->filename = xstrdup(filename);
	for (int i = 0; i < NUM_STR_KEYS; i++) {
		set_str(STR_VAR(s, i), "");
	}
	set_str(&s->device, "auto");

	FILE *f = fopen(filename, "r");
	if (f == NULL) {
		return errno == ENOENT ? 0 : -1;
	}

	char *line = NULL;
	size_t size = 0;
	ssize_t len;

	errno = 0;
	while ((len = getline(&line, &size, f)) >= 0) {
		while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
			line[--len] = 0;
		}
		settings_parse(s, line);
		errno = 0;
	}
	// e.g. when it is a directory
	int err = ferror(f) ? (errno ? errno : EIO) : 0;

	free(line);
	fclose(f);

	errno = err;
	return err ? -1 : 0;
}

/*
 * Write to a temporary file first, so the old settings are not lost when there
 * is a problem
 */
int settings_save(const settings_t *s) {

	// Do not replace a symlink by a file, when somebody manages the dot-files that way
	char *target = realpath(s->filename, NULL);
	if (target == NULL) {
		target = xstrdup(s->filename);
	}

	char *tmpname = xasprintf("%s.XXXXXX", target);
	int fd = mkstemp(tmpname);
	if (fd < 0) {
		int err = errno;
		free(tmpname);
		free(target);
		errno = err;
		return -1;
	}

	struct stat st;
	if (stat(target, &st) == 0) {
		// it still can be written if this fails, only with less permissions
		if (fchmod(fd, st.st_mode & 0777) < 0) {
			errno = 0;
		}
	}

	FILE *f = check(fdopen(fd, "w"));

	fprintf(f, "# Settings of xdshell. This file is written by xdshell, so comments get lost.\n\n");

	for (int i = 0; i < NUM_STR_KEYS; i++) {
		fprintf(f, "%s=%s\n", str_keys[i].key, *STR_VAR(s, i));
	}
	fprintf(f, "verbose=%d\n", s->verbose ? 1 : 0);
	fprintf(f, "verifycert=%d\n\n", s->verify_cert ? 1 : 0);

	for (int i = 0; i < NUM_DRIVES; i++) {
		if (s->drives[i]) {
			fprintf(f, "drive%d=%s\n", i, s->drives[i]);
		}
	}
	for (int i = 0; i < s->favorites.num; i++) {
		fprintf(f, "favorite=%s\n", s->favorites.loc[i]);
	}
	for (int i = 0; i < s->recent.num; i++) {
		fprintf(f, "recent=%s\n", s->recent.loc[i]);
	}
	for (int i = 0; i < s->unknown.num; i++) {
		fprintf(f, "%s\n", s->unknown.loc[i]);
	}

	int err = 0;
	if (fflush(f) || fsync(fd)) {
		err = errno;
	}
	if (fclose(f) && !err) {
		err = errno;
	}
	if (!err && rename(tmpname, target) < 0) {
		err = errno;
	}
	if (err) {
		unlink(tmpname);
	}
	free(tmpname);
	free(target);
	errno = err;
	return err ? -1 : 0;
}

void settings_free(settings_t *s) {

	free(s->filename);
	for (int i = 0; i < NUM_STR_KEYS; i++) {
		free(*STR_VAR(s, i));
	}
	for (int i = 0; i < NUM_DRIVES; i++) {
		free(s->drives[i]);
	}
	loclist_free(&s->recent);
	loclist_free(&s->favorites);
	loclist_free(&s->unknown);
	memset(s, 0, sizeof(*s));
}
