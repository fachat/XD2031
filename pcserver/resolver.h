
/****************************************************************************

    Serial line filesystem server
    Copyright (C) 2012 Andre Fachat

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

#ifndef RESOLVER_H
#define RESOLVER_H


/** 
 * resolve the endpoint for a given pattern. This is separated from the
 * file-path resolve, as a found endpoint can be reused in later 
 * file pattern (e.g. in "C0:foo=bar"), where endpoint drive "0" is reused
 * for the second file-path "bar" as well.
 *
 * ep is not changed if no endpoint is found in the pattern, so it should
 * be set to either NULL or the endpoint to reuse before the call.
 * If an endpoint is found, ep is set to it.
 *
 * The parameters drive and drivename come from the nameinfo_t.
 */
int resolve_endpoint(drive_and_name_t *dname, charset_t cset, int privileged, endpoint_t **ep);

/**
 * open the root directory of an endpoint, as start for resolve_dir().
 * Returns CBM_ERROR_DRIVE_NOT_READY and sets *outdir to NULL if that fails.
 */
int resolve_root(endpoint_t *ep, file_t **outdir);

/**
 * Get the endpoint where the path in dname starts. This is the given endpoint as returned from 
 * resolve_endpoint(), i.e. the current directory of a drive, unless the path starts with "/"
 * or "../". The name in dname is moved behind these. See drive_path_start().
 */
endpoint_t *resolve_start(endpoint_t *ep, drive_and_name_t *dname, bool isdir);

/**
 * Open the directory that contains the file (pattern) given in dname. This is what all commands use: 
 * it combines resolve_start(), resolve_root(), and resolve_dir().
 * On return the name in dname only has the file name (pattern).
 *
 * If *outdir is not NULL on return, the caller has to close it - even if there was an error.
 */
int resolve_path(endpoint_t *ep, drive_and_name_t *dname, charset_t cset, file_t **outdir);

/**
 * resolve a given file-path (pattern) from the start directory (given in inoutdir),
 * to the final directory (returned in inoutdir)
 * and the filename rest of the given file-path (returned in pattern)
 * The rootprov provider is used in case there is no drive number given. This
 * can be used in commands with multiple patterns, where the drive is only given
 * in the first name.
 */
int resolve_dir(const char **pattern, charset_t cset, file_t **inoutdir);


/**
 * check whether the first part of the pattern, up to the '/', is a directory in dir (this 
 * includes disk images). Returns false when there is a file that matches the pattern as a 
 * whole, i.e. that has the '/' in its name. Moves the scan position of dir.
 */
bool resolve_is_subdir(file_t *dir, const char *pattern, charset_t cset);

/**
 * scan a given directory (dir) for a search file-pattern (pattern), returning
 * the resulting directory entry in direntry. The pattern in/out parameter
 * is moved to behind the consumed file-pattern. 
 *
 * This method can be called multiple times to find all matching directory
 * entries (as long as pattern is reset between calls).
 *
 * Note that the directory entry is potentially wrapped in case an encapsulated
 * file (e.g. .gz, .P00) or directory (.zip, .D64) is detected.
 *
 * When isdirscan is true, the directory entries for disk header and blocks free
 * are also returned where available.
 *
 * rdflag is set to READFLAG_EOF if it is the last entry (only relevant on dirscan,
 * to send an EOF with the last entry.
 *
 * num_pattern describes how many patterns are in the pattern[][] parameter. Only
 * if num_pattern == 1 the found values are modified (e.g. as part of resolve_dir).
 */
int resolve_scan(file_t *dir, drive_and_name_t *pattern, int num_pattern, charset_t cset, bool isdirscan,
	direntry_t **outde, int *rdflag);

/**
 * scan a directory and open the file, optionally creating it.
 * Does _not_ close the directory so you can call it repeatedly
 * to open multiple files matching the same pattern.
 */
int resolve_open(file_t *dir,
                drive_and_name_t *inname, charset_t cset, openpars_t *pars, uint8_t type, file_t **outfile);


#endif
