/****************************************************************************

    Unit tests for the resolver
    Copyright (C) 2026 Andre Fachat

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

/*
 * Tests the path resolving with a fake provider, that has its directory tree in memory.
 * It counts all opened and closed directories and directory entries, to make sure
 * that each of them is closed exactly once - especially when there is an error.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>

#include "myunit.h"

#include "log.h"
#include "mem.h"
#include "errors.h"
#include "wireformat.h"
#include "provider.h"
#include "handler.h"
#include "drives.h"
#include "resolver.h"

// -----------------------------------------------------------------------
// fake file system

typedef struct {
	const char *path;	// parent path plus "/" plus name; root is empty
	int isdir;
} node_t;

static const node_t nodes[] = {
	{ "/file1", 0 },
	{ "/sub", 1 },
	{ "/sub/file2", 0 },
	{ "/sub/deep", 1 },
	{ "/sub/deep/file3", 0 },
	{ "/other", 1 },
	{ NULL, 0 }
};

typedef struct {
	file_t file;
	char path[100];
	int pos;		// for directory scan
	bool closed;
} fake_file_t;

typedef struct {
	direntry_t de;
	const node_t *node;
	bool closed;
} fake_de_t;

// We keep all objects until the end of a test case, so we can detect double closes.
#define	MAX_OBJS	100
static fake_file_t *files[MAX_OBJS];
static int num_files;
static fake_de_t *entries[MAX_OBJS];
static int num_entries;

static int num_double_close;
static bool root_fails;

static handler_t fake_handler;
static provider_t fake_provider;
static endpoint_t fake_ep;
static drive_t fake_drive;

static file_t *fake_open(const char *path) {
	fake_file_t *f = calloc(1, sizeof(fake_file_t));
	f->file.handler = &fake_handler;
	f->file.endpoint = &fake_ep;
	f->file.writable = 1;
	strcpy(f->path, path);
	files[num_files++] = f;
	return (file_t*) f;
}

static const node_t *fake_find(const char *path) {
	for (const node_t *n = nodes; n->path != NULL; n++) {
		if (!strcmp(n->path, path)) {
			return n;
		}
	}
	return NULL;
}

static file_t *fake_root(endpoint_t *ep) {
	(void) ep;
	return root_fails ? NULL : fake_open("");
}

static int fake_fclose(file_t *file, char *buf, int *len) {
	(void) buf;
	(void) len;
	fake_file_t *f = (fake_file_t*) file;
	if (f->closed) {
		num_double_close++;
	}
	f->closed = true;
	return CBM_ERROR_OK;
}

static int fake_declose(direntry_t *dirent) {
	fake_de_t *de = (fake_de_t*) dirent;
	// as in the file system provider, the entry belongs to the directory, 
	// thus must be closed before it
	if (de->closed || ((fake_file_t*) dirent->parent)->closed) {
		num_double_close++;
	}
	de->closed = true;
	return CBM_ERROR_OK;
}

static int fake_open2(direntry_t *dirent, openpars_t *pars, int type, file_t **outfp) {
	(void) pars;
	const node_t *n = ((fake_de_t*) dirent)->node;

	*outfp = NULL;
	if ((type == FS_OPEN_DR) != (n->isdir != 0)) {
		return CBM_ERROR_FILE_TYPE_MISMATCH;
	}
	*outfp = fake_open(n->path);
	return CBM_ERROR_OK;
}

static int fake_direntry2(file_t *dir, direntry_t **out, int isdirscan, int *readflag, 
		const char *preview, charset_t cset) {
	(void) isdirscan;
	(void) preview;
	(void) cset;
	fake_file_t *d = (fake_file_t*) dir;
	int l = strlen(d->path);

	*readflag = 0;
	*out = NULL;

	while (nodes[d->pos].path != NULL) {
		const node_t *n = &nodes[d->pos++];
		if (!strncmp(n->path, d->path, l) && n->path[l] == '/' && strchr(n->path + l + 1, '/') == NULL) {
			fake_de_t *de = calloc(1, sizeof(fake_de_t));
			de->de.handler = &fake_handler;
			de->de.parent = dir;
			de->de.mode = n->isdir ? FS_DIR_MOD_DIR : FS_DIR_MOD_FIL;
			de->de.type = FS_DIR_TYPE_PRG;
			de->de.cset = CHARSET_ASCII;
			de->de.name = (uint8_t*) n->path + l + 1;
			de->node = n;
			entries[num_entries++] = de;
			*out = (direntry_t*) de;
			return CBM_ERROR_OK;
		}
	}
	return CBM_ERROR_FILE_NOT_FOUND;
}

// Like in the file system provider, exact path parts are consumed directly.
// Leaves wildcards and what is not found to the generic scan.
static int fake_resolve2(const char **pattern, charset_t cset, file_t **inoutdir) {

	while (true) {
		bool matched = false;
		fake_file_t *d = (fake_file_t*) *inoutdir;
		const char *p = cconv_scan(*pattern, cset, '/', "*?", &matched);
		if (p == NULL) {
			return CBM_ERROR_FILE_EXISTS;
		}
		if (matched) {
			return CBM_ERROR_SYNTAX_WILDCARDS;
		}
		char path[200];
		snprintf(path, sizeof(path), "%s/%.*s", d->path, (int)(p - *pattern - 1), *pattern);
		const node_t *n = fake_find(path);
		if (n == NULL || !n->isdir) {
			return CBM_ERROR_DIR_NOT_FOUND;
		}
		file_t *newdir = fake_open(path);
		fake_fclose(*inoutdir, NULL, NULL);
		*inoutdir = newdir;
		*pattern = p;
	}
}

static int fake_create(file_t *dir, file_t **out, const char *name, charset_t cset, openpars_t *pars, int type) {
	(void) cset;
	(void) pars;
	(void) type;
	char path[200];
	snprintf(path, sizeof(path), "%s/%s", ((fake_file_t*) dir)->path, name);
	*out = fake_open(path);
	return CBM_ERROR_OK;
}

static int num_mkdir;

static int fake_mkdir(file_t *dir, const char *name, charset_t cset, openpars_t *pars) {
	(void) dir;
	(void) name;
	(void) cset;
	(void) pars;
	num_mkdir++;
	return CBM_ERROR_OK;
}

static int fake_seek(file_t *file, long pos, int flag) {
	(void) file;
	(void) pos;
	(void) flag;
	return CBM_ERROR_OK;
}

// -----------------------------------------------------------------------
// replacements for what the resolver needs from drives.c and provider.c

endpoint_t *drive_current(drive_t *drv) {
	return drv->ep;
}

// drives.c has its own unit test, so here only the absolute path
endpoint_t *drive_path_start(drive_t *drv, const char **path, bool isdir) {
	(void) isdir;
	if (**path == '/') {
		(*path)++;
	}
	return drv->ep;
}

drive_t *drive_find(int drive) {
	return (drive == 0) ? &fake_drive : NULL;
}

drive_t *drive_find_by_endpoint(endpoint_t *ep) {
	return (drive_current(&fake_drive) == ep) ? &fake_drive : NULL;
}

provider_t *provider_find(const char *name) {
	return strcmp(name, "fake") ? NULL : &fake_provider;
}

// -----------------------------------------------------------------------

static void setup() {
	num_files = 0;
	num_entries = 0;
	num_double_close = 0;
	num_mkdir = 0;
	root_fails = false;

	memset(&fake_handler, 0, sizeof(fake_handler));
	fake_handler.name = "fake";
	fake_handler.resolve2 = fake_resolve2;
	fake_handler.fclose = fake_fclose;
	fake_handler.declose = fake_declose;
	fake_handler.open2 = fake_open2;
	fake_handler.direntry2 = fake_direntry2;
	fake_handler.create = fake_create;
	fake_handler.mkdir = fake_mkdir;
	fake_handler.seek = fake_seek;
	handler_set_defaults(&fake_handler);

	fake_provider.name = "fake";
	fake_provider.root = fake_root;
	fake_ep.ptype = &fake_provider;
	fake_drive.ep = &fake_ep;
}

// check that everything has been closed exactly once
static void teardown() {
	int num_open = 0;
	for (int i = 0; i < num_files; i++) {
		num_open += files[i]->closed ? 0 : 1;
		free(files[i]);
	}
	for (int i = 0; i < num_entries; i++) {
		num_open += entries[i]->closed ? 0 : 1;
		free(entries[i]);
	}
	mu_assert_info("everything is closed", num_open == 0);
	mu_assert_info("nothing is closed twice or in wrong order", num_double_close == 0);
}

// resolve the directory of a path, and check the results
static void check_dir(const char *path, int expected_rv, const char *expected_dir, const char *expected_rest) {
	setup();

	file_t *dir = NULL;
	const char *pattern = path;

	mu_info("resolve '%s'\n", path);

	mu_assert_info("root", resolve_root(&fake_ep, &dir) == CBM_ERROR_OK);
	int rv = resolve_dir(&pattern, CHARSET_ASCII, &dir);

	mu_assert_info("return value", rv == expected_rv);
	mu_assert_info("directory is always returned", dir != NULL);
	if (dir != NULL) {
		mu_assert_info("directory is still open", !((fake_file_t*) dir)->closed);
		if (expected_dir != NULL) {
			mu_assert_info_str_eq("directory", ((fake_file_t*) dir)->path, expected_dir);
		}
		// this is what each caller has to do
		dir->handler->fclose(dir, NULL, NULL);
	}
	if (expected_rest != NULL) {
		mu_assert_info_str_eq("rest of path", pattern, expected_rest);
	}
	teardown();
}

static void dir_exact() {
	check_dir("file1", CBM_ERROR_OK, "", "file1");
	check_dir("", CBM_ERROR_OK, "", "");
	check_dir("sub/file2", CBM_ERROR_OK, "/sub", "file2");
	check_dir("sub/deep/file3", CBM_ERROR_OK, "/sub/deep", "file3");
	check_dir("sub/", CBM_ERROR_OK, "/sub", "");
	// the last part is not checked here
	check_dir("sub/nofile", CBM_ERROR_OK, "/sub", "nofile");
}

static void dir_wildcard() {
	check_dir("s*/file2", CBM_ERROR_OK, "/sub", "file2");
	check_dir("s?b/d*/file3", CBM_ERROR_OK, "/sub/deep", "file3");
	check_dir("sub/d*/file3", CBM_ERROR_OK, "/sub/deep", "file3");
	check_dir("s*/deep/file3", CBM_ERROR_OK, "/sub/deep", "file3");
	check_dir("s*/f*", CBM_ERROR_OK, "/sub", "f*");
}

static void dir_missing() {
	// the directory that is still open depends on how far we got
	check_dir("nodir/x", CBM_ERROR_FILE_NOT_FOUND, "", NULL);
	check_dir("sub/nodir/x", CBM_ERROR_FILE_NOT_FOUND, "/sub", NULL);
	check_dir("sub/deep/nodir/x", CBM_ERROR_FILE_NOT_FOUND, "/sub/deep", NULL);
	check_dir("s*/nodir/x", CBM_ERROR_FILE_NOT_FOUND, "/sub", NULL);
	check_dir("x*/file2", CBM_ERROR_FILE_NOT_FOUND, "", NULL);
}

static void dir_is_file() {
	check_dir("file1/x", CBM_ERROR_FILE_TYPE_MISMATCH, "", NULL);
	check_dir("sub/file2/x", CBM_ERROR_FILE_TYPE_MISMATCH, "/sub", NULL);
	check_dir("sub/f*/x", CBM_ERROR_FILE_TYPE_MISMATCH, "/sub", NULL);
}

static void root_missing() {
	setup();
	root_fails = true;

	file_t *dir = (file_t*) &fake_ep;	// some garbage
	const char *pattern = "file1";

	mu_assert_info("root fails", resolve_root(&fake_ep, &dir) == CBM_ERROR_DRIVE_NOT_READY);
	mu_assert_info("no directory", dir == NULL);
	mu_assert_info("no endpoint", resolve_root(NULL, &dir) == CBM_ERROR_DRIVE_NOT_READY);
	mu_assert_info("resolve without directory", resolve_dir(&pattern, CHARSET_ASCII, &dir) == CBM_ERROR_DRIVE_NOT_READY);
	teardown();
}

static void check_path(int drive, endpoint_t *ep, const char *path, int expected_rv, const char *expected_dir, const char *expected_rest) {
	setup();
	root_fails = (expected_rv == CBM_ERROR_DRIVE_NOT_READY);

	drive_and_name_t name;
	drive_and_name_init(&name);
	name.drive = drive;
	name.name = (uint8_t*) path;

	file_t *dir = NULL;
	mu_assert_info("return value", resolve_path(ep, &name, CHARSET_ASCII, &dir) == expected_rv);
	mu_assert_info_str_eq("directory", dir ? ((fake_file_t*) dir)->path : NULL, expected_dir);
	if (expected_rest != NULL) {
		mu_assert_info_str_eq("rest of path", (char*) name.name, expected_rest);
	}
	if (dir != NULL) {
		dir->handler->fclose(dir, NULL, NULL);
	}
	teardown();
}

static void path() {
	check_path(0, &fake_ep, "sub/file2", CBM_ERROR_OK, "/sub", "file2");
	check_path(0, &fake_ep, "/sub/file2", CBM_ERROR_OK, "/sub", "file2");
	// endpoint taken over from the previous name
	check_path(NAMEINFO_LAST_DRIVE, &fake_ep, "/file1", CBM_ERROR_OK, "", "file1");
	check_path(0, &fake_ep, "sub/nodir/x", CBM_ERROR_FILE_NOT_FOUND, "/sub", NULL);
	check_path(0, &fake_ep, "file1", CBM_ERROR_DRIVE_NOT_READY, NULL, NULL);
}

// -----------------------------------------------------------------------

static void check_endpoint(int drive, const char *drivename, endpoint_t *defep, int expected_rv, endpoint_t *expected_ep) {
	drive_and_name_t name;
	drive_and_name_init(&name);
	name.drive = drive;
	name.drivename = (uint8_t*) drivename;
	name.name = (uint8_t*) "x";

	setup();
	endpoint_t *ep = defep;
	int rv = resolve_endpoint(&name, CHARSET_ASCII, 0, &ep);
	mu_assert_info("return value", rv == expected_rv);
	mu_assert_info("endpoint", ep == expected_ep);
	teardown();
}

static void endpoint() {
	check_endpoint(0, NULL, NULL, CBM_ERROR_OK, &fake_ep);
	check_endpoint(5, NULL, NULL, CBM_ERROR_DRIVE_NOT_READY, NULL);
	// digit as name
	check_endpoint(NAMEINFO_UNDEF_DRIVE, "0", NULL, CBM_ERROR_OK, &fake_ep);
	// last drive needs a default
	check_endpoint(NAMEINFO_LAST_DRIVE, NULL, &fake_ep, CBM_ERROR_OK, &fake_ep);
	check_endpoint(NAMEINFO_LAST_DRIVE, NULL, NULL, CBM_ERROR_DRIVE_NOT_READY, NULL);
	// unknown provider
	check_endpoint(NAMEINFO_UNDEF_DRIVE, "foo", &fake_ep, CBM_ERROR_OK, &fake_ep);
	check_endpoint(NAMEINFO_UNDEF_DRIVE, "foo", NULL, CBM_ERROR_DRIVE_NOT_READY, NULL);
	check_endpoint(NAMEINFO_UNDEF_DRIVE, NULL, NULL, CBM_ERROR_DRIVE_NOT_READY, NULL);
	// known provider, but without temporary endpoints
	check_endpoint(NAMEINFO_UNDEF_DRIVE, "fake", NULL, CBM_ERROR_DRIVE_NOT_READY, NULL);
}

// -----------------------------------------------------------------------

static void check_open(const char *fname, int type, int filetype, int recordlen, int expected_rv, const char *expected_path) {
	setup();

	mu_info("open '%s' type %d\n", fname, type);

	drive_and_name_t name;
	drive_and_name_init(&name);
	name.name = (uint8_t*) fname;

	openpars_t pars;
	openpars_init_options(&pars);
	pars.filetype = filetype;
	pars.recordlen = recordlen;

	file_t *dir = NULL;
	file_t *file = NULL;
	resolve_root(&fake_ep, &dir);

	int rv = resolve_open(dir, &name, CHARSET_ASCII, &pars, type, (type == FS_MKDIR) ? NULL : &file);

	mu_assert_info("return value", rv == expected_rv);
	mu_assert_info_str_eq("file", file ? ((fake_file_t*) file)->path : NULL, expected_path);

	if (file != NULL) {
		file->handler->fclose(file, NULL, NULL);
	}
	dir->handler->fclose(dir, NULL, NULL);
	teardown();
}

static void open_file() {
	int any = FS_DIR_TYPE_UNKNOWN;

	check_open("file1", FS_OPEN_RD, any, 0, CBM_ERROR_OK, "/file1");
	check_open("f*", FS_OPEN_RD, any, 0, CBM_ERROR_OK, "/file1");
	check_open("nofile", FS_OPEN_RD, any, 0, CBM_ERROR_FILE_NOT_FOUND, NULL);
	check_open("sub", FS_OPEN_RD, any, 0, CBM_ERROR_FILE_TYPE_MISMATCH, NULL);
	check_open("sub", FS_OPEN_DR, any, 0, CBM_ERROR_OK, "/sub");
	check_open("file1", FS_OPEN_RD, FS_DIR_TYPE_SEQ, 0, CBM_ERROR_FILE_TYPE_MISMATCH, NULL);

	check_open("file1", FS_OPEN_WR, any, 0, CBM_ERROR_FILE_EXISTS, NULL);
	check_open("new", FS_OPEN_WR, any, 0, CBM_ERROR_OK, "/new");
	check_open("", FS_OPEN_WR, any, 0, CBM_ERROR_FILE_EXISTS, NULL);
	check_open("file1", FS_OPEN_AP, any, 0, CBM_ERROR_OK, "/file1");
	// file is opened, but record length does not match, so must be closed again
	check_open("file1", FS_OPEN_RD, any, 20, CBM_ERROR_RECORD_NOT_PRESENT, NULL);
}

static void open_mkdir() {
	int any = FS_DIR_TYPE_UNKNOWN;

	check_open("new", FS_MKDIR, any, 0, CBM_ERROR_OK, NULL);
	mu_assert_info("mkdir called", num_mkdir == 1);
	// record length makes no sense here, but must not crash
	check_open("new", FS_MKDIR, FS_DIR_TYPE_REL, 20, CBM_ERROR_OK, NULL);
	check_open("sub", FS_MKDIR, any, 0, CBM_ERROR_FILE_EXISTS, NULL);
	mu_assert_info("mkdir not called", num_mkdir == 0);
}

// -----------------------------------------------------------------------

int main(int argc, const char *argv[]) {

	mu_init(argc, argv);

	mem_init();
	handler_init();

	mu_add("dir_exact", dir_exact);
	mu_add("dir_wildcard", dir_wildcard);
	mu_add("dir_missing", dir_missing);
	mu_add("dir_is_file", dir_is_file);
	mu_add("root_missing", root_missing);
	mu_add("path", path);
	mu_add("endpoint", endpoint);
	mu_add("open_file", open_file);
	mu_add("open_mkdir", open_mkdir);

	int number_failed = mu_run();

	return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
