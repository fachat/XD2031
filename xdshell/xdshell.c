/****************************************************************************

    xd2031 filesystem server - curses shell
    Main program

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
 * Runs the xdserver, and allows to assign drives and to change the options while it is running.
 */

#include <curses.h>
#include <errno.h>
#include <ctype.h>
#include <libgen.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "selector.h"
#include "server.h"
#include "settings.h"
#include "ui.h"

static settings_t settings;

// what the server said about each drive; empty if it is ok
static char *drive_errors[NUM_DRIVES];
static bool drive_active[NUM_DRIVES];

static int selected = 0;		// drive that is used by the commands
static int first_drive = 0;		// first one shown, if there is not enough room

// drives where the server has something else than we have in the settings. This is what the 
// server has, or an empty string if it is not assigned there.
static char *conflicts[NUM_DRIVES];

static bool restart_needed = false;	// options have changed
static bool restart_pending = false;	// start again when the server has ended
static bool stop_requested = false;	// by the user
static char *default_server = NULL;

// ----------------------------------------------------------------------------
// server

static void start_server(void) {

	settings_t s = settings;

	if (s.server[0] == 0) {
		s.server = default_server;
	}
	stop_requested = false;
	restart_pending = false;

	if (server_start(&s)) {
		restart_needed = false;
	} else {
		ui_message(UI_ERROR, "%s", server_error());
	}
}

static void stop_server(void) {
	stop_requested = true;
	restart_pending = false;
	server_stop();
}

static void restart_server(void) {
	if (server_state() == SRV_STOPPED) {
		start_server();
	} else {
		stop_requested = true;
		server_stop();
		restart_pending = true;
	}
}

/*
 * Check if the local files and directories still exist. This does not need the server, so it is used 
 * for the drives that are not assigned there. Returns the number of drives with an error.
 */
static int check_drives(void) {

	int errors = 0;

	for (int i = 0; i < NUM_DRIVES; i++) {
		const char *err = settings.drives[i] ? check_location(settings.drives[i]) : NULL;
		set_str(&drive_errors[i], err ? err : "");
		if (err) {
			errors++;
		}
	}
	return errors;
}

/*
 * tell the server about a drive, and remember the result
 */
static bool activate_drive(int drive, const char *loc) {

	bool ok = server_assign(drive, loc);

	if (ok) {
		set_str(&drive_errors[drive], "");
	} else {
		// "No such file or directory" is better than "62,FILE NOT FOUND"
		const char *err = loc ? check_location(loc) : NULL;
		set_str(&drive_errors[drive], err ? err : server_error());
	}
	drive_active[drive] = ok && loc != NULL;
	return ok;
}

// the server always starts with the run directory as drive 0
static bool is_default_drive(const char *loc) {

	char *cwd = settings.rundir[0] ? xstrdup(settings.rundir) : getcwd(NULL, 0);
	if (cwd == NULL) {
		return false;
	}
	char *path = full_path(cwd, NULL);
	char *dir = xasprintf("fs:%s", path);
	bool rv = same_location(dir, loc);
	free(dir);
	free(path);
	free(cwd);
	return rv;
}

/*
 * Compare our drives with those of the server. If only one side has a drive, the other one 
 * takes it over. If they are different, they are put into the list of conflicts, 
 * see ask_conflicts()
 *
 * When the server has just been started all our drives are still missing there. Otherwise
 * somebody else has removed them.
 */
static void sync_drives(bool startup) {

	char *locs[NUM_DRIVES];
	bool save = false;
	int errors = 0;
	int missing = 0;
	int num_conflicts = 0;

	bool listed = server_get_drives(locs);
	if (!listed) {
		ui_message(UI_ERROR, "Can not read the drives: %s", server_error());
		if (!startup || server_no_answer()) {
			return;
		}
	}

	for (int i = 0; i < NUM_DRIVES; i++) {
		const char *mine = settings.drives[i];
		char *loc = locs[i];
		bool update = false;	// tell the server what we have

		free(conflicts[i]);
		conflicts[i] = NULL;

		if (startup && i == 0 && (!listed || (loc && is_default_drive(loc) 
					&& (!mine || !same_location(mine, loc))))) {
			// not assigned by the user
			update = true;
		} else
		if (mine && loc) {
			if (same_location(mine, loc)) {
				// may have been removed in the meantime. The server does not notice this
				const char *err = check_location(loc);
				set_str(&drive_errors[i], err ? err : "");
				if (err) {
					missing++;
				}
				drive_active[i] = true;
			} else {
				conflicts[i] = xstrdup(loc);
			}
		} else
		if (mine) {
			// when it did not work before, try again
			if (startup || !drive_active[i]) {
				update = true;
			} else {
				conflicts[i] = xstrdup("");
			}
		} else
		if (loc) {
			size_t len = strlen(loc);
			set_str(&drive_errors[i], "");
			if (len < 3 || strcmp(loc + len - 3, "...")) {
				set_str(&settings.drives[i], loc);
				drive_active[i] = true;
				save = true;
			}
		} else {
			drive_active[i] = false;
		}

		if (update) {
			if (errors && server_no_answer()) {
				// do not wait for each of the drives
				set_str(&drive_errors[i], server_error());
				errors++;
			} else
			if (!activate_drive(i, mine)) {
				errors++;
				if (startup && i == 0 && mine) {
					// Do not leave the default there. Otherwise files would be 
					// written into a directory the user does not expect
					server_assign(i, NULL);
				}
			}
		}
		if (conflicts[i]) {
			num_conflicts++;
		}
		free(loc);
	}
	if (errors) {
		ui_message(UI_ERROR, "%d drive(s) could not be assigned", errors);
	} else
	if (missing) {
		ui_message(UI_ERROR, "%d drive(s) not available anymore", missing);
	} else
	if (!startup && num_conflicts == 0) {
		ui_message(UI_OK, "The drives are up to date");
	}
	if (save) {
		save_settings(&settings);
	}
}

static void draw_conflict(void *data, int y, int height) {

	int drive = *(int*)data;

	(void) height;
	if (conflicts[drive] == NULL) {
		// the server has ended in the meantime
		return;
	}
	char *text = xasprintf("Drive %d is assigned differently in the server:", drive);
	ui_text(y + 1, 1, COLS - 1, text, UI_WARN, false, false);
	free(text);

	const char *mine = settings.drives[drive] ? location_text(settings.drives[drive]) : "-";
	ui_text(y + 3, 1, 10, "xdshell:", UI_NORMAL, false, false);
	ui_text(y + 3, 11, COLS - 11, mine, UI_NORMAL, false, true);
	ui_text(y + 4, 1, 10, "Server:", UI_NORMAL, false, false);
	ui_text(y + 4, 11, COLS - 11, conflicts[drive][0] ? location_text(conflicts[drive]) : "(not assigned)", 
				UI_NORMAL, false, true);

	ui_text(y + 6, 1, COLS - 1, "r  replace the drive in xdshell by the one of the server", UI_NORMAL, false, false);
	ui_text(y + 7, 1, COLS - 1, "i  ignore the server, and assign the drive of xdshell again", UI_NORMAL, false, false);
	ui_text(y + 8, 1, COLS - 1, "R, I  same for all drives", UI_NORMAL, false, false);
}

/*
 * ask for each of the conflicts what to do with it
 */
static void ask_conflicts(void) {

	int drive;
	int all = 0;
	int replaced = 0;
	int ignored = 0;
	int errors = 0;
	screen_t scr = { " Assigned drives", "r replace  i ignore  R replace all  I,Esc ignore all", 
				draw_conflict, &drive, NULL };

	ui_push(&scr);
	for (drive = 0; drive < NUM_DRIVES; drive++) {

		int key = all;
		while (conflicts[drive] && key != 'r' && key != 'i') {
			key = ui_getkey();
			if (ui_quit()) {
				ui_pop();
				return;
			}
			if (key == 'R') {
				key = all = 'r';
			}
			if (key == 'I' || key == UI_KEY_ESC) {
				key = all = 'i';
			}
		}
		if (conflicts[drive] == NULL) {
			continue;
		}
		size_t len = strlen(conflicts[drive]);

		if (key == 'i') {
			if (activate_drive(drive, settings.drives[drive])) {
				ignored++;
			} else {
				errors++;
			}
		} else
		if (len > 3 && !strcmp(conflicts[drive] + len - 3, "...")) {
			set_str(&drive_errors[drive], "The location in the server is too long");
			errors++;
		} else {
			set_str(&drive_errors[drive], "");
			drive_active[drive] = (len > 0);
			if (len > 0) {
				set_str(&settings.drives[drive], conflicts[drive]);
			} else {
				free(settings.drives[drive]);
				settings.drives[drive] = NULL;
			}
			replaced++;
		}
		free(conflicts[drive]);
		conflicts[drive] = NULL;
	}
	ui_pop();

	if (errors) {
		ui_message(UI_ERROR, "%d replaced, %d ignored, %d failed", replaced, ignored, errors);
	} else {
		ui_message(UI_OK, "%d replaced, %d ignored", replaced, ignored);
	}
	if (replaced) {
		save_settings(&settings);
	}
}

static bool have_conflicts(void) {
	for (int i = 0; i < NUM_DRIVES; i++) {
		if (conflicts[i]) {
			return true;
		}
	}
	return false;
}

// unit numbers and character set, as reported by the device
static void update_status(void) {

	const devinfo_t *info = server_devinfo();
	char iec[12] = "-";
	char ieee[12] = "-";

	if (info->iec_unit) {
		snprintf(iec, sizeof(iec), "%d", info->iec_unit);
	}
	if (info->ieee_unit) {
		snprintf(ieee, sizeof(ieee), "%d", info->ieee_unit);
	}
	char *text = xasprintf(" IEC unit: %s   IEEE488 unit: %s   Charset: %s", iec, ieee,
			!info->charset_known ? "-" : (info->petscii ? "PETSCII <-> ASCII" : "ASCII (not translated)"));
	ui_status(text);
	free(text);
}

// called while waiting for a key
static bool idle(void) {

	int ev = server_tick();

	if (ev & SRV_EV_READY) {
		sync_drives(true);
	}
	if (ev & SRV_EV_EXIT) {
		check_drives();
		for (int i = 0; i < NUM_DRIVES; i++) {
			drive_active[i] = false;
			free(conflicts[i]);
			conflicts[i] = NULL;
		}
		if (restart_pending) {
			start_server();
		} else
		if (!stop_requested) {
			ui_message(UI_ERROR, "The server has ended: %s", 
					server_error()[0] ? server_error() : "no error given, maybe the device is lost");
		}
	}
	if (ev) {
		update_status();
	}
	return ev != 0;
}

// ----------------------------------------------------------------------------
// drives

static void assign_location(int drive, const char *loc) {

	if (server_state() == SRV_RUNNING) {
		ui_message(UI_NORMAL, "Assigning drive %d...", drive);
		ui_draw();
		if (!server_assign(drive, loc)) {
			// the server keeps the old one in this case, so do we
			ui_message(UI_ERROR, "Drive %d not changed: %s", drive, server_error());
			return;
		}
		set_str(&drive_errors[drive], "");
		drive_active[drive] = true;
		ui_message(UI_OK, "Drive %d is now %s", drive, location_text(loc));
	} else {
		const char *err = check_location(loc);
		set_str(&drive_errors[drive], err ? err : "");
		ui_message(UI_NORMAL, "Drive %d will be assigned when the server runs", drive);
	}
	set_str(&settings.drives[drive], loc);
	loclist_use(&settings.recent, loc, MAX_RECENT);
	save_settings(&settings);
}

static void assign_drive(void) {

	int drive = selected;
	char title[40];
	snprintf(title, sizeof(title), " Assign drive %d", drive);

	char *loc = select_file(&settings, title, settings.drives[drive]);
	if (loc != NULL) {
		assign_location(drive, loc);
		free(loc);
	}
}

static void unassign(int drive) {

	if (settings.drives[drive] == NULL) {
		ui_message(UI_NORMAL, "Drive %d is not assigned", drive);
		return;
	}
	if (server_state() == SRV_RUNNING && !activate_drive(drive, NULL)) {
		ui_message(UI_ERROR, "Drive %d not changed: %s", drive, server_error());
		return;
	}
	free(settings.drives[drive]);
	settings.drives[drive] = NULL;
	set_str(&drive_errors[drive], "");
	ui_message(UI_OK, "Drive %d is not assigned anymore", drive);
	save_settings(&settings);
}

// ----------------------------------------------------------------------------
// log

static int log_color(const char *line) {
	if (!strncmp(line, "ERR:", 4) || !strncmp(line, "ERN:", 4)) {
		return UI_ERROR;
	}
	if (!strncmp(line, "WRN:", 4)) {
		return UI_WARN;
	}
	if (!strncmp(line, ">>>:", 4)) {
		return UI_TERM;
	}
	if (!strncmp(line, "DBG:", 4)) {
		return UI_DIM;
	}
	return UI_NORMAL;
}

static void draw_log_lines(int y, int height, int first) {
	for (int i = 0; i < height && first + i < server_log_num(); i++) {
		const char *line = server_log_line(first + i);
		ui_text(y + i, 0, COLS, line, log_color(line), false, false);
	}
}

typedef struct {
	int back;	// number of lines scrolled back from the end
	int height;
} logview_t;

static void draw_log(void *data, int y, int height) {

	logview_t *v = data;
	int max = server_log_num() - height;

	v->height = height;
	if (v->back > max) {
		v->back = max;
	}
	if (v->back < 0) {
		v->back = 0;
	}
	draw_log_lines(y, height, max > 0 ? max - v->back : 0);
}

static void show_log(void) {

	logview_t v = { 0, 1 };
	screen_t scr = { " Server log", "Up/Down PgUp/PgDn Home/End scroll  Esc back", draw_log, &v, NULL };

	ui_push(&scr);
	for (;;) {
		int num = server_log_num();
		int key = ui_getkey();

		if (key == UI_KEY_ESC || key == 'q' || key == 'l') {
			break;
		}
		switch (key) {
		case UI_KEY_REFRESH:
			if (v.back > 0) {
				// keep showing the same lines
				v.back += server_log_num() - num;
			}
			break;
		case KEY_UP:	v.back++;		break;
		case KEY_DOWN:	v.back--;		break;
		case KEY_PPAGE:	v.back += v.height;	break;
		case KEY_NPAGE:	v.back -= v.height;	break;
		case KEY_HOME:	v.back = server_log_num();	break;
		case KEY_END:	v.back = 0;		break;
		default:	break;
		}
	}
	ui_pop();
}

// ----------------------------------------------------------------------------
// options

enum { OPT_TEXT, OPT_PATH, OPT_FLAG, OPT_DEVICE, OPT_UNIT };

typedef struct {
	const char *name;
	int type;
	char **value;
	const char *deflt;	// what an empty value means
	const char *help;
	bool *flag;		// for OPT_FLAG, with the name of the option in the server
	const char *cmd;
} option_t;

static const option_t options[] = {
	{ "Device",		OPT_DEVICE, &settings.device,	"auto",
		"Serial device, 'auto' to search for it, or 'none'", NULL, NULL },
	{ "IEC unit",		OPT_UNIT, &settings.iec_unit,	"8 (default of the device)",
		"Unit number on the IEC bus, 4-30. Empty: leave it as it is set in the device", NULL, NULL },
	{ "IEEE488 unit",	OPT_UNIT, &settings.ieee_unit,	"8 (default of the device)",
		"Unit number on the IEEE488 bus, 4-30. Empty: leave it as it is set in the device", NULL, NULL },
	{ "Run directory",	OPT_PATH, &settings.rundir,	"(no limit)",
		"Hard limit: files outside of this directory can not be accessed", NULL, NULL },
	{ "X-commands",		OPT_TEXT, &settings.xcmds,	"(none)",
		"Sent to the device, separated by spaces, e.g. 'iec:*=+ ieee:E=-'", NULL, NULL },
	{ "Verbose",		OPT_FLAG, NULL,			NULL,
		"More log output. Changes at once, no restart needed", &settings.verbose, "verbose" },
	{ "Check certs",	OPT_FLAG, NULL,			NULL,
		"Off: https, ftps and sftp accept every host, e.g. with a self-signed certificate",
		&settings.verify_cert, "verify-cert" },
	{ "Socket",		OPT_PATH, &settings.socket,	"(use device)",
		"Socket to use instead of the device", NULL, NULL },
	{ "Tools socket",	OPT_PATH, &settings.tools,	"~/.xdtools",
		"Socket for xdcmd, also used by this shell", NULL, NULL },
	{ "Server config",	OPT_PATH, &settings.config,	"(none)",
		"Read by the server at start, e.g. ~/.xdconfig", NULL, NULL },
	{ "Server program",	OPT_PATH, &settings.server,	"(search)",
		"Path of the xdserver program", NULL, NULL },
};
#define	NUM_OPTIONS	((int)(sizeof(options) / sizeof(options[0])))

static void draw_options(void *data, int y, int height) {

	int pos = *(int*)data;

	for (int i = 0; i < NUM_OPTIONS && i + 1 < height; i++) {
		const option_t *o = &options[i];
		const char *value;
		bool dim = false;

		if (o->type == OPT_FLAG) {
			value = *o->flag ? "on" : "off";
		} else {
			value = *o->value;
			if (*value == 0) {
				value = o->deflt;
				dim = true;
			}
		}
		ui_text(y + 1 + i, 1, 16, o->name, UI_NORMAL, i == pos, false);
		ui_text(y + 1 + i, 18, COLS - 18, value, dim ? UI_DIM : UI_NORMAL, false, true);
	}
	if (NUM_OPTIONS + 3 < height) {
		ui_text(y + NUM_OPTIONS + 2, 1, COLS - 1, options[pos].help, UI_TERM, false, false);
	}
}

static void change_option(const option_t *o) {

	if (o->type == OPT_FLAG) {
		*o->flag = !*o->flag;
		char *cmd = xasprintf("%s%s", *o->flag ? "" : "no-", o->cmd);
		server_command(cmd);
		free(cmd);
		save_settings(&settings);
		return;
	}

	char *value = (o->type == OPT_DEVICE) ? select_device(*o->value) : ui_edit(o->name, *o->value);
	if (value == NULL) {
		return;
	}
	if (o->type == OPT_UNIT && value[0]) {
		char *end;
		long unit = strtol(value, &end, 10);
		if (*end || unit < 4 || unit > 30) {
			ui_message(UI_ERROR, "The unit number must be between 4 and 30");
			free(value);
			return;
		}
		// without additional zeros or blanks
		free(value);
		value = xasprintf("%ld", unit);
	}
	if (o->type == OPT_PATH && value[0]) {
		// The server changes into the run directory, so it needs absolute paths
		char *path = full_path(value, NULL);
		free(value);
		value = path;
	}
	if (strcmp(value, *o->value)) {
		set_str(o->value, value);
		if (server_state() != SRV_STOPPED) {
			restart_needed = true;
			ui_message(UI_WARN, "Restart the server with 'R' to use the new options");
		}
		save_settings(&settings);
	}
	free(value);
}

static void edit_options(void) {

	int pos = 0;
	screen_t scr = { " Options", "Up/Down move  Return change  R restart server  Esc/Left back", draw_options, &pos, NULL };

	ui_push(&scr);
	for (;;) {
		int key = ui_getkey();

		if (key == UI_KEY_ESC || key == KEY_LEFT || key == 'q' || key == 'o') {
			break;
		}
		if (ui_list_key(key, &pos, NUM_OPTIONS)) {
			continue;
		}
		if (key == UI_KEY_RETURN || (key == ' ' && options[pos].type == OPT_FLAG)) {
			change_option(&options[pos]);
		}
		if (key == 'R') {
			restart_server();
		}
	}
	ui_pop();
}

// ----------------------------------------------------------------------------
// console

static bool is_command(const char *line, const char *name, const char *shortname, const char **par) {

	size_t len = 0;
	while (isalnum((unsigned char)line[len])) {
		len++;
	}
	if ((len != strlen(name) || strncmp(line, name, len))
			&& (len != strlen(shortname) || strncmp(line, shortname, len))) {
		return false;
	}
	line += len;
	while (*line == '=' || isspace((unsigned char)*line)) {
		line++;
	}
	*par = line;
	return true;
}

/*
 * "0:=<path>", "0:=<provider>:<path>", and also "0:<provider>=<path>"
 */
static void console_assign(const char *par) {

	const char *sep = strchr(par, '=');

	if (!isdigit((unsigned char)par[0]) || par[1] != ':' || sep == NULL) {
		ui_message(UI_ERROR, "Use 'assign <drive>:=<path>' or 'assign <drive>:=<provider>:<path>'");
		return;
	}

	static const char *providers[] = { "fs", "ftp", "ftps", "sftp", "http", "https", "tcp", NULL };

	int drive = par[0] - '0';
	const char *prov = par + 2;
	int provlen = sep - prov;
	const char *path = sep + 1;

	for (int i = 0; provlen == 0 && providers[i]; i++) {
		size_t len = strlen(providers[i]);
		if (!strncmp(path, providers[i], len) && path[len] == ':') {
			prov = path;
			provlen = len;
			path += len + 1;
		}
	}

	if (*path == 0) {
		unassign(drive);
		return;
	}

	char *loc;
	if (provlen == 0 || (provlen == 2 && !strncmp(prov, "fs", 2))) {
		char *full = full_path(path, NULL);
		loc = xasprintf("fs:%s", full);
		free(full);
	} else {
		loc = clean_location(xasprintf("%.*s:%s", provlen, prov, path));
	}
	assign_location(drive, loc);
	free(loc);
}

static void console(void) {

	const char *par;
	char *line = ui_edit("Command", "");

	if (line == NULL) {
		return;
	}
	const char *cmd = line;
	while (isspace((unsigned char)*cmd)) {
		cmd++;
	}

	if (*cmd == 0) {
		// nothing to do
	} else
	if (is_command(cmd, "assign", "A", &par)) {
		// so we know what is assigned
		console_assign(par);
	} else
	if (is_command(cmd, "xcmd", "X", &par)) {
		if (server_state() == SRV_RUNNING) {
			server_command(cmd);
			ui_message(UI_WARN, "Will be sent at the next reset of the device. Use the options (o) to keep it");
		} else {
			ui_message(UI_WARN, "The server is not running. Please use the options (o)");
		}
	} else
	if (server_state() != SRV_RUNNING) {
		ui_message(UI_ERROR, "The server is not running");
	} else
	if (is_command(cmd, "quit", "Q", &par)) {
		stop_server();
	} else {
		if (is_command(cmd, "verbose", "v", &par)) {
			settings.verbose = true;
			save_settings(&settings);
		} else
		if (!strcmp(cmd, "no-verbose")) {
			settings.verbose = false;
			save_settings(&settings);
		} else
		if (!strcmp(cmd, "verify-cert") || !strcmp(cmd, "V") || !strcmp(cmd, "no-verify-cert")) {
			settings.verify_cert = (*cmd != 'n');
			save_settings(&settings);
		}
		server_command(cmd);
		// Some commands do not flush their output, but reading the next line does
		server_command("#");
	}
	free(line);
}

// ----------------------------------------------------------------------------
// main screen

#define	MAIN_KEYS(s)	"0-9 drive  a assign  u unassign  r refresh  f favs  o opts  s " s "  : cmd  l log  q quit"

static void draw_main(void *data, int y, int height);

static screen_t main_screen = { NULL, MAIN_KEYS("start"), draw_main, NULL, NULL };

static void draw_main(void *data, int y, int height) {

	(void) data;

	int end = y + height;
	char buf[200];
	int color = UI_WARN;

	main_screen.keys = (server_state() == SRV_STOPPED) ? MAIN_KEYS("start") : MAIN_KEYS("stop");

	switch (server_state()) {
	case SRV_STOPPED:
		snprintf(buf, sizeof(buf), "Server: stopped");
		color = UI_ERROR;
		break;
	case SRV_STARTING:
		snprintf(buf, sizeof(buf), "Server: waiting for the device");
		break;
	case SRV_RUNNING:
		snprintf(buf, sizeof(buf), "Server: running%s", 
				restart_needed ? " - restart (R) needed for the new options" : "");
		color = restart_needed ? UI_WARN : UI_OK;
		break;
	case SRV_STOPPING:
		snprintf(buf, sizeof(buf), "Server: %s", restart_pending ? "restarting" : "stopping");
		break;
	}
	ui_text(y++, 0, COLS, buf, color, false, false);

	char *line = xasprintf("%s: %s", settings.socket[0] ? "Socket" : "Device", 
			settings.socket[0] ? settings.socket : (settings.device[0] ? settings.device : "auto"));
	if (settings.rundir[0]) {
		char *l = xasprintf("%s   Run directory: %s", line, settings.rundir);
		free(line);
		line = l;
	}
	ui_text(y++, 0, COLS, line, UI_NORMAL, false, false);
	free(line);
	y++;

	int rows = end - y < NUM_DRIVES ? end - y : NUM_DRIVES;
	ui_list_scroll(selected, &first_drive, NUM_DRIVES, rows);

	for (int i = first_drive; i < NUM_DRIVES && y < end; i++, y++) {
		bool sel = (i == selected);
		const char *loc = settings.drives[i];
		bool err = drive_errors[i] && drive_errors[i][0];

		snprintf(buf, sizeof(buf), " %d:", i);
		ui_text(y, 0, 4, buf, drive_active[i] ? UI_OK : UI_NORMAL, sel, false);

		if (loc == NULL) {
			ui_text(y, 4, COLS - 4, "-", UI_DIM, sel, false);
		} else {
			int width = err ? (COLS - 4) / 2 : COLS - 4;
			int color = err ? UI_ERROR : (drive_active[i] ? UI_NORMAL : UI_DIM);
			ui_text(y, 4, width, location_text(loc), color, sel, true);
			if (err) {
				ui_text(y, 5 + width, COLS - 5 - width, drive_errors[i], UI_ERROR, false, false);
			}
		}
	}

	y++;
	if (y < end) {
		ui_text(y++, 0, COLS, " Log", UI_TITLE, false, false);
		int first = server_log_num() - (end - y);
		draw_log_lines(y, end - y, first > 0 ? first : 0);
	}
}

static void main_loop(void) {

	char *title = xasprintf(" XD2031 server shell - %s", settings.filename);

	main_screen.title = title;
	ui_push(&main_screen);

	while (!ui_quit()) {

		if (have_conflicts()) {
			ask_conflicts();
			continue;
		}

		int key = ui_getkey();

		if (ui_list_key(key, &selected, NUM_DRIVES)) {
			continue;
		}
		if (key >= '0' && key <= '9') {
			selected = key - '0';
			continue;
		}
		switch (key) {
		case 'a':
			assign_drive();
			break;
		case 'u':
			unassign(selected);
			break;
		case 'r':
			if (server_state() == SRV_RUNNING) {
				sync_drives(false);
			} else {
				ui_message(UI_ERROR, "The server is not running");
			}
			break;
		case 'f':
			edit_favorites(&settings);
			break;
		case 'o':
			edit_options();
			break;
		case 's':
			if (server_state() == SRV_STOPPED) {
				start_server();
			} else {
				stop_server();
			}
			break;
		case 'R':
			restart_server();
			break;
		case ':':
			console();
			break;
		case 'l':
			show_log();
			break;
		case 'q':
			if (server_state() == SRV_STOPPED || ui_confirm("Stop the server and quit?")) {
				ui_set_quit();
			}
			break;
		default:
			break;
		}
	}

	// Let the server end properly. It is terminated if this takes too long
	stop_server();
	while (server_state() != SRV_STOPPED) {
		ui_message(UI_WARN, "Stopping the server...");
		ui_draw();
		napms(50);
		server_tick();
	}
	ui_pop();
	free(title);
}

// ----------------------------------------------------------------------------

/*
 * Search the server in the directory of this program, then in the source directory next to it. If not
 * found just use the name, so it is searched in the PATH
 */
static char *find_server(const char *argv0) {

	static const char *places[] = { "xdserver", "../pcserver/xdserver", NULL };

	char *self = realpath("/proc/self/exe", NULL);
	if (self == NULL && strchr(argv0, '/')) {
		self = realpath(argv0, NULL);
	}
	if (self != NULL) {
		const char *dir = dirname(self);
		for (int i = 0; places[i]; i++) {
			char *name = xasprintf("%s/%s", dir, places[i]);
			char *real = realpath(name, NULL);
			free(name);
			if (real != NULL && access(real, X_OK) == 0) {
				free(self);
				return real;
			}
			free(real);
		}
		free(self);
	}
	return xstrdup("xdserver");
}

static void on_signal(int sig) {
	(void) sig;
	ui_set_quit();
}

static void usage(FILE *f) {
	fprintf(f, "Usage: xdshell [options]\n"
		"Runs the xdserver, and allows to control it.\n"
		"\n"
		"  -c <file>   file to keep the settings, instead of ~/.xdshell\n"
		"  -n          do not start the server automatically\n"
		"  -h, -?      show this help\n");
}

int main(int argc, char *argv[]) {

	char *filename = NULL;
	bool autostart = true;
	int opt;

	while ((opt = getopt(argc, argv, "c:nh")) != -1) {
		switch (opt) {
		case 'c':
			set_str(&filename, optarg);
			break;
		case 'n':
			autostart = false;
			break;
		case 'h':
			usage(stdout);
			return 0;
		default:
			// getopt returns '?' for errors as well
			usage(optopt == '?' ? stdout : stderr);
			return optopt == '?' ? 0 : 1;
		}
	}
	if (optind < argc) {
		usage(stderr);
		return 1;
	}

	if (filename == NULL) {
		filename = settings_default_name();
	}
	if (settings_load(&settings, filename) < 0) {
		// do not continue, as this would overwrite the file
		fprintf(stderr, "xdshell: Can not read %s: %s\n", filename, strerror(errno));
		free(filename);
		settings_free(&settings);
		return 1;
	}
	free(filename);

	default_server = find_server(argv[0]);

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	// While we are suspended nobody reads the log, so the server would hang
	signal(SIGTSTP, SIG_IGN);

	if (!ui_init(idle)) {
		fprintf(stderr, "xdshell: No usable terminal\n");
		return 1;
	}

	update_status();
	int missing = check_drives();
	if (missing) {
		ui_message(UI_ERROR, "%d drive(s) not available", missing);
	}
	if (autostart) {
		start_server();
	}
	main_loop();
	ui_end();

	settings_free(&settings);
	free(default_server);
	for (int i = 0; i < NUM_DRIVES; i++) {
		free(drive_errors[i]);
		free(conflicts[i]);
	}
	return 0;
}
