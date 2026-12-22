/****************************************************************************

    Unit tests for the drives and their directory stack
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

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>

#include "myunit.h"

#include "log.h"
#include "mem.h"
#include "provider.h"
#include "drives.h"

// fake provider that just counts how often an endpoint is released

static endpoint_t eps[4];

static void fake_freeep(endpoint_t *ep) {
	ep->is_assigned--;
}

static provider_t fake_provider;

// drive 0 has eps[0] assigned, current directory is eps[depth]
static drive_t *setup(int depth, bool flat) {
	memset(eps, 0, sizeof(eps));
	fake_provider.name = "fake";
	fake_provider.freeep = fake_freeep;
	fake_provider.flat = flat;

	endpoint_t *stack[3];
	for (int i = 0; i < 4; i++) {
		eps[i].ptype = &fake_provider;
	}
	for (int i = 0; i < depth; i++) {
		stack[i] = &eps[i + 1];
		stack[i]->is_assigned++;
	}

	drives_init();
	drive_assign(0, &eps[0]);

	drive_t *drv = drive_find(0);
	drive_set_cdstack(drv, stack, depth);
	return drv;
}

static void teardown() {
	drive_unassign(0);
	mu_assert_info("no drive", drive_find(0) == NULL);
	for (int i = 0; i < 4; i++) {
		mu_assert_info("each endpoint is released exactly once", eps[i].is_assigned == 0);
	}
	drives_free();
}

static void check_start(int depth, bool flat, const char *path, bool isdir, int expected, const char *expected_rest) {
	drive_t *drv = setup(depth, flat);

	mu_info("path '%s', isdir=%d\n", path, isdir);

	const char *p = path;
	endpoint_t *ep = drive_path_start(drv, &p, isdir);

	mu_assert_info("endpoint", ep == &eps[expected]);
	mu_assert_info_str_eq("rest of path", p, expected_rest);
	mu_assert_info("current directory does not change", drive_current(drv) == &eps[depth]);
	teardown();
}

static void path_relative() {
	check_start(0, false, "file", false, 0, "file");
	check_start(2, false, "file", false, 2, "file");
	check_start(2, false, "dir/file", false, 2, "dir/file");
	check_start(2, false, "", false, 2, "");
	check_start(2, false, "./file", false, 2, "file");
	// these are just file names
	check_start(2, false, ".file", false, 2, ".file");
	check_start(2, false, "..file", false, 2, "..file");
	check_start(2, false, "...", true, 2, "...");
}

static void path_absolute() {
	check_start(0, false, "/file", false, 0, "file");
	check_start(2, false, "/file", false, 0, "file");
	check_start(2, false, "/", false, 0, "");
	check_start(2, false, "//dir/file", false, 0, "dir/file");
}

static void path_parent() {
	check_start(2, false, "../file", false, 1, "file");
	check_start(2, false, "../../file", false, 0, "file");
	check_start(2, false, "..//../file", false, 0, "file");
	check_start(2, false, "./.././file", false, 1, "file");
	check_start(3, false, "../../dir/../file", false, 1, "dir/../file");
	// above the assigned directory it is up to the provider
	check_start(1, false, "../../file", false, 0, "../file");
	check_start(0, false, "../file", false, 0, "../file");
	check_start(2, false, "/../file", false, 0, "../file");
}

static void path_isdir() {
	// as file name (pattern) ".." is left as it is
	check_start(2, false, "..", false, 2, "..");
	check_start(2, false, "../..", false, 1, "..");
	check_start(2, false, "..", true, 1, "");
	check_start(2, false, "../..", true, 0, "");
	check_start(2, false, ".", true, 2, "");
	check_start(0, false, "..", true, 0, "..");
}

static void path_flat() {
	// in an assigned disk image all characters are allowed
	check_start(0, true, "/file", false, 0, "/file");
	check_start(0, true, "../file", false, 0, "../file");
}

static void cdstack() {
	drive_t *drv = setup(3, false);

	mu_assert_info("current", drive_current(drv) == &eps[3]);
	mu_assert_info("found", drive_find_by_endpoint(&eps[3]) == drv);
	mu_assert_info("only the current one is found", drive_find_by_endpoint(&eps[1]) == NULL);

	// one level up; as documented is_assigned is incremented by the caller
	endpoint_t *stack[] = { &eps[1], &eps[2] };
	eps[1].is_assigned++;
	eps[2].is_assigned++;
	drive_set_cdstack(drv, stack, 2);

	mu_assert_info("current", drive_current(drv) == &eps[2]);
	mu_assert_info("released", eps[3].is_assigned == 0);
	mu_assert_info("kept", eps[1].is_assigned == 1 && eps[2].is_assigned == 1);

	drive_set_cdstack(drv, NULL, 0);
	mu_assert_info("back at the assigned one", drive_current(drv) == &eps[0]);
	teardown();
}

int main(int argc, const char *argv[]) {

	mu_init(argc, argv);

	mem_init();

	mu_add("path_relative", path_relative);
	mu_add("path_absolute", path_absolute);
	mu_add("path_parent", path_parent);
	mu_add("path_isdir", path_isdir);
	mu_add("path_flat", path_flat);
	mu_add("cdstack", cdstack);

	int number_failed = mu_run();

	return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
