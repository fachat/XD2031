/****************************************************************************

    xd2031 filesystem server - command frontend
    Copyright (C) 2018 Andre Fachat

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

#include <sys/types.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include "os.h"
#include "mem.h"
#include "terminal.h"
#include "wireformat.h"
#include "name.h"
#include "xdcmd.h"
#include "cerrno.h"


// Assign drives, and list what is assigned

int cmd_assign(int sockfd, int argc, const char *argv[]) {

        int rv = CBM_ERROR_OK;
	const int BUFLEN = 255;	
	uint8_t *name = mem_alloc_c(BUFLEN+1, "parse buffer");
	uint8_t *buf = mem_alloc_c(BUFLEN+1, "msg buffer");
	uint8_t pkgfd = 0;
	nameinfo_t ninfo;


        int p = 0;

        // check filenames
        if ((argc - p) != 1) {
                log_error("Too few parameters!\n");
                return CBM_ERROR_SYNTAX_NONAME;
        }

        // note that parse_filename parses in-place, nameinfo then points to name buffer
        strncpy((char*)name, argv[0], BUFLEN);
        name[BUFLEN] = 0;

	nameinfo_init(&ninfo);
        parse_cmd_pars(name, strlen((const char*)name), FS_ASSIGN, &ninfo);

        if (send_longcmd(sockfd, FS_ASSIGN, pkgfd, &ninfo)) {
	        if ((recv_packet(sockfd, buf, 256) > 0)
                	&& buf[FSP_CMD] == FS_REPLY) {
		       	
			if (buf[FSP_DATA] != CBM_ERROR_OK) {

				log_error("Error opening file: %d\n", buf[FSP_DATA]);
				rv = buf[FSP_DATA];
			}
		} else {
			log_error("Problem receiving reply to open\n");
			rv = CBM_ERROR_FAULT;
		}
	} else {
		log_error("Problem sending open\n");
	}
	mem_free(buf);
	mem_free(name);

	return rv;
}


// --------------------------------------------------------------------------

int cmd_drives(int sockfd, int argc, const char *argv[]) {

	(void) argv;

	int rv = CBM_ERROR_OK;
	int drive = 0;
	uint8_t *buf = mem_alloc_c(256, "msg buffer");

	if (argc > 0) {
		log_error("Too many parameters!\n");
		mem_free(buf);
		return CBM_ERROR_SYNTAX_INVAL;
	}

	while (rv == CBM_ERROR_OK) {

		// each reply is the next assigned drive
		uint8_t req[FSP_DATA + 1];
		req[FSP_CMD] = FS_GETDRIVE;
		req[FSP_LEN] = sizeof(req);
		req[FSP_FD] = 0;
		req[FSP_DATA] = drive;

		if (send_packet(sockfd, req, sizeof(req)) < 0 || recv_packet(sockfd, buf, 256) <= FSP_DATA) {
			log_error("Problem talking to the server\n");
			rv = CBM_ERROR_FAULT;
		} else
		if (buf[FSP_CMD] == FS_DATA_EOF) {
			uint8_t *data = buf + FSP_DATA;
			printf("%d:=%s%s\n", data[FS_GETDRIVE_DRIVE], data + FS_GETDRIVE_NAME,
				(data[FS_GETDRIVE_FLAGS] & FS_GETDRIVE_FLAG_CUT) ? "..." : "");
			drive = data[FS_GETDRIVE_DRIVE] + 1;
		} else
		if (buf[FSP_DATA] == CBM_ERROR_DRIVE_NOT_READY) {
			// no more drives
			break;
		} else {
			// older servers do not know this command
			log_error("Error reading the drives: %d\n", buf[FSP_DATA]);
			rv = buf[FSP_DATA];
		}
	}
	mem_free(buf);

	return rv;
}
