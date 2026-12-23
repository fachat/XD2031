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

#ifndef XDSHELL_SELECTOR_H
#define XDSHELL_SELECTOR_H

#include "settings.h"

/*
 * All functions return the selected location as new string, or NULL if aborted
 */

// File selector. It starts at the given location if this is a file or directory,
// or where it has been used the last time if start is NULL
char *select_file(settings_t *s, const char *title, const char *start);

// Select a serial device, starts in /dev. Returns a path, "auto", or "none"
char *select_device(const char *current);

// Let the user edit the list of favorites. Saves the changes
void edit_favorites(settings_t *s);

// Convert the "//" of an URL (behind the provider), and remove slashes at the end.
// The parameter is freed
char *clean_location(char *loc);

// The text to show for a location. Is valid until the next call
const char *location_text(const char *loc);

// Remove trailing slashes, replace "~", and make it an absolute path starting at dir (or at the
// current directory if NULL). Does not follow symlinks.
char *full_path(const char *path, const char *dir);

// save the settings, and show a message if there is a problem
void save_settings(const settings_t *s);

#endif
