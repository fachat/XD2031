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

#ifndef XDSHELL_SETTINGS_H
#define XDSHELL_SETTINGS_H

#include <stdbool.h>

#define	NUM_DRIVES	10
#define	MAX_RECENT	20

/*
 * A location is what can be assigned to a drive, always including the provider,
 * e.g. "fs:/home/me/games.d64" or "ftp:ftp.zimmers.net/pub/cbm"
 */

typedef struct {
	char **loc;
	int num;
} loclist_t;

typedef struct {
	char *filename;			// where the settings are stored

	// Options for the server; an empty string means "not set". Never NULL.
	char *server;			// path of the server binary
	char *device;
	char *socket;
	char *tools;
	char *config;
	char *rundir;
	char *xcmds;			// separated by spaces
	char *iec_unit;			// unit number (device address) on the IEC bus
	char *ieee_unit;		// same for IEEE488
	bool verbose;
	bool verify_cert;		// check the certificates of https, ftps and sftp

	char *lastdir;			// where to start the file selector
	char *drives[NUM_DRIVES];	// location, or NULL if not assigned
	loclist_t recent;		// last one used comes first
	loclist_t favorites;

	loclist_t unknown;		// lines we do not know, kept when saving
} settings_t;

// strdup() that never returns NULL
char *xstrdup(const char *s);

// asprintf() that returns the string and never NULL
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// replace the string in *var by a copy of value
void set_str(char **var, const char *value);

// Is this a location on another host, e.g. "ftp:host/path"? The case of the provider name does not matter.
bool is_remote(const char *loc);

// Path of the default settings file
char *settings_default_name(void);

// Set the defaults and read the file. It is ok if the file does not exist.
// returns 0 when ok, -1 on error with errno set
int settings_load(settings_t *s, const char *filename);

// returns 0 when ok, -1 on error with errno set
int settings_save(const settings_t *s);

void settings_free(settings_t *s);

// returns the position in the list or -1
int loclist_find(const loclist_t *l, const char *loc);

// append; returns false if it already is in the list
bool loclist_add(loclist_t *l, const char *loc);

void loclist_remove(loclist_t *l, int pos);

// put the location at the start of the list, and limit its length
void loclist_use(loclist_t *l, const char *loc, int maxlen);

#endif
