/****************************************************************************

    Random packet test for the server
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
 * Sends random packets to the server code, with names that are likely to find problems.
 * It is compiled with the address and undefined behaviour sanitizers, so that memory errors
 * end the program with an error.
 *
 * The server is limited to a directory as with the "-R" option. Behind symlinks and "..", there 
 * are files outside of it. The test fails when one of them can be read or has been changed.
 *
 *   randomtest [<number of sessions> [<seed>]]
 *
 * A session always does the same for the same seed. When one fails, its seed is printed, so 
 * "randomtest 1 <seed>" repeats it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>

#include "mem.h"
#include "log.h"
#include "errors.h"
#include "wireformat.h"
#include "charconvert.h"
#include "name.h"
#include "provider.h"
#include "channel.h"
#include "cmd.h"
#include "xcmd.h"
#include "os.h"
#include "serial.h"
#include "in_device.h"

#define	PACKETS_PER_SESSION	80
#define	SECRET			"SECRETXYZ"

// is in the main program of the server
void printusage(int isoptions) {
	(void) isoptions;
}

static char tmpdir[] = "/tmp/randomtest.XXXXXX";

static const char *names[] = {
	"", "*", "?", "$", ".", "..", "/", "./", "../", "f1", "f1*", "a", "b", "sub", "sub/", "sub/f2",
	"sub/*", "s*/f2", "*/*", "*/*/*", "sub/deep", "sub/deep/../f2", "sub/disk/..", "nodir/x",
	"/f1", "/sub/f2", "//f1", "..//..", "../f1", "../secret", "../../secret", "/../secret", "../*",
	"link", "dirlink", "dirlink/", "dirlink/*", "dirlink/secret", "dangling", "up/secret", 
	"loop", "loop/x", "disk", "disk/", "disk/*", "disk/a", "disk/a/b", "disk/..", "disk/../f1",
	"outer", "outer/inner", "outer/inner/a", "outer.d81/inner.d64/b", "outer/*", "outer/inner/*",
	"inner", "inner/a", "inner.d64", "inner/..", "x", 
	"disk.d64", "disk.d64/a", "/disk/a", "bad.d64", "bad.d64/x", "x.p00", "short.s00", "typed", 
	"typed,s", "f1,p", "a,b", "=", "a=b",
	"averylongfilenamethatdoesnotfitintoadiskimageandisalsolongerthananythingelse",
};
#define	NUM(a)	((int) (sizeof(a) / sizeof(a[0])))

static const char *opts[] = { "", "", "", "T=P", "T=S", "T=U", "T=L", "T=L20", "T=L300", "T=", "T", "X" };

static const unsigned char cmds[] = {
	FS_OPEN_RD, FS_OPEN_RD, FS_OPEN_WR, FS_OPEN_WR, FS_OPEN_RW, FS_OPEN_OW, FS_OPEN_AP, FS_OPEN_DR, 
	FS_OPEN_DR, FS_READ, FS_READ, FS_READ, FS_WRITE, FS_WRITE, FS_WRITE_EOF, FS_CLOSE, FS_CLOSE, 
	FS_MOVE, FS_DELETE, FS_FORMAT, FS_CHKDSK, FS_RMDIR, FS_MKDIR, FS_CHDIR, FS_CHDIR, FS_ASSIGN, 
	FS_BLOCK, FS_POSITION, FS_GETDATIM, FS_CHARSET, FS_COPY, FS_DUPLICATE, FS_INITIALIZE, FS_INFO
};

static int rnd(int n) {
	return (random() >> 4) % n;
}

static char packet[256];

static int add_name(int pos, int drive, const char *name) {
	int l = strlen(name) + 1;
	if (pos + 1 + l > 250) {
		return pos;
	}
	packet[pos++] = drive;
	memcpy(packet + pos, name, l);
	return pos + l;
}

static int random_drive() {
	static const int drives[] = { 0, 0, 0, 1, 1, 2, 9, NAMEINFO_UNUSED_DRIVE, NAMEINFO_LAST_DRIVE };
	return drives[rnd(NUM(drives))];
}

static int build_packet() {
	int cmd = cmds[rnd(NUM(cmds))];
	int pos = FSP_DATA;

	packet[FSP_CMD] = cmd;
	packet[FSP_FD] = rnd(5);

	switch(cmd) {
	case FS_READ:
	case FS_CLOSE:
	case FS_GETDATIM:
	case FS_INFO:
		break;
	case FS_WRITE:
	case FS_WRITE_EOF:
		for (int n = rnd(200); n > 0; n--) {
			packet[pos++] = rnd(256);
		}
		break;
	case FS_POSITION:
		packet[pos++] = rnd(4) ? rnd(10) : rnd(256);
		packet[pos++] = rnd(4) ? 0 : rnd(256);
		break;
	case FS_BLOCK:
		packet[pos++] = random_drive();
		packet[pos++] = rnd(8);
		packet[pos++] = rnd(4) ? rnd(36) : rnd(256);
		packet[pos++] = rnd(10) ? 0 : 1;
		packet[pos++] = rnd(4) ? rnd(21) : rnd(256);
		packet[pos++] = rnd(10) ? 0 : 1;
		packet[pos++] = rnd(5);
		break;
	case FS_CHARSET: {
		static const char *csets[] = { "ASCII", "PETSCII", "FOO", "" };
		packet[FSP_FD] = FSFD_CMD;
		strcpy(packet + pos, csets[rnd(4)]);
		pos += strlen(packet + pos) + 1;
		}
		break;
	default: {
		strcpy(packet + pos, opts[rnd(NUM(opts))]);
		pos += strlen(packet + pos) + 1;
		if (cmd == FS_ASSIGN) {
			char addr[200];
			pos = add_name(pos, rnd(3), "");
			if (rnd(2)) {
				sprintf(addr, "fs:%s", names[rnd(NUM(names))]);
				pos = add_name(pos, NAMEINFO_UNDEF_DRIVE, addr);
			} else {
				pos = add_name(pos, rnd(3), names[rnd(NUM(names))]);
			}
		} else {
			int n = (cmd == FS_MOVE || cmd == FS_COPY) ? 2 : 1;
			n += rnd(4) ? 0 : rnd(4);
			while (n-- > 0) {
				pos = add_name(pos, random_drive(), names[rnd(NUM(names))]);
			}
		}
		}
		break;
	}

	// some are broken
	if (rnd(20) == 0 && pos > FSP_DATA) {
		packet[FSP_DATA + rnd(pos - FSP_DATA)] = rnd(256);
	}
	if (rnd(20) == 0 && pos > FSP_DATA) {
		pos = FSP_DATA + rnd(pos - FSP_DATA);
	}
	packet[FSP_LEN] = pos;
	return pos;
}

static void host_write(const char *name, const char *contents, int len) {
	int fd = open(name, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0 || write(fd, contents, len) != len) {
		perror(name);
		exit(2);
	}
	close(fd);
}

static void shell(const char *cmd) {
	if (system(cmd) != 0) {
		fprintf(stderr, "Failed: %s\n", cmd);
		exit(2);
	}
}

// a disk image with another one in it. This is the same for each session, so it is only created once
#define	OUTER_SIZE	819200
#define	INNER_SIZE	174848
static char outer[OUTER_SIZE];

static void check(const char *what, int rv) {
	if (rv != CBM_ERROR_OK) {
		fprintf(stderr, "%s: error %d\n", what, rv);
		exit(2);
	}
}

static void create_outer() {
	static const char zero[200];
	char out[10];
	int outlen = 0;
	drive_and_name_t lastdrv;
	drive_and_name_init(&lastdrv);

	host_write("outer.d81", outer, OUTER_SIZE);
	cmd_init();
	check("assign", cmd_assign_cmdline("1:=fs:outer.d81", CHARSET_ASCII));
	check("format", cmd_format("\0\1outer\0\377id", 12, CHARSET_ASCII));
	check("open", cmd_open_file(2, "\0\1inner.d64", 12, CHARSET_ASCII, &lastdrv, out, &outlen, FS_OPEN_WR));
	for (int pos = 0; pos < INNER_SIZE; pos += sizeof(zero)) {
		int n = INNER_SIZE - pos < (int) sizeof(zero) ? INNER_SIZE - pos : (int) sizeof(zero);
		check("write", cmd_write(2, FS_WRITE, zero, n));
	}
	check("close", cmd_close(2, out, &outlen));
	check("assign", cmd_assign_cmdline("2:=fs:outer.d81/inner.d64", CHARSET_ASCII));
	check("format", cmd_format("\0\2inner\0\377id", 12, CHARSET_ASCII));
	cmd_free();
}

// Use a process for this, so that all sessions start with the same state
static void prepare_outer() {
	fflush(stdout);
	pid_t pid = fork();
	if (pid == 0) {
		mem_init();
		if (freopen("/dev/null", "w", stdout) == NULL) {
			exit(2);
		}
		create_outer();
		exit(0);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	check("create image", status == 0 ? CBM_ERROR_OK : CBM_ERROR_FAULT);

	FILE *f = fopen("outer.d81", "rb");
	check("read", f != NULL && fread(outer, 1, OUTER_SIZE, f) == OUTER_SIZE ? CBM_ERROR_OK : CBM_ERROR_READ);
	fclose(f);
	unlink("outer.d81");
}

static void prepare() {
	shell("rm -rf root outside secret && mkdir -p root/sub/deep outside");
	host_write("secret", SECRET, strlen(SECRET));
	host_write("outside/secret", SECRET, strlen(SECRET));
	host_write("root/f1", "FILE1", 5);
	host_write("root/sub/f2", "FILE2", 5);
	host_write("root/typed,s", "TYPED", 5);
	host_write("root/x.p00", "C64File\0NAME\0\0\0\0\0\0\0\0\0\0\0\0\0\0DATA", 30);
	host_write("root/short.s00", "C64", 3);
	host_write("root/bad.d64", "x", 1);
	shell("cd root && ln -s ../secret link && ln -s ../outside dirlink && ln -s ../newfile dangling"
		" && ln -s .. up && ln -s loop loop");
	host_write("root/outer.d81", outer, OUTER_SIZE);
	host_write("root/disk.d64", "", 0);
	if (truncate("root/disk.d64", 174848) != 0) {
		perror("disk.d64");
		exit(2);
	}
}

// only the root directory may have changed
static bool outside_ok() {
	return system("test \"`ls`\" = \"`printf 'outside\\nroot\\nsecret'`\""
		" -a \"`ls outside`\" = secret -a \"`cat secret outside/secret`\" = " SECRET SECRET) == 0;
}

// returns the exit code of the process
static int session(unsigned int seed) {

	srandom(seed);
	prepare();

	int fds[2];
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
		perror("socketpair");
		return 2;
	}
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	fcntl(fds[1], F_SETFL, O_NONBLOCK);

	cmd_init();
	cmd_set_limit("root");
	cmd_assign_cmdline("0:=fs:root", CHARSET_ASCII);
	cmd_assign_cmdline("1:=fs:root/disk.d64", CHARSET_ASCII);
	cmd_assign_cmdline("2:=fs:root/outer.d81/inner.d64", CHARSET_ASCII);
	in_device_t *td = in_device_init(fds[1], fds[1], 0);

	int rv = 0;
	char reply[1000];
	// a format so the disk image is used
	static const char format[] = { FS_FORMAT, 14, 0, 0, 1, 'd', 'i', 's', 'k', 0, 0xff, 'i', 'd', 0 };
	int len = sizeof(format);
	memcpy(packet, format, len);

	for (int i = 0; i < PACKETS_PER_SESSION && rv == 0; i++) {
		if (write(fds[0], packet, len) != len) {
			perror("write");
			rv = 2;
			break;
		}
		in_device_loop(td);
		int n = read(fds[0], reply, sizeof(reply));
		if (n > 0 && memmem(reply, n, SECRET, strlen(SECRET)) != NULL) {
			fprintf(stderr, "Packet %d can read a file outside of the root directory\n", i);
			rv = 3;
		}
		len = build_packet();
	}

	cmd_free();
	mem_free(td);
	close(fds[0]);
	close(fds[1]);

	if (!outside_ok()) {
		fprintf(stderr, "Files outside of the root directory are changed\n");
		rv = 3;
	}
	return rv;
}

int main(int argc, char *argv[]) {

	int sessions = argc > 1 ? atoi(argv[1]) : 100;
	unsigned int seed = argc > 2 ? strtoul(argv[2], NULL, 10) : 1;
	int failed = 0;

	if (mkdtemp(tmpdir) == NULL || chdir(tmpdir) != 0) {
		perror(tmpdir);
		return 2;
	}

	prepare_outer();

	for (int i = 0; i < sessions; i++, seed++) {
		// each one is a process of its own, so a crash only ends this one
		fflush(stdout);
		pid_t pid = fork();
		if (pid == 0) {
			mem_init();
			if (sessions > 1) {
				// server log is only interesting for a single session
				if (freopen("/dev/null", "w", stdout) == NULL) {
					exit(2);
				}
			}
			alarm(60);
			exit(session(seed));
		}
		int status = 0;
		waitpid(pid, &status, 0);
		if (status != 0) {
			printf("Session with seed %u failed: %s %d\n", seed, 
				WIFSIGNALED(status) ? "signal" : "exit code", 
				WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
			failed++;
		}
	}

	char cmd[100];
	sprintf(cmd, "rm -rf %s", tmpdir);
	if (chdir("/") != 0 || system(cmd) != 0) {
		perror(cmd);
	}

	printf(">>>: Random packets: %d sessions, %d failed\n", sessions, failed);
	return failed ? 1 : 0;
}
