/****************************************************************************

    xd2031 filesystem server - curses shell
    Test of the settings file and the server control of xdshell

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
 * This starts the real server from ../../pcserver, but without a device
 */

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "myunit.h"

#include "server.h"
#include "settings.h"

static char dir[] = "/tmp/xdshelltest.XXXXXX";
static char *file;
static char *server;

// ----------------------------------------------------------------------------
// settings

static void test_lists() {

	loclist_t l = { NULL, 0 };

	mu_assert_err("add", loclist_add(&l, "a"));
	mu_assert_err("add duplicate", !loclist_add(&l, "a"));

	loclist_use(&l, "b", 3);
	loclist_use(&l, "c", 3);
	loclist_use(&l, "d", 3);
	mu_assert_err("length is limited", l.num == 3);
	mu_assert_err_str_eq("last one is first", l.loc[0], "d");
	mu_assert_err("oldest one is gone", loclist_find(&l, "a") < 0);

	loclist_use(&l, "b", 3);
	mu_assert_err("no duplicates", l.num == 3);
	mu_assert_err_str_eq("moved to the front", l.loc[0], "b");
	mu_assert_err_str_eq("others keep their order", l.loc[1], "d");

	loclist_remove(&l, 0);
	mu_assert_err("removed", l.num == 2 && loclist_find(&l, "b") < 0);
	loclist_remove(&l, 1);
	loclist_remove(&l, 0);
	free(l.loc);
}

static void test_save_load() {

	settings_t s;

	mu_assert_err("file does not exist", settings_load(&s, file) == 0);
	mu_assert_err_str_eq("default device", s.device, "auto");
	mu_assert_err("default: check certificates", s.verify_cert);

	set_str(&s.device, "/dev/ttyUSB0");
	set_str(&s.xcmds, "iec:U=9 ieee:U=8");
	set_str(&s.iec_unit, "9");
	s.verbose = true;
	s.verify_cert = false;
	set_str(&s.drives[0], "fs:/a = b, c#");
	set_str(&s.drives[9], "ftp:host/path");
	loclist_add(&s.favorites, "fs:/fav 1");
	loclist_add(&s.favorites, "fs:/fav 2");
	loclist_use(&s.recent, "fs:/old", MAX_RECENT);
	loclist_use(&s.recent, "fs:/new", MAX_RECENT);
	loclist_add(&s.unknown, "future=option");
	mu_assert_err("save", settings_save(&s) == 0);
	settings_free(&s);

	mu_assert_err("load", settings_load(&s, file) == 0);
	mu_assert_err_str_eq("device", s.device, "/dev/ttyUSB0");
	mu_assert_err_str_eq("xcmds", s.xcmds, "iec:U=9 ieee:U=8");
	mu_assert_err_str_eq("IEC unit", s.iec_unit, "9");
	mu_assert_err_str_eq("IEEE488 unit", s.ieee_unit, "");
	mu_assert_err("verbose", s.verbose);
	mu_assert_err("certificates", !s.verify_cert);
	mu_assert_err_str_eq("drive 0", s.drives[0] ? s.drives[0] : "", "fs:/a = b, c#");
	mu_assert_err("drive 1", s.drives[1] == NULL);
	mu_assert_err_str_eq("drive 9", s.drives[9] ? s.drives[9] : "", "ftp:host/path");
	mu_assert_err("favorites", s.favorites.num == 2 && !strcmp(s.favorites.loc[1], "fs:/fav 2"));
	mu_assert_err("recent", s.recent.num == 2 && !strcmp(s.recent.loc[0], "fs:/new"));
	mu_assert_err("unknown line", s.unknown.num == 1 && !strcmp(s.unknown.loc[0], "future=option"));
	settings_free(&s);
	unlink(file);

	mu_assert_err("a directory is an error", settings_load(&s, dir) < 0);
	settings_free(&s);
}

// ----------------------------------------------------------------------------
// server

// wait up to 10s
static bool wait_event(int event) {
	for (int i = 0; i < 1000; i++) {
		if (server_tick() & event) {
			return true;
		}
		usleep(10000);
	}
	return false;
}

static void run_server(bool limited) {

	settings_t s;

	settings_load(&s, file);
	set_str(&s.device, "none");
	set_str(&s.server, server);
	free(s.tools);
	s.tools = xasprintf("%s/tools", dir);
	if (limited) {
		free(s.rundir);
		s.rundir = xasprintf("%s/root", dir);
	}
	char *good = xasprintf("fs:%s/root/a, b=c:d", dir);
	char *bad = xasprintf("fs:%s/root/missing", dir);
	char *outside = xasprintf("fs:%s/outside", dir);
	char *root = xasprintf("fs:%s/root", dir);

	bool ok = server_start(&s);
	mu_assert_err("start", ok);
	if (ok) {
		mu_assert_err("only once", !server_start(&s));
		mu_assert_err("not yet ready", !server_assign(1, good));
		mu_assert_err("ready", wait_event(SRV_EV_READY));
		mu_assert_err("running", server_state() == SRV_RUNNING);

		// all without a pause between them
		char *locs[NUM_DRIVES];
		mu_assert_err("no list before", server_get_drives(locs) && locs[0] && !locs[1]);
		free(locs[0]);
		for (int i = 0; i < 10; i++) {
			mu_assert_err("assign", server_assign(i, good));
		}
		mu_assert_err("assign the root", server_assign(1, root));
		mu_assert_err("missing directory", !server_assign(1, bad));
		mu_assert_err("outside", server_assign(1, outside) == !limited);
		mu_assert_err("un-assign", server_assign(1, NULL));

		mu_assert_err("list", server_get_drives(locs));
		for (int i = 0; i < NUM_DRIVES; i++) {
			mu_assert_err("location", (i == 1) ? locs[i] == NULL : locs[i] && same_location(locs[i], good));
			free(locs[i]);
		}

		server_stop();
		mu_assert_err("exit", wait_event(SRV_EV_EXIT));
		mu_assert_err_str_eq("exit code", server_log_line(server_log_num() - 1), 
						"--- Server ended with code 0");
	}
	mu_assert_err("stopped", server_state() == SRV_STOPPED);

	free(root);
	free(outside);
	free(bad);
	free(good);
	settings_free(&s);
}

static void test_locations() {

	char *a = xasprintf("fs:%s/root/x.zip/sub", dir);
	char *b = xasprintf("fs:%s/outside/..//root/x.zip/sub", dir);
	char *c = xasprintf("fs:%s/root/x.zip", dir);

	mu_assert_err("same", same_location(a, a));
	mu_assert_err("different path", same_location(a, b));
	mu_assert_err("not same", !same_location(a, c));
	mu_assert_err("root", same_location("fs:/", "fs:/"));
	mu_assert_err("not the root", !same_location("fs:/", a));
	mu_assert_err("ftp", same_location("ftp:a/b", "ftp:a/b"));
	mu_assert_err("exists", check_location("fs:/") == NULL);
	mu_assert_err("missing", check_location("fs:/does/not/exist") != NULL);
	mu_assert_err("path in a file", check_location("fs:/etc/passwd/sub") == NULL);
	mu_assert_err("not local", check_location("ftp:does/not/exist") == NULL);
	mu_assert_err("remote", is_remote("ftps:a") && is_remote("SFTP://a/b") && is_remote("https:a"));
	mu_assert_err("not remote", !is_remote("fs:/ftp:") && !is_remote("tcp:a") && !is_remote("ftpx:a"));
	mu_assert_err("other provider", !same_location("ftp:a/b", "http:a/b"));
	mu_assert_err("other type", !same_location("ftp:a/b", a));
	free(a);
	free(b);
	free(c);
}

static void test_server() {
	run_server(false);
}

static void test_server_limited() {
	run_server(true);
}

static void test_server_missing() {

	settings_t s;

	settings_load(&s, file);
	set_str(&s.server, "/does/not/exist");
	free(s.tools);
	s.tools = xasprintf("%s/tools", dir);
	mu_assert_err("start", server_start(&s));
	mu_assert_err("exit", wait_event(SRV_EV_EXIT));
	mu_assert_err("has an error message", strstr(server_error(), "/does/not/exist") != NULL);
	settings_free(&s);
}

static const char *parse(devinfo_t *info, const char *line) {
	static char buf[50];
	devinfo_parse(info, line);
	snprintf(buf, sizeof(buf), "%d %d %s", info->iec_unit, info->ieee_unit, 
			!info->charset_known ? "?" : (info->petscii ? "PETSCII" : "ASCII"));
	return buf;
}

static void test_devinfo() {

	devinfo_t i;
	memset(&i, 0, sizeof(i));

	mu_assert_err_str_eq("other line", parse(&i, "INF:SETTING UNIT# TO 9 ON iec"), "0 0 ?");
	mu_assert_err_str_eq("start", parse(&i, ">>>: Starting..."), "0 0 ?");
	mu_assert_err_str_eq("EEPROM", parse(&i, ">>>: NV iec: XU=11, XD=0, X*=+"), "11 0 ?");
	mu_assert_err_str_eq("outdated", parse(&i, ">>>: (outdated) NV ieee: XU=12, XD=0"), "11 12 ?");
	mu_assert_err_str_eq("charset", parse(&i, "INF:CHARSET: PETSCII"), "11 12 PETSCII");
	mu_assert_err_str_eq("X-command", parse(&i, ">>>: SETTING UNIT# TO 9 ON iec"), "9 12 PETSCII");
	mu_assert_err_str_eq("X-command", parse(&i, ">>>: SETTING UNIT# TO 30 ON ieee"), "9 30 PETSCII");
	mu_assert_err_str_eq("error", parse(&i, ">>>: ERROR SETTING UNIT# TO 31 ON iec"), "9 30 PETSCII");
	mu_assert_err_str_eq("error", parse(&i, ">>>: ERROR SETTING UNIT# TO 10 ON iec"), "9 30 PETSCII");
	mu_assert_err_str_eq("charset", parse(&i, "INF:CHARSET: ASCII"), "9 30 ASCII");
	mu_assert_err_str_eq("unknown charset", parse(&i, "INF:CHARSET: FOO"), "9 30 ASCII");

	// split into two packets
	mu_assert_err_str_eq("part 1", parse(&i, ">>>: NV iec: XU=1"), "9 30 ASCII");
	mu_assert_err_str_eq("part 2", parse(&i, ">>>: 0, XD=0"), "10 30 ASCII");
	mu_assert_err_str_eq("part 1", parse(&i, ">>>: SETTING UNIT# TO 1"), "10 30 ASCII");
	mu_assert_err_str_eq("part 2", parse(&i, ">>>: 5 ON iee"), "10 30 ASCII");

	// device has been reset
	mu_assert_err_str_eq("reset", parse(&i, ">>>: Starting..."), "0 0 ASCII");
	mu_assert_err_str_eq("not in EEPROM", parse(&i, ">>>: ERR: NV conf 'ieee' not found"), "0 8 ASCII");
	mu_assert_err_str_eq("not a bus", parse(&i, ">>>: NV *: *=42"), "0 8 ASCII");
}

// ----------------------------------------------------------------------------

int main(int argc, const char *argv[]) {

	if (mkdtemp(dir) == NULL) {
		perror(dir);
		return 1;
	}
	file = xasprintf("%s/settings", dir);
	server = realpath("../../pcserver/xdserver", NULL);
	if (server == NULL) {
		fprintf(stderr, "Please build the server in ../../pcserver first\n");
		return 1;
	}

	char *root = xasprintf("%s/root", dir);
	char *sub = xasprintf("%s/root/a, b=c:d", dir);
	char *outside = xasprintf("%s/outside", dir);
	char *tools = xasprintf("%s/tools", dir);
	mkdir(root, 0777);
	mkdir(sub, 0777);
	mkdir(outside, 0777);

	mu_init(argc, argv);
	mu_add("lists", test_lists);
	mu_add("save_load", test_save_load);
	mu_add("locations", test_locations);
	mu_add("devinfo", test_devinfo);
	mu_add("server", test_server);
	mu_add("server_limited", test_server_limited);
	mu_add("server_missing", test_server_missing);
	int rv = mu_run();

	unlink(tools);
	unlink(file);
	rmdir(outside);
	rmdir(sub);
	rmdir(root);
	rmdir(dir);
	free(tools);
	free(outside);
	free(sub);
	free(root);
	free(server);
	free(file);
	return rv;
}
