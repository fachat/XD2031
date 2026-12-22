/****************************************************************************

    xd2031 filesystem server - curses shell
    Select a location to assign to a drive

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
#include <curses.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "selector.h"
#include "server.h"
#include "ui.h"

// ----------------------------------------------------------------------------
// helpers

const char *location_text(const char *loc) {
	return strncmp(loc, "fs:", 3) ? loc : loc + 3;
}

static bool is_dir(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static char *join(const char *dir, const char *name) {
	return xasprintf("%s%s%s", dir, dir[strlen(dir) - 1] == '/' ? "" : "/", name);
}

static char *parent_of(const char *path) {
	char *p = xstrdup(path);
	char *slash = strrchr(p, '/');
	if (slash != NULL) {
		// keep the "/" of the root
		slash[slash == p ? 1 : 0] = 0;
	}
	return p;
}

char *full_path(const char *path, const char *dir) {

	char *p;
	const char *home = getenv("HOME");

	if (path[0] == '~' && (path[1] == '/' || path[1] == 0) && home) {
		p = xasprintf("%s%s", home, path + 1);
	} else
	if (path[0] == '/') {
		p = xstrdup(path);
	} else {
		char *cwd = dir ? xstrdup(dir) : getcwd(NULL, 0);
		p = join(cwd ? cwd : "/", path);
		free(cwd);
	}
	for (size_t l = strlen(p); l > 1 && p[l - 1] == '/'; l--) {
		p[l - 1] = 0;
	}
	return p;
}

void save_settings(const settings_t *s) {
	if (settings_save(s) < 0) {
		ui_message(UI_ERROR, "Can not save settings to %s: %s", s->filename, strerror(errno));
	}
}

// ----------------------------------------------------------------------------
// lists of locations

typedef struct {
	const loclist_t *list;
	int pos;
	int top;
	bool digits;
} listview_t;

static void draw_list(void *data, int y, int height) {

	listview_t *v = data;

	if (v->list->num == 0) {
		ui_text(y + 1, 2, COLS - 2, "The list is empty", UI_DIM, false, false);
		return;
	}
	y++;
	height--;
	ui_list_scroll(v->pos, &v->top, v->list->num, height);

	for (int i = 0; i < height && v->top + i < v->list->num; i++) {
		int n = v->top + i;
		char num[4] = "  ";
		if (v->digits && n < 10) {
			num[1] = '0' + n;
		}
		ui_text(y + i, 0, 4, num, UI_NORMAL, false, false);
		ui_text(y + i, 4, COLS - 4, location_text(v->list->loc[n]), UI_NORMAL, n == v->pos, true);
	}
}

char *select_from_list(const char *title, const loclist_t *list) {

	listview_t v = { list, 0, 0, true };
	screen_t scr = { title, "Up/Down,Return select  0-9 select directly  Left,Esc back", draw_list, &v, NULL };
	int sel = -1;

	ui_push(&scr);
	for (;;) {
		int key = ui_getkey();

		if (key == UI_KEY_ESC || key == KEY_LEFT || key == 'q') {
			break;
		}
		if (ui_list_key(key, &v.pos, list->num)) {
			continue;
		}
		if (key == UI_KEY_RETURN && list->num > 0) {
			sel = v.pos;
			break;
		}
		if (key >= '0' && key <= '9' && key - '0' < list->num) {
			sel = key - '0';
			break;
		}
	}
	ui_pop();

	return sel < 0 ? NULL : xstrdup(list->loc[sel]);
}

void edit_favorites(settings_t *s) {

	loclist_t *list = &s->favorites;
	listview_t v = { list, 0, 0, true };
	screen_t scr = { " Favorites", "Up/Down move  d delete  n new  Left,Esc back", draw_list, &v, NULL };

	ui_push(&scr);
	for (;;) {
		int key = ui_getkey();

		if (key == UI_KEY_ESC || key == KEY_LEFT || key == 'q') {
			break;
		}
		if (ui_list_key(key, &v.pos, list->num)) {
			continue;
		}
		if (key == 'd' && list->num > 0) {
			ui_message(UI_NORMAL, "Deleted %s", location_text(list->loc[v.pos]));
			loclist_remove(list, v.pos);
			if (v.pos > 0 && v.pos >= list->num) {
				v.pos--;
			}
			save_settings(s);
		}
		if (key == 'n') {
			char *loc = select_file(s, " New favorite", NULL);
			if (loc != NULL) {
				if (!loclist_add(list, loc)) {
					ui_message(UI_WARN, "Already in the list: %s", location_text(loc));
				}
				v.pos = loclist_find(list, loc);
				save_settings(s);
				free(loc);
			}
		}
	}
	ui_pop();
}

// ----------------------------------------------------------------------------
// file selector

typedef struct {
	char *name;
	bool isdir;
} entry_t;

typedef struct {
	char *dir;
	entry_t *entries;
	int num;
	int pos;
	int top;
	bool hidden;		// show hidden files
	char *limit;		// run directory, or NULL
} fileview_t;

static void clear_entries(fileview_t *v) {
	for (int i = 0; i < v->num; i++) {
		free(v->entries[i].name);
	}
	free(v->entries);
	v->entries = NULL;
	v->num = 0;
}

static void add_entry(fileview_t *v, const char *name, bool isdir) {
	v->entries = realloc(v->entries, (v->num + 1) * sizeof(entry_t));
	if (v->entries == NULL) {
		abort();
	}
	v->entries[v->num].name = xstrdup(name);
	v->entries[v->num].isdir = isdir;
	v->num++;
}

// "." and ".." first, then the directories, then the files
static int compare_entries(const void *a, const void *b) {
	const entry_t *e1 = a;
	const entry_t *e2 = b;
	if (e1->isdir != e2->isdir) {
		return e1->isdir ? -1 : 1;
	}
	int rv = strcasecmp(e1->name, e2->name);
	return rv ? rv : strcmp(e1->name, e2->name);
}

// same check as in di_wrap2() in the server
static bool is_image(const char *name) {
	size_t l = strlen(name);
	return l >= 4 && name[l - 4] == '.' && (name[l - 3] == 'd' || name[l - 3] == 'D')
		&& isdigit((unsigned char)name[l - 2]) && isdigit((unsigned char)name[l - 1]);
}

/*
 * Read a directory and make it the current one. The cursor is set to the entry "select", or to
 * the first one if NULL
 * returns false (and changes nothing) if it can not be read
 */
static bool read_dir(fileview_t *v, const char *path, const char *select) {

	DIR *d = opendir(path);
	if (d == NULL) {
		ui_message(UI_ERROR, "%s: %s", path, strerror(errno));
		return false;
	}

	// path and select may belong to the entries that are freed now
	char *newdir = xstrdup(path);
	char *sel = select ? xstrdup(select) : NULL;

	clear_entries(v);
	free(v->dir);
	v->dir = newdir;
	v->pos = 0;
	v->top = 0;

	add_entry(v, ".", true);
	if (strcmp(newdir, "/") && !(v->limit && !strcmp(newdir, v->limit))) {
		add_entry(v, "..", true);
	}
	int fixed = v->num;

	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) {
			continue;
		}
		if ((de->d_name[0] == '.' && !v->hidden && !(sel && !strcmp(sel, de->d_name)))
				|| strchr(de->d_name, '\n') || strchr(de->d_name, '\r')) {
			// line ends can not be stored in the settings
			continue;
		}
		struct stat st;
		char *full = join(newdir, de->d_name);
		if (stat(full, &st) == 0) {
			if (S_ISDIR(st.st_mode)) {
				add_entry(v, de->d_name, true);
			} else
			if (S_ISREG(st.st_mode) && is_image(de->d_name)) {
				add_entry(v, de->d_name, false);
			}
		}
		free(full);
	}
	closedir(d);

	qsort(v->entries + fixed, v->num - fixed, sizeof(entry_t), compare_entries);

	for (int i = 0; sel && i < v->num; i++) {
		if (!strcmp(v->entries[i].name, sel)) {
			v->pos = i;
		}
	}
	free(sel);
	return true;
}

static void draw_files(void *data, int y, int height) {

	fileview_t *v = data;

	ui_text(y, 0, COLS, v->dir, UI_OK, false, true);
	y += 2;
	height -= 2;

	ui_list_scroll(v->pos, &v->top, v->num, height);

	for (int i = 0; i < height && v->top + i < v->num; i++) {
		entry_t *e = &v->entries[v->top + i];
		char *text;
		if (!strcmp(e->name, ".")) {
			text = xstrdup("[ use this directory ]");
		} else {
			text = xasprintf("%s%s", e->name, e->isdir ? "/" : "");
		}
		ui_text(y + i, 2, COLS - 2, text, UI_NORMAL, v->top + i == v->pos, false);
		free(text);
	}
	if (v->top + height < v->num && height > 0) {
		ui_text(y + height - 1, 0, 1, "+", UI_WARN, false, false);
	}
}

static void go_up(fileview_t *v) {

	if (v->num > 1 && !strcmp(v->entries[1].name, "..")) {
		char *up = parent_of(v->dir);
		// put the cursor on the directory we are coming from
		char *name = xstrdup(strrchr(v->dir, '/') + 1);
		read_dir(v, up, name);
		free(name);
		free(up);
	}
}

static char *enter_location(fileview_t *v) {

	static const char *providers[] = { "ftp:", "http:", "tcp:", NULL };

	char *in = ui_edit("Path, or ftp:host/path, http:host/path, tcp:host", "");
	char *loc = NULL;

	if (in == NULL) {
		return NULL;
	}
	if (in[0] == 0) {
		free(in);
		return NULL;
	}
	for (int i = 0; providers[i]; i++) {
		size_t len = strlen(providers[i]);
		if (!strncasecmp(in, providers[i], len) && in[len]) {
			loc = xstrdup(in);
		}
	}
	if (loc == NULL) {
		char *path = full_path(strncmp(in, "fs:", 3) ? in : in + 3, v->dir);
		if (access(path, F_OK) < 0) {
			ui_message(UI_ERROR, "%s: %s", path, strerror(errno));
		} else {
			loc = xasprintf("fs:%s", path);
		}
		free(path);
	}
	free(in);
	return loc;
}

static bool open_start(fileview_t *v, const char *path) {

	if (path[0] != '/') {
		return false;
	}
	if (v->limit) {
		size_t l = strlen(v->limit);
		if (l > 1 && (strncmp(path, v->limit, l) || (path[l] && path[l] != '/'))) {
			return false;
		}
	}
	return is_dir(path) && read_dir(v, path, NULL);
}

char *select_file(settings_t *s, const char *title, const char *start) {

	fileview_t v;
	screen_t scr = { title, "Return open  Space select  r recent  f favorites  "
				"e path  . hidden  Esc back",
				draw_files, &v, NULL };
	char *result = NULL;
	bool ok = false;

	memset(&v, 0, sizeof(v));
	if (s->rundir[0]) {
		v.limit = realpath(s->rundir, NULL);
	}

	if (start != NULL && !strncmp(start, "fs:/", 4)) {
		// show what is currently assigned
		const char *path = start + 3;
		char *up = parent_of(path);
		if (access(path, F_OK) == 0 && open_start(&v, up)) {
			ok = read_dir(&v, up, strrchr(path, '/') + 1);
		}
		free(up);
	}
	if (!ok) {
		char *cwd = getcwd(NULL, 0);
		const char *home = getenv("HOME");
		ok = open_start(&v, s->lastdir)
			|| (cwd && open_start(&v, cwd))
			|| (home && open_start(&v, home))
			|| read_dir(&v, v.limit ? v.limit : "/", NULL);
		free(cwd);
	}
	if (!ok) {
		// there already is a message
		free(v.limit);
		return NULL;
	}

	ui_push(&scr);
	while (result == NULL) {

		int key = ui_getkey();
		entry_t *e = &v.entries[v.pos];

		if (key == UI_KEY_ESC || key == 'q') {
			break;
		}
		if (ui_list_key(key, &v.pos, v.num)) {
			continue;
		}

		bool select = false;

		switch (key) {
		case ' ':
			select = true;
			break;
		case UI_KEY_RETURN:
		case KEY_RIGHT:
			if (!strcmp(e->name, "..")) {
				go_up(&v);
			} else
			if (e->isdir && strcmp(e->name, ".")) {
				char *path = join(v.dir, e->name);
				read_dir(&v, path, NULL);
				free(path);
			} else {
				// only move with the cursor keys, but do not select anything
				select = (key == UI_KEY_RETURN);
			}
			break;
		case KEY_LEFT:
		case KEY_BACKSPACE:
		case 8:
		case 127:
			go_up(&v);
			break;
		case '.':
			v.hidden = !v.hidden;
			{
				char *dir = xstrdup(v.dir);
				read_dir(&v, dir, e->name);
				free(dir);
			}
			break;
		case 'r':
			result = select_from_list(" Recent locations", &s->recent);
			break;
		case 'f':
			result = select_from_list(" Favorites", &s->favorites);
			break;
		case 'e':
			result = enter_location(&v);
			break;
		default:
			break;
		}

		if (select) {
			char *path;
			if (!strcmp(e->name, ".")) {
				path = xstrdup(v.dir);
			} else
			if (!strcmp(e->name, "..")) {
				path = parent_of(v.dir);
			} else {
				path = join(v.dir, e->name);
			}
			result = xasprintf("fs:%s", path);

			// start there the next time, so what is next to the selected one can be seen
			char *up = parent_of(path);
			set_str(&s->lastdir, v.limit && !strcmp(path, v.limit) ? path : up);
			free(up);
			free(path);
		}
	}
	ui_pop();

	clear_entries(&v);
	free(v.dir);
	free(v.limit);
	return result;
}
