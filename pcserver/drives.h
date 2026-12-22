/****************************************************************************

    Commodore filesystem server
    Copyright (C) 2012,2018,2022 Andre Fachat

    Derived from:
    OS/A65 Version 1.3.12
    Multitasking Operating System for 6502 Computers
    Copyright (C) 1989-1997 Andre Fachat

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

#ifndef DRIVES_H
#define DRIVES_H

#include <stdbool.h>

// -----------------------------------------------------------------

// maximum number of directories below the assigned one
#define	MAX_CD_DEPTH	32

/**
 * An assigned drive.
 *
 * "ep" is what has been assigned. When changing into a subdirectory (or disk image), 
 * its endpoint is put on the "cdstack". So changing to the parent directory 
 * just removes the last entry, no matter if that is a directory or a disk image. It
 * is not possible to go above the assigned directory this way.
 *
 * The drive counts as one "is_assigned" for each of the endpoints.
 */
typedef struct {
        int             drive;
        endpoint_t      *ep;
	int		cddepth;		// number of valid entries in cdstack
	endpoint_t	*cdstack[MAX_CD_DEPTH];
} drive_t;

void drives_init();

void drives_free();

drive_t *drive_find(int drive);

// find the drive that currently is in the given endpoint
drive_t *drive_find_by_endpoint(endpoint_t *ep);

// get the endpoint for the current directory of the drive
endpoint_t *drive_current(drive_t *drv);

/**
 * Get the endpoint where to start with resolving the given path.
 * This is the current directory, unless the path starts with "/" for the assigned directory,
 * or with "../" for the parent of the current directory. *path is moved behind these parts.
 *
 * If there are more "../" than parent directories, the rest is left in the path. It is then up
 * to the provider if they are allowed.
 *
 * When isdir is set, the path is that of a directory, i.e. also a path that only consists 
 * of ".." (without "/") is handled.
 */
endpoint_t *drive_path_start(drive_t *drv, const char **path, bool isdir);

/**
 * Set a new list of directories below the assigned directory, i.e. change the current directory. 
 * The caller needs to have incremented is_assigned for the endpoints in the list.
 */
void drive_set_cdstack(drive_t *drv, endpoint_t **stack, int depth);

int drive_unassign(int drive);

void drive_assign(int drive, endpoint_t *newep);

void drives_dump(const char *prefix, const char *eppref);

#endif

