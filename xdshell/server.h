/****************************************************************************

    xd2031 filesystem server - curses shell
    Runs the server and talks to it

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

#ifndef XDSHELL_SERVER_H
#define XDSHELL_SERVER_H

#include <stdbool.h>
#include <sys/types.h>

#include "settings.h"

typedef enum {
	SRV_STOPPED,
	SRV_STARTING,		// started, but not listening yet, e.g. waits for the device
	SRV_RUNNING,
	SRV_STOPPING
} srv_state_t;

// events returned by server_tick(), ORed
#define	SRV_EV_CHANGED	1	// new log output or new state
#define	SRV_EV_READY	2	// the server now accepts commands
#define	SRV_EV_EXIT	4	// the server has ended

srv_state_t server_state(void);
pid_t server_pid(void);

// file descriptor to wait for log output, or -1
int server_log_fd(void);

// Start the server. The drives are not assigned yet, this can be done after SRV_EV_READY
// returns false if not possible, see server_error()
bool server_start(const settings_t *s);

// Ask the server to end. This takes some time, wait for SRV_EV_EXIT
void server_stop(void);

// Has to be called regularly. Does not block
int server_tick(void);

// Send a line to the console of the server
void server_command(const char *cmd);

// Assign a location to a drive, or un-assign the drive if loc is NULL
// returns false on error, see server_error()
bool server_assign(int drive, const char *loc);

// Read the locations of all assigned drives. They are NULL when not assigned, otherwise to be freed
// by the caller. A location that is not completely known ends with "..."
// returns false on error, see server_error()
bool server_get_drives(char *locs[NUM_DRIVES]);

// Check if two locations are the same, even if written in a different way
// Check if a local location exists, without using the server. Returns the reason if it can not be used, or 
// NULL if it is ok. Locations on other hosts, and paths within a ZIP file or disk image are not checked.
const char *check_location(const char *loc);

bool same_location(const char *loc1, const char *loc2);

// Text for the last problem
const char *server_error(void);

// true if the last server_assign() has failed because the server did not answer in time
bool server_no_answer(void);

// The log. Line 0 is the oldest one that is still available
int server_log_num(void);

/*
 * What the device has told about itself. This is taken from the log, and reset when the server or the
 * device starts.
 */
typedef struct {
	int iec_unit;		// unit numbers, 0 if not known
	int ieee_unit;
	bool petscii;		// PETSCII on the bus is converted to ASCII, only valid if charset_known
	bool charset_known;
} devinfo_t;

const devinfo_t *server_devinfo(void);

// Look for information about the device in a line of the log
void devinfo_parse(devinfo_t *info, const char *line);

const char *server_log_line(int n);

// Add own messages to the log
void server_log_add(const char *line);

#endif
