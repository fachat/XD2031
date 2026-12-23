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

	static char *url = NULL;

	if (!strncmp(loc, "fs:", 3)) {
		return loc + 3;
	}
	const char *path = strchr(loc, ':');
	if (path == NULL) {
		return loc;
	}
	// in the usual form of an URL
	free(url);
	url = xasprintf("%.*s://%s", (int)(path - loc), loc, path + 1);
	return url;
}

char *clean_location(char *loc) {

	char *path = strchr(loc, ':');

	if (path != NULL && strncmp(loc, "fs:", 3)) {
		path++;
		size_t skip = strspn(path, "/");
		memmove(path, path + skip, strlen(path + skip) + 1);
		for (size_t l = strlen(path); l > 0 && path[l - 1] == '/'; l--) {
			path[l - 1] = 0;
		}
	}
	return loc;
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

// The file selector is used to add a favorite. Then the favorites can not be edited from there, as 
// this would change the list that is already shown
static bool adding_favorite = false;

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

/*
 * Show a list to select from it and/or to edit it. Only the favorites can be edited.
 * Returns the selected location or NULL.
 */
static char *show_list(settings_t *s, screen_t *scr, loclist_t *list, bool select, bool edit) {

	listview_t v = { list, 0, 0, true };
	char *result = NULL;

	scr->data = &v;
	ui_push(scr);
	while (result == NULL) {
		int key = ui_getkey();

		if (key == UI_KEY_ESC || key == KEY_LEFT || key == 'q') {
			break;
		}
		if (ui_list_key(key, &v.pos, list->num)) {
			continue;
		}
		if (select && key == UI_KEY_RETURN && list->num > 0) {
			result = xstrdup(list->loc[v.pos]);
		}
		if (select && key >= '0' && key <= '9' && key - '0' < list->num) {
			result = xstrdup(list->loc[key - '0']);
		}
		if (edit && key == 'd' && list->num > 0) {
			ui_message(UI_NORMAL, "Deleted %s", location_text(list->loc[v.pos]));
			loclist_remove(list, v.pos);
			if (v.pos > 0 && v.pos >= list->num) {
				v.pos--;
			}
			save_settings(s);
		}
		if (edit && key == 'n') {
			adding_favorite = true;
			char *loc = select_file(s, " New favorite", NULL);
			adding_favorite = false;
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
	return result;
}

static char *select_recent(settings_t *s) {
	screen_t scr = { " Recent locations", "Up/Down,Return select  0-9 select directly  Left,Esc back",
			draw_list, NULL, NULL };
	return show_list(s, &scr, &s->recent, true, false);
}

static char *select_favorite(settings_t *s) {
	screen_t scr = { " Favorites", adding_favorite 
				? "Up/Down,Return select  0-9 select directly  Left,Esc back"
				: "Up/Down,Return select  0-9 select directly  d delete  n new  Left,Esc back",
			draw_list, NULL, NULL };
	return show_list(s, &scr, &s->favorites, true, !adding_favorite);
}

void edit_favorites(settings_t *s) {
	screen_t scr = { " Favorites", "Up/Down move  d delete  n new  Left,Esc back", draw_list, NULL, NULL };
	show_list(s, &scr, &s->favorites, false, true);
}

// ----------------------------------------------------------------------------
// file selector

typedef struct {
	char *name;
	bool isdir;
	bool special;		// not a file, but another value to select
} entry_t;

typedef struct {
	char *dir;
	entry_t *entries;
	int num;
	int pos;
	int top;
	bool hidden;		// show hidden files
	char *limit;		// run directory, or NULL
	bool devices;		// select a serial device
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
	v->entries[v->num].special = false;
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

// when selecting a device there are only a few of them, but many directories
static int compare_devices(const void *a, const void *b) {
	bool dir1 = ((const entry_t*) a)->isdir;
	bool dir2 = ((const entry_t*) b)->isdir;
	return (dir1 != dir2) ? dir1 - dir2 : compare_entries(a, b);
}

// devices that are shown without asking for all of them
static bool is_usual_device(const char *dir, const char *name) {

	static const char *prefixes[] = { "ttyUSB", "ttyACM", "ttyAMA", "cu.usb", "rfcomm", NULL };

	if (!strncmp(dir, "/dev/serial/", 12)) {
		return true;
	}
	for (int i = 0; prefixes[i]; i++) {
		if (!strncmp(name, prefixes[i], strlen(prefixes[i]))) {
			return true;
		}
	}
	return false;
}

// same check as in di_wrap2() and zip_wrap() in the server
static bool is_image(const char *name) {
	size_t l = strlen(name);
	if (l > 4 && !strcasecmp(name + l - 4, ".zip")) {
		return true;
	}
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

	if (!v->devices) {
		add_entry(v, ".", true);
	} else
	if (!strcmp(newdir, "/dev")) {
		add_entry(v, "auto", false);
		add_entry(v, "none", false);
		v->entries[0].special = true;
		v->entries[1].special = true;
	}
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
			if (v->devices ? (S_ISCHR(st.st_mode) && (v->hidden || is_usual_device(newdir, de->d_name)))
					: (S_ISREG(st.st_mode) && is_image(de->d_name))) {
				add_entry(v, de->d_name, false);
			}
		}
		free(full);
	}
	closedir(d);

	qsort(v->entries + fixed, v->num - fixed, sizeof(entry_t), 
			v->devices ? compare_devices : compare_entries);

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
		} else
		if (e->special) {
			text = xstrdup(!strcmp(e->name, "auto") ? "[ auto: search for the device ]" 
					: "[ none: run without a device ]");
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

	bool has_parent = false;
	for (int i = 0; i < v->num && i < 3; i++) {
		has_parent = has_parent || !strcmp(v->entries[i].name, "..");
	}
	if (has_parent) {
		char *up = parent_of(v->dir);
		// put the cursor on the directory we are coming from
		char *name = xstrdup(strrchr(v->dir, '/') + 1);
		read_dir(v, up, name);
		free(name);
		free(up);
	}
}

static char *enter_location(fileview_t *v) {

	char *in = ui_edit("Path, URL, or tcp:host", "");
	char *loc = NULL;

	if (in == NULL) {
		return NULL;
	}
	if (in[0] == 0) {
		free(in);
		return NULL;
	}
	if ((is_remote(in) || !strncasecmp(in, "tcp:", 4)) && strchr(in, ':')[1]) {
		for (char *p = in; *p != ':'; p++) {
			*p = tolower((unsigned char)*p);
		}
		loc = clean_location(xstrdup(in));
	}
	if (loc == NULL) {
		char *path = full_path(strncmp(in, "fs:", 3) ? in : in + 3, v->dir);
		// ENOTDIR: may be a path in a ZIP file or disk image
		if (access(path, F_OK) < 0 && errno != ENOTDIR) {
			ui_message(UI_ERROR, "%s: %s", path, strerror(errno));
		} else {
			loc = xasprintf("fs:%s", path);
		}
		free(path);
	}
	free(in);
	return loc;
}

static char *enter_url(void) {

	char *in = ui_edit("URL", "ftp://");
	char *loc = NULL;

	if (in == NULL) {
		return NULL;
	}
	if (!is_remote(in) || strncmp(strchr(in, ':'), "://", 3)) {
		ui_message(UI_ERROR, "Only ftp://, ftps://, sftp://, http:// and https:// are supported");
	} else {
		for (char *p = in; *p != ':'; p++) {
			*p = tolower((unsigned char)*p);
		}
		loc = clean_location(xstrdup(in));
		if (loc[strlen(loc) - 1] == ':') {
			ui_message(UI_ERROR, "There is no host name in the URL");
			free(loc);
			loc = NULL;
		}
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

/*
 * Let the user select something. s is NULL when selecting a device.
 * Frees the contents of the view, except for the limit
 */
static char *run_selector(fileview_t *v, screen_t *scr, settings_t *s) {

	char *result = NULL;

	ui_push(scr);
	while (result == NULL) {

		int key = ui_getkey();
		entry_t *e = &v->entries[v->pos];

		if (key == UI_KEY_ESC || key == 'q') {
			break;
		}
		if (ui_list_key(key, &v->pos, v->num)) {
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
				go_up(v);
			} else
			if (e->isdir && strcmp(e->name, ".")) {
				char *path = join(v->dir, e->name);
				read_dir(v, path, NULL);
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
			go_up(v);
			break;
		case '.':
			v->hidden = !v->hidden;
			{
				char *dir = xstrdup(v->dir);
				read_dir(v, dir, e->name);
				free(dir);
			}
			break;
		case 'r':
			if (s) {
				result = select_recent(s);
			}
			break;
		case 'f':
			if (s) {
				result = select_favorite(s);
			}
			break;
		case 'e':
			if (s) {
				result = enter_location(v);
			} else {
				result = ui_edit("Device", "/dev/");
			}
			break;
		case 'u':
			if (s) {
				result = enter_url();
			}
			break;
		default:
			break;
		}

		if (select && s == NULL) {
			if (e->special) {
				result = xstrdup(e->name);
			} else
			if (!e->isdir) {
				result = join(v->dir, e->name);
			}
		} else
		if (select) {
			char *path;
			if (!strcmp(e->name, ".")) {
				path = xstrdup(v->dir);
			} else
			if (!strcmp(e->name, "..")) {
				path = parent_of(v->dir);
			} else {
				path = join(v->dir, e->name);
			}
			result = xasprintf("fs:%s", path);

			// start there the next time, so what is next to the selected one can be seen
			char *up = parent_of(path);
			set_str(&s->lastdir, v->limit && !strcmp(path, v->limit) ? path : up);
			free(up);
			free(path);
		}
	}
	ui_pop();

	clear_entries(v);
	free(v->dir);
	return result;
}

char *select_file(settings_t *s, const char *title, const char *start) {

	fileview_t v;
	screen_t scr = { title, "Return open  Space select  r recent  f favorites  "
				"u URL  e path  . hidden  Esc back",
				draw_files, &v, NULL };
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

	char *result = run_selector(&v, &scr, s);
	free(v.limit);
	return result;
}

char *select_device(const char *current) {

	fileview_t v;
	screen_t scr = { " Serial device", "Return open/select  e enter path  . all devices  Esc back", 
				draw_files, &v, NULL };
	bool ok = false;

	memset(&v, 0, sizeof(v));
	v.devices = true;

	if (current[0] == '/') {
		char *up = parent_of(current);
		// may be a device that is only shown with all others
		v.hidden = access(current, F_OK) == 0 && !is_usual_device(up, strrchr(current, '/') + 1)
				&& strncmp(up, "/dev/serial/", 12);
		ok = access(current, F_OK) == 0 && read_dir(&v, up, strrchr(current, '/') + 1);
		free(up);
	}
	if (!ok) {
		ok = read_dir(&v, "/dev", current);
	}
	return ok ? run_selector(&v, &scr, NULL) : NULL;
}
