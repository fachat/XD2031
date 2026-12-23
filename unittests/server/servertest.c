/****************************************************************************

    Unit tests for the server commands and providers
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
 * Calls the server commands directly, without a serial line or socket, on files in a
 * temporary directory. Disk images are created empty and then formatted by the server.
 *
 * Names are given as in a CBM command, e.g. "0:file" or "file". Several names are 
 * separated with a '|'. The file type is given as option string, e.g. "T=S".
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <signal.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <zlib.h>

#include "myunit.h"

#include "mem.h"
#include "log.h"
#include "errors.h"
#include "wireformat.h"
#include "charconvert.h"
#include "wildcard.h"
#include "name.h"
#include "openpars.h"
#include "provider.h"
#include "drives.h"
#include "channel.h"
#include "cmd.h"
#include "xcmd.h"

#define	CHAN	2

// is in the main program of the server
void printusage(int isoptions) {
	(void) isoptions;
}

// -----------------------------------------------------------------------
// helpers

static char tmpdir[] = "/tmp/servertest.XXXXXX";
static drive_and_name_t lastdrv;

static char pkt[512];

// build a file name packet as the firmware does
static int packet(const char *options, const char *names) {
	char *p = pkt;
	strcpy(p, options);
	p += strlen(p) + 1;

	char *list = strdup(names);
	for (char *n = list; n != NULL; ) {
		char *next = strchr(n, '|');
		if (next) {
			*next++ = 0;
		}
		char *colon = strchr(n, ':');
		if (colon == NULL) {
			*p++ = (char) NAMEINFO_UNUSED_DRIVE;
		} else
		if (colon == n) {
			*p++ = (char) NAMEINFO_LAST_DRIVE;
			n++;
		} else
		if (isdigit(n[0]) && colon == n + 1) {
			*p++ = n[0] - '0';
			n += 2;
		} else {
			// provider name stays in the name
			*p++ = (char) NAMEINFO_UNDEF_DRIVE;
		}
		strcpy(p, n);
		p += strlen(p) + 1;
		n = next;
	}
	free(list);
	return p - pkt;
}

static int assign(const char *param) {
	return cmd_assign_cmdline(param, CHARSET_ASCII);
}

static int open_file(int chan, int cmd, const char *options, const char *name) {
	char outbuf[10];
	int outlen = 0;
	int len = packet(options, name);
	return cmd_open_file(chan, pkt, len, CHARSET_ASCII, &lastdrv, outbuf, &outlen, cmd);
}

static int close_file(int chan) {
	char outbuf[10];
	int outlen = 0;
	return cmd_close(chan, outbuf, &outlen);
}

// open, write and close
static int put(int cmd, const char *options, const char *name, const char *data, int len) {
	int rv = open_file(CHAN, cmd, options, name);
	if (rv != CBM_ERROR_OK) {
		return rv;
	}
	while (rv == CBM_ERROR_OK && len > 0) {
		int n = len > 200 ? 200 : len;
		len -= n;
		rv = cmd_write(CHAN, len ? FS_WRITE : FS_WRITE_EOF, data, n);
		data += n;
	}
	int rvc = close_file(CHAN);
	return rv == CBM_ERROR_OK ? rvc : rv;
}

static int put_str(const char *name, const char *data) {
	return put(FS_OPEN_WR, "", name, data, strlen(data));
}

static char data[1024*1024];
static int datalen;

// open, read and close. Result is in data/datalen
static int get(const char *options, const char *name) {
	datalen = 0;
	memset(data, 0, 100);
	int rv = open_file(CHAN, FS_OPEN_RD, options, name);
	if (rv != CBM_ERROR_OK) {
		return rv;
	}
	int readflag = 0;
	while (rv == CBM_ERROR_OK && !(readflag & READFLAG_EOF)) {
		int len = 0;
		readflag = 0;
		rv = cmd_read(CHAN, data + datalen, &len, &readflag, CHARSET_ASCII, &lastdrv);
		if (rv == CBM_ERROR_OK) {
			datalen += len;
			data[datalen] = 0;
		}
	}
	close_file(CHAN);
	return rv;
}

// returns the contents, or the error number as string
static const char *get_str(const char *name) {
	int rv = get("", name);
	if (rv != CBM_ERROR_OK) {
		sprintf(data, "error %d", rv);
	}
	return data;
}

static char listing[4096];
static int free_blocks;

// Directory as string. Each entry is followed by a blank, in the sequence given by the
// server. Headers are shown as "[drive]" or "{drive}" when the load address is suppressed,
// the last line as "." or "," when the end bytes are suppressed.
static const char *list(const char *names) {
	listing[0] = 0;
	free_blocks = -1;

	int len = packet("", names);
	int rv = cmd_open_dir(CHAN, pkt, len, CHARSET_ASCII, &lastdrv);
	if (rv != CBM_ERROR_OK) {
		sprintf(listing, "error %d", rv);
		return listing;
	}
	char buf[300];
	int readflag = 0;
	char *p = listing;
	while (rv == CBM_ERROR_OK && !(readflag & READFLAG_EOF)) {
		readflag = 0;
		len = 0;
		rv = cmd_read(CHAN, buf, &len, &readflag, CHARSET_ASCII, &lastdrv);
		if (rv != CBM_ERROR_OK) {
			break;
		}
		unsigned int size = (buf[FS_DIR_LEN] & 0xff) | ((buf[FS_DIR_LEN+1] & 0xff) << 8)
				| ((buf[FS_DIR_LEN+2] & 0xff) << 16);
		switch(buf[FS_DIR_MODE]) {
		case FS_DIR_MOD_NAM:
			p += sprintf(p, "[%u] ", size);
			break;
		case FS_DIR_MOD_NAS:
			p += sprintf(p, "{%u} ", size);
			break;
		case FS_DIR_MOD_FRE:
			p += sprintf(p, ".");
			free_blocks = size / 256;
			break;
		case FS_DIR_MOD_FRS:
			p += sprintf(p, ", ");
			break;
		case FS_DIR_MOD_DIR:
			p += sprintf(p, "%s/ ", buf + FS_DIR_NAME);
			break;
		default:
			p += sprintf(p, "%s ", buf + FS_DIR_NAME);
			break;
		}
	}
	close_file(CHAN);
	return listing;
}

// returns the number of deleted files, or the negative error number
static int scratch(const char *names, int isrmdir) {
	char outbuf[10];
	int outlen = 0;
	int len = packet("", names);
	int rv = cmd_delete(pkt, len, CHARSET_ASCII, outbuf, &outlen, isrmdir);
	return rv == CBM_ERROR_SCRATCHED ? outbuf[0] : -rv;
}

static int run(int (*cmd)(const char *, int, charset_t), const char *names) {
	int len = packet("", names);
	return cmd(pkt, len, CHARSET_ASCII);
}

static void host_write(const char *name, const char *contents, int len) {
	FILE *f = fopen(name, "wb");
	if (f == NULL || fwrite(contents, 1, len, f) != (size_t) len) {
		mu_assert_err(name, false);
	}
	if (f) {
		fclose(f);
	}
}

static void host_image(const char *name, int size) {
	FILE *f = fopen(name, "wb");
	mu_assert_err(name, f != NULL && ftruncate(fileno(f), size) == 0);
	fclose(f);
}

static void eq(const char *name, int is, int shouldbe) {
	if (is != shouldbe) {
		mu_info("Assert '%s' failed - is %d, should be %d\n", name, is, shouldbe);
		mu_numerr++;
	}
}

// start with an empty directory and drive 0 assigned to it
static void setup() {
	if (chdir(tmpdir) != 0 || system("rm -rf ./*") != 0) {
		mu_assert_err("clean", false);
	}
	drive_and_name_init(&lastdrv);
	cmd_init();
	eq("assign", assign("0:=fs:."), CBM_ERROR_OK);
}

static void done() {
	cmd_free();
}

// -----------------------------------------------------------------------
// functions without files

static void wildcards() {
	static const struct {
		const char *name;
		const char *pattern;
		bool normal;
		bool advanced;
	} t[] = {
		{ "abc", "abc", true, true },
		{ "abc", "abd", false, false },
		{ "abc", "ab", false, false },
		{ "ab", "abc", false, false },
		{ "abc", "*", true, true },
		{ "", "*", true, true },
		{ "", "", true, true },
		{ "abc", "a*", true, true },
		{ "abc", "b*", false, false },
		{ "abc", "a?c", true, true },
		{ "abc", "???", true, true },
		{ "abc", "????", false, false },
		{ "abc", "??", false, false },
		// CBM DOS ignores all behind the '*', advanced wildcards do not
		{ "abc", "a*x", true, false },
		{ "abc", "a*c", true, true },
		{ "abcbc", "a*bc", true, true },
	};
	for (unsigned int i = 0; i < sizeof(t)/sizeof(t[0]); i++) {
		char msg[100];
		sprintf(msg, "'%s' matches '%s'", t[i].name, t[i].pattern);
		eq(msg, compare_pattern(t[i].name, t[i].pattern, false) != 0, t[i].normal);
		strcat(msg, " (advanced)");
		eq(msg, compare_pattern(t[i].name, t[i].pattern, true) != 0, t[i].advanced);
	}
}

// options from the config file or console come from a buffer that is reused
static void xcmds() {

	char buf[20];

	setup();
	// more than the initial capacity
	for (int i = 0; i < 15; i++) {
		sprintf(buf, "iec:U=%d", i);
		xcmd_register(buf);
	}
	strcpy(buf, "garbage");

	eq("number of xcmds", xcmd_num_options(), 15);
	mu_assert_info_str_eq("first xcmd", xcmd_option(0), "iec:U=0");
	mu_assert_info_str_eq("last xcmd", xcmd_option(14), "iec:U=14");
	done();
}

static void options() {
	static const struct {
		const char *opts;
		int type;
		int reclen;
	} t[] = {
		{ "", FS_DIR_TYPE_UNKNOWN, 0 },
		{ "T=S", FS_DIR_TYPE_SEQ, 0 },
		{ "T=P", FS_DIR_TYPE_PRG, 0 },
		{ "t=u", FS_DIR_TYPE_USR, 0 },
		{ "T=L", FS_DIR_TYPE_REL, 0 },
		{ "T=L20", FS_DIR_TYPE_REL, 20 },
		{ "T=L65535", FS_DIR_TYPE_REL, 65535 },
		{ "T=L65536", FS_DIR_TYPE_REL, 0 },
		{ "T=L-1", FS_DIR_TYPE_REL, 0 },
		{ "T=S,T=P", FS_DIR_TYPE_PRG, 0 },
		// broken ones
		{ "T", FS_DIR_TYPE_UNKNOWN, 0 },
		{ "T=", FS_DIR_TYPE_UNKNOWN, 0 },
		{ "T=X", FS_DIR_TYPE_UNKNOWN, 0 },
		{ ",", FS_DIR_TYPE_UNKNOWN, 0 },
		{ "xyz", FS_DIR_TYPE_UNKNOWN, 0 },
	};
	for (unsigned int i = 0; i < sizeof(t)/sizeof(t[0]); i++) {
		// exact size, so reading behind the end is detected
		uint8_t *opts = (uint8_t*) strdup(t[i].opts);
		openpars_t pars;
		openpars_process_options(opts, &pars);
		eq(t[i].opts, pars.filetype, t[i].type);
		eq(t[i].opts, pars.recordlen, t[i].reclen);
		free(opts);
	}
}

static void check_packet(const char *command, const char *expected) {

	// as in the firmware
	uint8_t buf[100];
	nameinfo_t ninfo;
	nameinfo_init(&ninfo);
	strcpy((char*) buf, command);
	parse_filename(buf, strlen(command), sizeof(buf), &ninfo, PARSEHINT_COMMAND);
	int len = assemble_filename_packet(buf, &ninfo);

	// and as in the server
	char res[200];
	char *p = res;
	uint8_t *exact = malloc(len);
	memcpy(exact, buf, len);
	openpars_t pars;
	int num = MAX_NAMEINFO_FILES + 1;
	drive_and_name_t names[MAX_NAMEINFO_FILES + 1];
	eq(command, parse_filename_packet(exact, len, &pars, names, &num), CBM_ERROR_OK);
	for (int i = 0; i < num; i++) {
		switch (names[i].drive) {
		case NAMEINFO_UNUSED_DRIVE: p += sprintf(p, "-"); break;
		case NAMEINFO_LAST_DRIVE: p += sprintf(p, "L"); break;
		case NAMEINFO_UNDEF_DRIVE: p += sprintf(p, "<%s>", names[i].drivename); break;
		default: p += sprintf(p, "%d", names[i].drive); break;
		}
		p += sprintf(p, "(%s)", names[i].name);
	}
	mu_assert_info_str_eq(command, res, expected);

	// a truncated packet must never be read behind its end
	for (int l = 0; l < len; l++) {
		uint8_t *cut = malloc(l ? l : 1);
		memcpy(cut, buf, l);
		num = MAX_NAMEINFO_FILES + 1;
		parse_filename_packet(cut, l, &pars, names, &num);
		free(cut);
	}
	free(exact);
}

static void packets() {
	check_packet("S0:FILE", "0(FILE)");
	check_packet("S:FILE", "L(FILE)");
	check_packet("CD FILE", "-(FILE)");
	check_packet("S0:A,B", "0(A)-(B)");
	// a colon without a drive is the drive of the name before
	check_packet("S0:A,:B,1:C,:D", "0(A)0(B)1(C)1(D)");
	check_packet("R1:NEW=OLD", "1(NEW)1(OLD)");
	check_packet("C1:T=0:A,B,:C", "1(T)0(A)1(B)0(C)");
	check_packet("CD0:SUB/DEEP", "0(SUB/DEEP)");
	check_packet("CD FTP:HOST/FILE", "<FTP>(HOST/FILE)");
}

// -----------------------------------------------------------------------
// drives and channels

static void drives() {
	setup();
	mkdir("a", 0755);
	mkdir("b", 0755);
	host_write("a/fa", "in a", 4);
	host_write("b/fb", "in b", 4);

	eq("assign 1", assign("1:=fs:a"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read a", get_str("1:fa"), "in a");
	// again on the same drive
	eq("reassign", assign("1:=fs:b"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read b", get_str("1:fb"), "in b");
	mu_assert_info_str_eq("a is gone", get_str("1:fa"), "error 62");
	// does not exist
	mu_assert_info("missing", assign("2:=fs:nodir") != CBM_ERROR_OK);
	mu_assert_info("unknown provider", assign("2:=foo:bar") != CBM_ERROR_OK);
	mu_assert_info_str_eq("not assigned", get_str("2:fa"), "error 74");
	// relative to another drive
	eq("relative", assign("3:=0:a"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read relative", get_str("3:fa"), "in a");

	// change directory and drive while a file is open
	char buf[300];
	int len = 0;
	int flag = 0;
	eq("open", open_file(5, FS_OPEN_RD, "", "0:a/fa"), CBM_ERROR_OK);
	eq("cd", run(cmd_chdir, "0:b"), CBM_ERROR_OK);
	eq("reassign", assign("0:=fs:b"), CBM_ERROR_OK);
	eq("read", cmd_read(5, buf, &len, &flag, CHARSET_ASCII, &lastdrv), CBM_ERROR_OK);
	eq("read len", len, 4);
	eq("close", close_file(5), CBM_ERROR_OK);
	mu_assert_info_str_eq("new drive", get_str("0:fb"), "in b");
	done();
}

static void channels() {
	setup();
	host_write("f", "x", 1);
	int n = 0;
	while (n < 100 && open_file(n, FS_OPEN_RD, "", "0:f") == CBM_ERROR_OK) {
		n++;
	}
	mu_assert_info("table is limited", n > 0 && n < 100);
	eq("no channel", open_file(n, FS_OPEN_RD, "", "0:f"), CBM_ERROR_NO_CHANNEL);
	eq("free one", close_file(0), CBM_ERROR_OK);
	eq("closed twice", close_file(0), CBM_ERROR_FILE_NOT_OPEN);
	eq("reuse", open_file(0, FS_OPEN_RD, "", "0:f"), CBM_ERROR_OK);
	for (int i = 0; i < n; i++) {
		eq("close", close_file(i), CBM_ERROR_OK);
	}
	done();
}

static void listings() {
	setup();
	mkdir("a", 0755);
	mkdir("b", 0755);
	mkdir("b/sub", 0755);
	host_write("a/f1", "1", 1);
	host_write("b/f2", "2", 1);
	host_write("b/sub/f3", "3", 1);
	eq("assign 0", assign("0:=fs:a"), CBM_ERROR_OK);
	eq("assign 1", assign("1:=fs:b"), CBM_ERROR_OK);

	mu_assert_info_str_eq("single", list("0:f*"), "[0] f1 .");
	mu_assert_info_str_eq("path", list("1:sub/f*"), "[1] f3 .");
	mu_assert_info_str_eq("nothing found", list("1:x*"), "[1] .");
	// without a drive all drives are listed as a single program
	mu_assert_info_str_eq("all", list("f*"), "[0] f1 , {1} f2 .");
	// the firmware sends the last drive first
	mu_assert_info_str_eq("last is 1", list("1:f*|f*"), "[1] f2 , {0} f1 .");
	// patterns are only for their drive
	mu_assert_info_str_eq("own patterns", list("0:f*|1:s*"), "[0] f1 , {1} sub/ .");
	// a path that only exists on one of the drives
	mu_assert_info_str_eq("path on all", list("sub/f*"), "[1] f3 .");
	mu_assert_info_str_eq("missing path", list("nodir/*"), "error 62");
	mu_assert_info_str_eq("not assigned", list("5:*"), "error 74");
	done();
}

static void scratches() {
	setup();
	mkdir("a", 0755);
	mkdir("b", 0755);
	eq("assign 0", assign("0:=fs:a"), CBM_ERROR_OK);
	eq("assign 1", assign("1:=fs:b"), CBM_ERROR_OK);
	const char *files[] = { "a/a1", "a/b1", "b/a1", "b/b1", "b/b2" };
	for (int i = 0; i < 5; i++) {
		host_write(files[i], "x", 1);
	}
	eq("none", scratch("0:x*", 0), 0);
	eq("one drive", scratch("0:a*", 0), 1);
	mu_assert_info("other drive is kept", access("b/a1", F_OK) == 0);
	// further names without a drive are for all drives
	eq("both drives", scratch("0:x*|b*", 0), 3);
	mu_assert_info("only a1 left", access("a/b1", F_OK) && access("b/b1", F_OK) 
				&& access("b/b2", F_OK) && !access("b/a1", F_OK));
	eq("not assigned", scratch("7:a*", 0), -CBM_ERROR_DRIVE_NOT_READY);
	done();
}

// -----------------------------------------------------------------------
// file system provider

static void fs_files() {
	setup();
	eq("write", put_str("0:new", "hello"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("0:new"), "hello");
	eq("exists", put_str("0:new", "again"), CBM_ERROR_FILE_EXISTS);
	eq("overwrite", put(FS_OPEN_OW, "", "0:new", "abc", 3), CBM_ERROR_OK);
	eq("append", put(FS_OPEN_AP, "", "0:new", "def", 3), CBM_ERROR_OK);
	mu_assert_info_str_eq("read again", get_str("0:new"), "abcdef");
	mu_assert_info_str_eq("wildcard", get_str("0:n*"), "abcdef");
	mu_assert_info_str_eq("missing", get_str("0:nofile"), "error 62");
	mu_assert_info_str_eq("missing path", get_str("0:nodir/file"), "error 62");

	eq("rename", run(cmd_move, "0:other|0:new"), CBM_ERROR_OK);
	mu_assert_info_str_eq("old name", get_str("0:new"), "error 62");
	eq("rename missing", run(cmd_move, "0:x|0:nofile"), CBM_ERROR_FILE_NOT_FOUND);
	eq("second", put_str("0:second", "2nd"), CBM_ERROR_OK);
	eq("rename to existing", run(cmd_move, "0:second|0:other"), CBM_ERROR_FILE_EXISTS);

	eq("copy", run(cmd_copy, "0:both|0:other|0:second"), CBM_ERROR_OK);
	mu_assert_info_str_eq("merged", get_str("0:both"), "abcdef2nd");
	// no target is left when a source is missing
	eq("copy missing", run(cmd_copy, "0:target|0:other|0:nofile"), CBM_ERROR_FILE_NOT_FOUND);
	mu_assert_info("no target", access("target", F_OK) != 0);
	eq("copy to existing", run(cmd_copy, "0:both|0:other"), CBM_ERROR_FILE_EXISTS);
	done();
}

static void fs_dirs() {
	setup();
	eq("mkdir", run(cmd_mkdir, "0:sub"), CBM_ERROR_OK);
	eq("mkdir again", run(cmd_mkdir, "0:sub"), CBM_ERROR_FILE_EXISTS);
	eq("mkdir path", run(cmd_mkdir, "0:sub/deep"), CBM_ERROR_OK);
	eq("mkdir two", run(cmd_mkdir, "0:x|y"), CBM_ERROR_OK);
	mu_assert_info("second is there", access("y", F_OK) == 0);
	eq("mkdir in missing", run(cmd_mkdir, "0:nodir/deep"), CBM_ERROR_FILE_NOT_FOUND);
	eq("write", put_str("0:sub/deep/file", "deep"), CBM_ERROR_OK);

	eq("cd", run(cmd_chdir, "0:sub/deep"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("0:file"), "deep");
	eq("cd ..", run(cmd_chdir, "0:.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("read deep", get_str("0:deep/file"), "deep");
	eq("cd to file", run(cmd_chdir, "0:deep/file") != CBM_ERROR_OK, 1);
	eq("cd missing", run(cmd_chdir, "0:nodir") != CBM_ERROR_OK, 1);
	mu_assert_info_str_eq("still there", get_str("0:deep/file"), "deep");
	eq("cd .. beyond", run(cmd_chdir, "0:../../.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("at assigned", get_str("0:sub/deep/file"), "deep");

	eq("rmdir not empty", scratch("0:sub/deep", 1), 0);
	mu_assert_info("kept", access("sub/deep/file", F_OK) == 0);
	eq("scratch", scratch("0:sub/deep/file", 0), 1);
	eq("rmdir", scratch("0:sub/deep", 1), 1);
	mu_assert_info("gone", access("sub/deep", F_OK) != 0);
	eq("rmdir on file", put_str("0:f", "x"), CBM_ERROR_OK);
	eq("rmdir on file", scratch("0:f", 1), 0);
	mu_assert_info("file kept", access("f", F_OK) == 0);
	done();
}

static void fs_limits() {
	setup();
	mkdir("root", 0755);
	mkdir("rootx", 0755);
	mkdir("root/sub", 0755);
	host_write("secret", "secret", 6);
	host_write("rootx/secret", "secret", 6);
	host_write("root/ok", "ok", 2);
	mu_assert_info("symlinks", !symlink("../secret", "root/link") && !symlink("..", "root/dirlink")
			&& !symlink("ok", "root/inside") && !symlink("../new", "root/dangling"));
	eq("assign", assign("1:=fs:root"), CBM_ERROR_OK);

	// without a limit symlinks are ok
	mu_assert_info_str_eq("open", get_str("1:link"), "secret");

	eq("limit", cmd_set_limit("root"), CBM_ERROR_OK);
	mu_assert_info_str_eq("inside", get_str("1:ok"), "ok");
	mu_assert_info_str_eq("link inside", get_str("1:inside"), "ok");
	mu_assert_info("link", get("", "1:link") != CBM_ERROR_OK);
	mu_assert_info("directory link", get("", "1:dirlink/secret") != CBM_ERROR_OK);
	mu_assert_info("path", get("", "1:../secret") != CBM_ERROR_OK);
	// starts with the same characters
	mu_assert_info("similar path", get("", "1:../rootx/secret") != CBM_ERROR_OK);
	mu_assert_info("cd", run(cmd_chdir, "1:dirlink") != CBM_ERROR_OK);
	mu_assert_info("write", put_str("1:../new", "x") != CBM_ERROR_OK);
	mu_assert_info("overwrite", put(FS_OPEN_OW, "", "1:link", "x", 1) != CBM_ERROR_OK);
	mu_assert_info("dangling link", put(FS_OPEN_OW, "", "1:dangling", "x", 1) != CBM_ERROR_OK);
	mu_assert_info("mkdir", run(cmd_mkdir, "1:../newdir") != CBM_ERROR_OK);
	mu_assert_info("rename", run(cmd_move, "1:../new|1:ok") != CBM_ERROR_OK);
	mu_assert_info("assign", assign("2:=fs:.") != CBM_ERROR_OK);
	mu_assert_info("nothing changed", access("new", F_OK) && access("newdir", F_OK)
			&& !access("root/ok", F_OK));
	eq("scratch", scratch("1:../secret", 0) > 0, 0);
	mu_assert_info("secret is kept", !access("secret", F_OK));
	cmd_set_limit(NULL);
	done();
}

// -----------------------------------------------------------------------
// disk images

static void images() {
	static const struct {
		const char *name;
		int size;
		int free;
	} t[] = {
		{ "disk.d64", 174848, 664 },
		{ "disk.d71", 349696, 664 },	// only the first side is used
		{ "disk.d80", 533248, 2052 },
		{ "disk.d81", 819200, 3160 },
		{ "disk.d82", 1066496, 4133 },
	};
	static char contents[200000];
	for (unsigned int i = 0; i < sizeof(contents); i++) {
		contents[i] = (i * 7) ^ (i >> 8);
	}

	for (unsigned int i = 0; i < sizeof(t)/sizeof(t[0]); i++) {
		const char *img = t[i].name;
		char param[100];

		setup();
		host_image(img, t[i].size);
		sprintf(param, "1:=fs:%s", img);
		eq(img, assign(param), CBM_ERROR_OK);
		// the ID is cut to two characters
		eq(img, run(cmd_format, "1:title|idx"), CBM_ERROR_OK);
		mu_assert_info_str_eq(img, list("1:"), "[1] .");
		eq(img, free_blocks, t[i].free);

		// sizes around the 254 byte blocks
		static const int sizes[] = { 1, 253, 254, 255, 508, 509, 20000 };
		int used = 0;
		for (unsigned int j = 0; j < sizeof(sizes)/sizeof(sizes[0]); j++) {
			char name[20];
			sprintf(name, "1:f%d", sizes[j]);
			eq(name, put(FS_OPEN_WR, "T=P", name, contents, sizes[j]), CBM_ERROR_OK);
			eq(name, get("", name), CBM_ERROR_OK);
			eq(name, datalen, sizes[j]);
			mu_assert_info(name, !memcmp(data, contents, sizes[j]));
			used += (sizes[j] + 253) / 254;
		}
		list("1:");
		eq(img, free_blocks, t[i].free - used);

		// copy into the image, out of it, and within
		host_write("file", contents, 5000);
		eq("copy in", run(cmd_copy, "1:in|0:file"), CBM_ERROR_OK);
		eq("copy within", run(cmd_copy, "1:in2|1:in"), CBM_ERROR_OK);
		eq("copy out", run(cmd_copy, "0:out|1:in2"), CBM_ERROR_OK);
		eq("read out", get("", "0:out"), CBM_ERROR_OK);
		eq("len", datalen, 5000);
		mu_assert_info("same", !memcmp(data, contents, 5000));

		eq("rename", run(cmd_move, "1:renamed|1:in"), CBM_ERROR_OK);
		eq("exists", put_str("1:renamed", "x"), CBM_ERROR_FILE_EXISTS);
		eq("wrong type", get("T=S", "1:renamed"), CBM_ERROR_FILE_TYPE_MISMATCH);
		eq("no directories", run(cmd_mkdir, "1:sub"), CBM_ERROR_DIR_NOT_SUPPORTED);

		// all blocks are free again
		eq("scratch", scratch("1:*", 0), 9);
		mu_assert_info_str_eq(img, list("1:"), "[1] .");
		eq(img, free_blocks, t[i].free);

		if (i == 0) {
			// fill it up
			eq("disk full", put(FS_OPEN_WR, "", "1:big", contents, sizeof(contents)), 
							CBM_ERROR_DISK_FULL);
			list("1:");
			eq("nothing left", free_blocks, 0);
			eq("still full", put_str("1:more", "x"), CBM_ERROR_DISK_FULL);
			eq("read big", get("", "1:big"), CBM_ERROR_OK);
			mu_assert_info("part of it", datalen > 160000 && !memcmp(data, contents, datalen));
		}
		done();
	}
}

static int block(int cmd, int track, int sector) {
	char out[10];
	int outlen = 0;
	char par[] = { 1, cmd, track, 0, sector, 0, 0 };
	return cmd_block(FSFD_CMD, par, sizeof(par), out, &outlen);
}

static int host_byte(const char *name, long pos) {
	int c = -1;
	FILE *f = fopen(name, "rb");
	if (f) {
		fseek(f, pos, SEEK_SET);
		c = fgetc(f);
		fclose(f);
	}
	return c;
}

// The BAM of the second side of a D71 is split. The block count is in 18/0, the bitmap in 53/0
static void image_d71() {
	const int bam1 = 357 * 256;
	const int bam2 = (683 + 357) * 256;
	setup();
	host_image("disk.d71", 349696);
	eq("assign", assign("1:=fs:disk.d71"), CBM_ERROR_OK);
	eq("format", run(cmd_format, "1:title|id"), CBM_ERROR_OK);

	eq("allocate", block(FS_BLOCK_BA, 40, 0), CBM_ERROR_OK);
	eq("allocate again", block(FS_BLOCK_BA, 40, 0), CBM_ERROR_NO_BLOCK);
	eq("unassign", assign("1:=fs:."), CBM_ERROR_OK);
	eq("count", host_byte("disk.d71", bam1 + 221 + 4), 20);
	eq("bitmap", host_byte("disk.d71", bam2 + 3 * 4), 0xfe);
	eq("behind bitmap", host_byte("disk.d71", bam2 + 221 + 4), 0);

	eq("assign", assign("1:=fs:disk.d71"), CBM_ERROR_OK);
	eq("free", block(FS_BLOCK_BF, 40, 0), CBM_ERROR_OK);
	eq("unassign", assign("1:=fs:."), CBM_ERROR_OK);
	eq("count", host_byte("disk.d71", bam1 + 221 + 4), 21);
	eq("bitmap", host_byte("disk.d71", bam2 + 3 * 4), 0xff);
	eq("behind bitmap", host_byte("disk.d71", bam2 + 221 + 4), 0);
	done();
}

static void image_paths() {
	setup();
	mkdir("sub", 0755);
	host_image("sub/disk.d64", 174848);
	eq("assign", assign("1:=fs:sub/disk.d64"), CBM_ERROR_OK);
	eq("format", run(cmd_format, "1:title|id"), CBM_ERROR_OK);

	eq("write", put_str("0:sub/disk/file", "in image"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("1:file"), "in image");
	eq("cd", run(cmd_chdir, "0:sub/disk"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("0:file"), "in image");
	eq("cd ..", run(cmd_chdir, "0:.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("list", list("0:d*"), "[0] disk/ .");
	// not above the assigned image
	eq("cd ..", run(cmd_chdir, "1:..") == CBM_ERROR_OK, 1);
	mu_assert_info_str_eq("read", get_str("1:file"), "in image");
	done();
}

// -----------------------------------------------------------------------
// data and structure of files in disk images

static const struct {
	const char *type;
	int size;
	int free;
} formats[] = {
	{ "d64", 174848, 664 }, { "d71", 349696, 664 }, { "d80", 533248, 2052 }, 
	{ "d81", 819200, 3160 }, { "d82", 1066496, 4133 }
};

static char pattern[1024*1024];

// different in each block and for each seed
static const char *fill(int seed, int len) {
	unsigned int v = seed * 7919 + 1;
	for (int i = 0; i < len; i++) {
		v = v * 1103515245 + 12345;
		pattern[i] = v >> 16;
	}
	return pattern;
}

static int put_fill(int cmd, const char *name, int seed, int len) {
	return put(cmd, "", name, fill(seed, len), len);
}

static void check_fill(const char *name, int seed, int len) {
	eq(name, get("", name), CBM_ERROR_OK);
	eq("length", datalen, len);
	fill(seed, len);
	eq("contents", datalen == len && memcmp(data, pattern, len) == 0, 1);
}

static int blocks_free(const char *drive) {
	list(drive);
	return free_blocks;
}

static void new_image(int drive, const char *name, int size) {
	char cmd[100];
	host_image(name, size);
	sprintf(cmd, "%d:=fs:%s", drive, name);
	eq(cmd, assign(cmd), CBM_ERROR_OK);
	sprintf(cmd, "%d:title|id", drive);
	eq("format", run(cmd_format, cmd), CBM_ERROR_OK);
}

static void image_files() {
	static const int sizes[] = { 1, 253, 254, 255, 508, 509, 5000 };

	for (unsigned int f = 0; f < sizeof(formats)/sizeof(formats[0]); f++) {
		char name[20];
		mu_info("%s\n", formats[f].type);
		setup();
		sprintf(name, "disk.%s", formats[f].type);
		new_image(1, name, formats[f].size);
		eq("free", blocks_free("1:"), formats[f].free);
		eq("other", put_fill(FS_OPEN_WR, "1:other", 99, 3000), CBM_ERROR_OK);

		int free = blocks_free("1:");
		for (int i = 0; i < 7; i++) {
			for (int j = 0; j < 7; j++) {
				int len = sizes[i] + sizes[j];
				// append
				eq("write", put_fill(FS_OPEN_WR, "1:a", 1, sizes[i]), CBM_ERROR_OK);
				fill(1, len);
				eq("append", put(FS_OPEN_AP, "", "1:a", pattern + sizes[i], sizes[j]), 
								CBM_ERROR_OK);
				check_fill("1:a", 1, len);
				eq("blocks", free - blocks_free("1:"), (len + 253) / 254);
				// overwrite
				eq("overwrite", put_fill(FS_OPEN_OW, "1:a", 2, sizes[j]), CBM_ERROR_OK);
				check_fill("1:a", 2, sizes[j]);
				eq("blocks", free - blocks_free("1:"), (sizes[j] + 253) / 254);
				eq("scratch", scratch("1:a", 0), 1);
				eq("all blocks are free", blocks_free("1:"), free);
			}
		}
		// use every single block, which must not change the other file
		eq("fill", put_fill(FS_OPEN_WR, "1:big", 3, free * 254), CBM_ERROR_DISK_FULL);
		eq("free", blocks_free("1:"), 0);
		check_fill("1:big", 3, free * 254);
		check_fill("1:other", 99, 3000);
		// overwrite without enough space keeps the file
		eq("no space", put_fill(FS_OPEN_OW, "1:other", 5, 3000), CBM_ERROR_DISK_FULL);
		check_fill("1:other", 99, 3000);
		eq("scratch", scratch("1:big", 0), 1);
		eq("free", blocks_free("1:"), free);
		// too long, what fits is still there
		eq("too long", put_fill(FS_OPEN_WR, "1:big", 3, free * 254 + 1), CBM_ERROR_DISK_FULL);
		check_fill("1:big", 3, free * 254);
		eq("overwrite", put_fill(FS_OPEN_OW, "1:other", 5, 3000), CBM_ERROR_DISK_FULL);
		check_fill("1:other", 99, 3000);
		eq("scratch", scratch("1:*", 0), 2);
		eq("free", blocks_free("1:"), formats[f].free);
		done();
	}
}

static void image_names() {
	setup();
	new_image(1, "disk.d64", 174848);
	eq("a", put_str("1:a", "aaa"), CBM_ERROR_OK);
	eq("c", put_str("1:c", "ccc"), CBM_ERROR_OK);

	// a file with a "/" is not the file with the name before the "/"
	eq("scratch", scratch("1:a/b", 0), 0);
	eq("read", get("", "1:a/b"), CBM_ERROR_FILE_NOT_FOUND);
	eq("overwrite", put(FS_OPEN_OW, "", "1:a/b", "ab", 2), CBM_ERROR_OK);
	mu_assert_info_str_eq("a", get_str("1:a"), "aaa");
	mu_assert_info_str_eq("a/b", get_str("1:a/b"), "ab");
	eq("scratch", scratch("1:a/b", 0), 1);

	// a name is only there once
	eq("rename", run(cmd_move, "1:c|1:a"), CBM_ERROR_FILE_EXISTS);
	eq("rename", run(cmd_move, "1:x*|1:a") != CBM_ERROR_OK, 1);
	eq("rename", run(cmd_move, "1:d|1:a"), CBM_ERROR_OK);
	mu_assert_info_str_eq("list", list("1:"), "[1] d c .");

	// a wrong type must not change the file
	eq("type", put(FS_OPEN_OW, "T=S", "1:c", "x", 1), CBM_ERROR_FILE_TYPE_MISMATCH);
	eq("type", put(FS_OPEN_AP, "T=S", "1:c", "x", 1), CBM_ERROR_FILE_TYPE_MISMATCH);
	mu_assert_info_str_eq("c", get_str("1:c"), "ccc");
	done();
}

// change the disk while a file is open for writing
static void image_open_files() {
	static const int modes[] = { FS_OPEN_WR, FS_OPEN_OW, FS_OPEN_AP };
	for (int i = 0; i < 3; i++) {
		setup();
		new_image(1, "disk.d64", 174848);
		if (modes[i] != FS_OPEN_WR) {
			eq("write", put_fill(FS_OPEN_WR, "1:a", 1, 1000), CBM_ERROR_OK);
		}
		eq("open", open_file(CHAN + 1, modes[i], "", "1:a"), CBM_ERROR_OK);
		fill(2, 600);
		for (int j = 0; j < 600; j += 200) {
			eq("write", cmd_write(CHAN + 1, FS_WRITE, pattern + j, 200), CBM_ERROR_OK);
		}
		eq("read", get("", "1:a"), CBM_ERROR_WRITE_FILE_OPEN);
		eq("write", put_str("1:a", "x") != CBM_ERROR_OK, 1);
		eq("append", put(FS_OPEN_AP, "", "1:a", "x", 1), CBM_ERROR_WRITE_FILE_OPEN);

		eq("scratch", scratch("1:a", 0), 1);
		eq("free", blocks_free("1:"), 664);
		eq("other file", put_fill(FS_OPEN_WR, "1:b", 3, 5000), CBM_ERROR_OK);
		eq("write", cmd_write(CHAN + 1, FS_WRITE, pattern, 200), CBM_ERROR_FILE_NOT_OPEN);
		close_file(CHAN + 1);
		check_fill("1:b", 3, 5000);
		mu_assert_info_str_eq("list", list("1:"), "[1] b .");
		eq("scratch", scratch("1:b", 0), 1);
		eq("free", blocks_free("1:"), 664);

		// rename and format
		eq("open", open_file(CHAN + 1, FS_OPEN_WR, "", "1:a"), CBM_ERROR_OK);
		eq("write", cmd_write(CHAN + 1, FS_WRITE, "abc", 3), CBM_ERROR_OK);
		eq("rename", run(cmd_move, "1:c|1:a"), CBM_ERROR_OK);
		eq("close", close_file(CHAN + 1), CBM_ERROR_OK);
		mu_assert_info_str_eq("list", list("1:"), "[1] c .");
		mu_assert_info_str_eq("read", get_str("1:c"), "abc");
		eq("open", open_file(CHAN + 1, FS_OPEN_WR, "", "1:a"), CBM_ERROR_OK);
		eq("format", run(cmd_format, "1:new|xx"), CBM_ERROR_OK);
		eq("write", cmd_write(CHAN + 1, FS_WRITE, "abc", 3), CBM_ERROR_FILE_NOT_OPEN);
		close_file(CHAN + 1);
		mu_assert_info_str_eq("list", list("1:"), "[1] .");
		eq("free", free_blocks, 664);
		done();
	}
}

static int position(int recno) {
	char buf[2] = { recno & 0xff, recno >> 8 };
	return cmd_position(CHAN + 1, buf, 2);
}

static int write_record(int recno, int reclen) {
	position(recno);
	fill(recno, reclen);
	// never an empty record
	pattern[0] |= 1;
	return cmd_write(CHAN + 1, FS_WRITE, pattern, reclen);
}

static void check_record(int recno, int reclen) {
	char buf[300];
	int pos = 0;
	eq("position", position(recno), CBM_ERROR_OK);
	while (pos < reclen) {
		int len = 0;
		int readflag = 0;
		int rv = cmd_read(CHAN + 1, buf + pos, &len, &readflag, CHARSET_ASCII, &lastdrv);
		if (rv != CBM_ERROR_OK || len == 0) {
			eq("read record", rv, CBM_ERROR_OK);
			return;
		}
		pos += len;
		if (pos + 256 > (int) sizeof(buf)) {
			break;
		}
	}
	fill(recno, reclen);
	pattern[0] |= 1;
	int n = pos < reclen ? pos : reclen;
	if (memcmp(buf, pattern, n) != 0) {
		eq("record", recno, -1);
	}
}

static void image_rel() {
	static const int reclens[] = { 1, 20, 127, 254 };
	// the last ones are in the second to fourth side sector group, where possible
	static const int blocks[] = { 1, 119, 120, 121, 122, 400, 720, 721, 1441, 2500 };

	for (unsigned int f = 0; f < sizeof(formats)/sizeof(formats[0]); f++) {
	    for (int r = 0; r < 4; r++) {
		// all: first expand step by step, then in a single step
		for (int single = 0; single < 2; single++) {
			char name[20];
			char opts[20];
			int reclen = reclens[r];
			sprintf(name, "disk.%s", formats[f].type);
			sprintf(opts, "T=L%d", reclen);
			mu_info("%s %s\n", name, opts);
			setup();
			new_image(1, name, formats[f].size);
			eq("other", put_fill(FS_OPEN_WR, "1:other", 99, 3000), CBM_ERROR_OK);
			int free = blocks_free("1:");
			eq("open", open_file(CHAN + 1, FS_OPEN_RW, opts, "1:rel"), CBM_ERROR_OPEN_REL);

			int last = -1;
			for (int i = single ? 9 : 0; i >= 0 && i < 10; i += single ? -1 : 1) {
				int rec = blocks[i] * 254 / reclen - 1;
				if (rec > 65535) {
					continue;
				}
				int before = blocks_free("1:");
				int rv = write_record(rec, reclen);
				if (rv == CBM_ERROR_TOO_LARGE) {
					// must not change anything
					eq("blocks", blocks_free("1:"), before);
					eq("fits", blocks[i] >= 640, 1);
				} else {
					eq("write", rv, CBM_ERROR_OK);
					if (rec > last) {
						last = rec;
					}
				}
			}
			for (int i = 0; i < 10; i++) {
				int rec = blocks[i] * 254 / reclen - 1;
				if (rec <= last) {
					check_record(rec, reclen);
				}
			}
			eq("behind the end", position(65535), CBM_ERROR_RECORD_NOT_PRESENT);
			eq("close", close_file(CHAN + 1), CBM_ERROR_OK);
			// and again after open
			eq("open", open_file(CHAN + 1, FS_OPEN_RW, "T=L", "1:rel"), CBM_ERROR_OPEN_REL);
			check_record(last, reclen);
			close_file(CHAN + 1);
			check_fill("1:other", 99, 3000);
			// not as a normal file
			eq("append", put(FS_OPEN_AP, "", "1:rel", "x", 1), CBM_ERROR_FILE_TYPE_MISMATCH);
			eq("overwrite", put(FS_OPEN_OW, "", "1:rel", "x", 1), CBM_ERROR_FILE_TYPE_MISMATCH);
			eq("scratch", scratch("1:rel", 0), 1);
			eq("free", blocks_free("1:"), free);
			done();
		}
	    }
	}
}

// -----------------------------------------------------------------------
// disk images in disk images

static void nested_image(const char *outer, int outersize, const char *inner, int innersize) {
	char name[100];
	char path[100];
	mu_info("%s in %s\n", inner, outer);

	setup();
	new_image(1, outer, outersize);
	// the image is not in consecutive blocks
	eq("x", put_fill(FS_OPEN_WR, "1:x", 10, 2000), CBM_ERROR_OK);
	eq("y", put_fill(FS_OPEN_WR, "1:y", 11, 2000), CBM_ERROR_OK);
	eq("scratch", scratch("1:x", 0), 1);
	memset(pattern, 0, innersize);
	sprintf(name, "1:%s", inner);
	eq("inner", put(FS_OPEN_WR, "", name, pattern, innersize), CBM_ERROR_OK);
	int outerfree = blocks_free("1:");

	// The same on a plain image and on the one in the image
	sprintf(name, "plain.%s", inner + strlen(inner) - 3);
	new_image(3, name, innersize);
	sprintf(path, "2:=fs:%s/%s", outer, inner);
	eq("assign", assign(path), CBM_ERROR_OK);
	eq("format", run(cmd_format, "2:title|id"), CBM_ERROR_OK);

	for (int d = 2; d < 4; d++) {
		char n[4][10];
		for (int i = 0; i < 4; i++) {
			sprintf(n[i], "%d:%c", d, 'a' + i);
		}
		eq("write", put_fill(FS_OPEN_WR, n[0], 1, 10000), CBM_ERROR_OK);
		eq("write", put_fill(FS_OPEN_WR, n[1], 2, 20000), CBM_ERROR_OK);
		eq("scratch", scratch(n[0], 0), 1);
		eq("write", put_fill(FS_OPEN_WR, n[2], 3, 30000), CBM_ERROR_OK);
		eq("overwrite", put_fill(FS_OPEN_OW, n[1], 4, 500), CBM_ERROR_OK);
		fill(4, 1000);
		eq("append", put(FS_OPEN_AP, "", n[1], pattern + 500, 500), CBM_ERROR_OK);
		eq("rel", open_file(CHAN + 1, FS_OPEN_RW, "T=L100", n[3]), CBM_ERROR_OPEN_REL);
		eq("record", write_record(400, 100), CBM_ERROR_OK);
		check_record(400, 100);
		eq("close", close_file(CHAN + 1), CBM_ERROR_OK);
		check_fill(n[1], 4, 1000);
		check_fill(n[2], 3, 30000);
		eq("copy", run(cmd_copy, d == 2 ? "2:e|2:c" : "3:e|3:c"), CBM_ERROR_OK);
	}
	eq("free", blocks_free("2:"), blocks_free("3:"));

	// must not be formatted away while it is in use. Images are directories, so there is no scratch 
	sprintf(name, "1:%s", inner);
	eq("scratch", scratch(name, 0), 0);
	eq("in use", run(cmd_format, "1:new|xx"), CBM_ERROR_NO_PERMISSION);
	check_fill("2:c", 3, 30000);

	// outer image is not changed
	check_fill("1:y", 11, 2000);
	eq("free", blocks_free("1:"), outerfree);

	// and again after it has been closed
	eq("unassign", assign("2:=fs:."), CBM_ERROR_OK);
	eq("unassign", assign("3:=fs:."), CBM_ERROR_OK);
	sprintf(path, "2:=fs:%s/%s", outer, inner);
	eq("assign", assign(path), CBM_ERROR_OK);
	check_fill("2:e", 3, 30000);
	eq("unassign", assign("2:=fs:."), CBM_ERROR_OK);

	eq("format", run(cmd_format, "1:new|xx"), CBM_ERROR_OK);
	mu_assert_info_str_eq("list", list("1:"), "[1] .");
	done();
}

static void nested() {
	nested_image("outer.d80", 533248, "in.d64", 174848);
	nested_image("outer.d81", 819200, "in.d64", 174848);
	nested_image("outer.d82", 1066496, "in.d64", 174848);
	nested_image("outer.d82", 1066496, "in.d71", 349696);
	nested_image("outer.d82", 1066496, "in.d80", 533248);
	nested_image("outer.d82", 1066496, "in.d81", 819200);

	// three levels, each in its own drive
	setup();
	new_image(1, "o.d82", 1066496);
	memset(pattern, 0, sizeof(pattern));
	eq("middle", put(FS_OPEN_WR, "", "1:m.d81", pattern, 819200), CBM_ERROR_OK);
	eq("assign", assign("2:=fs:o.d82/m.d81"), CBM_ERROR_OK);
	eq("format", run(cmd_format, "2:middle|id"), CBM_ERROR_OK);
	memset(pattern, 0, sizeof(pattern));
	eq("inner", put(FS_OPEN_WR, "", "2:i.d64", pattern, 174848), CBM_ERROR_OK);
	eq("assign", assign("3:=fs:o.d82/m.d81/i.d64"), CBM_ERROR_OK);
	eq("format", run(cmd_format, "3:inner|id"), CBM_ERROR_OK);
	eq("write", put_str("3:file", "inner file"), CBM_ERROR_OK);
	mu_assert_info_str_eq("outer", list("1:"), "[1] m/ .");
	mu_assert_info_str_eq("middle", list("2:"), "[2] i/ .");
	mu_assert_info_str_eq("inner", list("3:"), "[3] file .");
	mu_assert_info_str_eq("path", get_str("0:o.d82/m.d81/i.d64/file"), "inner file");
	mu_assert_info_str_eq("path", get_str("1:m/i/file"), "inner file");
	eq("no such image", assign("4:=fs:o.d82/m.d81/x.d64") != CBM_ERROR_OK, 1);
	eq("write by path", put_str("1:m/i/new", "new file"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("3:new"), "new file");
	done();

	// with a read only file all of the images can only be read
	if (geteuid() != 0) {
		chmod("o.d82", 0444);
		drive_and_name_init(&lastdrv);
		cmd_init();
		eq("assign", assign("3:=fs:o.d82/m.d81/i.d64"), CBM_ERROR_OK);
		mu_assert_info_str_eq("read", get_str("3:file"), "inner file");
		eq("write", put_str("3:x", "x"), CBM_ERROR_WRITE_PROTECT);
		eq("scratch", scratch("3:file", 0) == 1, 0);
		mu_assert_info_str_eq("read", get_str("3:file"), "inner file");
		done();
	}
}

// -----------------------------------------------------------------------
// files with a type in the header or name

static void typed_files() {
	setup();
	static const char p00[] = "C64File\0PROGRAM\0\0\0\0\0\0\0\0\0\0\0p00 data";
	host_write("ok.p00", p00, 26 + 8);
	host_write("short.p00", p00, 12);
	host_write("empty.p00", p00, 0);
	host_write("damaged.p00", "C64Fxle\0PROGRAM\0\0\0\0\0\0\0\0\0\0\0p00 data", 26 + 8);
	host_write("typed,s", "seq data", 8);

	mu_assert_info_str_eq("P00", get_str("0:program"), "p00 data");
	eq("P00 is PRG", get("T=P", "0:program"), CBM_ERROR_OK);
	eq("P00 is not SEQ", get("T=S", "0:program"), CBM_ERROR_FILE_TYPE_MISMATCH);
	mu_assert_info_str_eq("damaged P00 is a normal file", get_str("0:damaged.p00"), 
				"C64Fxle");
	eq("damaged length", datalen, 26 + 8);
	eq("short", get("", "0:short.p00"), CBM_ERROR_OK);
	eq("short length", datalen, 12);
	eq("empty", get("", "0:empty.p00"), CBM_ERROR_OK);
	eq("empty length", datalen, 0);

	mu_assert_info_str_eq("typed", get_str("0:typed"), "seq data");
	eq("typed is SEQ", get("T=S", "0:typed"), CBM_ERROR_OK);
	eq("typed is not PRG", get("T=P", "0:typed"), CBM_ERROR_FILE_TYPE_MISMATCH);
	done();
}

// -----------------------------------------------------------------------
// ZIP files

static char zip[2*1024*1024];
static int ziplen;
static char zipdir[4096];
static int zipdirlen;
static int zipnum;

static char *put16(char *p, int v) {
	*p++ = v;
	*p++ = v >> 8;
	return p;
}

static char *put32(char *p, unsigned int v) {
	return put16(put16(p, v & 0xffff), v >> 16);
}

static void zip_start(const char *prefix) {
	strcpy(zip, prefix);
	ziplen = strlen(prefix);
	zipdirlen = 0;
	zipnum = 0;
}

static void zip_add(const char *name, const char *contents, int len, bool deflated, int flags) {

	static char packed[1024*1024 + 1000];
	int packedlen = len;
	unsigned int crc = crc32(0, (const Bytef*) contents, len);
	int offset = ziplen;

	if (deflated) {
		z_stream z;
		memset(&z, 0, sizeof(z));
		deflateInit2(&z, 9, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
		z.next_in = (Bytef*) contents;
		z.avail_in = len;
		z.next_out = (Bytef*) packed;
		z.avail_out = sizeof(packed);
		eq("deflate", deflate(&z, Z_FINISH), Z_STREAM_END);
		packedlen = z.total_out;
		deflateEnd(&z);
	} else {
		memcpy(packed, contents, len);
	}

	for (int central = 0; central < 2; central++) {
		char *start = central ? zipdir + zipdirlen : zip + ziplen;
		char *p = put32(start, central ? 0x02014b50 : 0x04034b50);
		if (central) {
			p = put16(p, 20);
		}
		p = put16(p, 20);
		p = put16(p, flags);
		p = put16(p, deflated ? 8 : 0);
		p = put16(p, 0x6000);			// 12:00:00
		p = put16(p, (6 << 9) | (4 << 5) | 1);	// 1986-04-01
		p = put32(p, crc);
		p = put32(p, packedlen);
		p = put32(p, len);
		p = put16(p, strlen(name));
		p = put16(p, 0);
		if (central) {
			p = put16(p, 0);
			p = put16(p, 0);
			p = put16(p, 0);
			p = put32(p, 0);
			p = put32(p, offset);
		}
		strcpy(p, name);
		p += strlen(name);
		if (central) {
			zipdirlen += p - start;
		} else {
			memcpy(p, packed, packedlen);
			ziplen += p - start + packedlen;
		}
	}
	zipnum++;
}

static void zip_str(const char *name, const char *contents) {
	zip_add(name, contents, strlen(contents), true, 0);
}

static void zip_end(const char *file, const char *comment, int prefix) {
	int offset = ziplen;
	memcpy(zip + ziplen, zipdir, zipdirlen);
	char *p = put32(zip + ziplen + zipdirlen, 0x06054b50);
	p = put32(p, 0);
	p = put16(p, zipnum);
	p = put16(p, zipnum);
	p = put32(p, zipdirlen);
	p = put32(p, offset - prefix);
	p = put16(p, strlen(comment));
	strcpy(p, comment);
	ziplen = p + strlen(comment) - zip;
	host_write(file, zip, ziplen);
}

static void zip_example(const char *file) {
	zip_start("");
	zip_str("one", "first");
	zip_add("stored", "not packed", 10, false, 0);
	zip_str("sub/two", "second");
	zip_str("sub/deep/three", "third");
	zip_str("dir/", "");
	zip_str("empty", "");
	zip_str("seq,s", "seq data");
	zip_end(file, "a comment", 0);
}

static void zip_files() {
	setup();
	zip_example("arc.zip");
	host_write("other.zip", "no zip file", 11);
	host_write("empty.zip", "", 0);

	mu_assert_info_str_eq("is a directory", list("0:arc"), "[0] arc/ .");
	mu_assert_info_str_eq("not a ZIP file", get_str("0:other.zip"), "no zip file");
	mu_assert_info_str_eq("list empty file", list("0:empty.zip"), "[0] empty.zip .");

	mu_assert_info_str_eq("list", list("0:arc/"), "[0] one stored sub/ dir/ empty seq .");
	eq("no blocks free", free_blocks, 0);
	mu_assert_info_str_eq("list sub", list("0:arc/sub/"), "[0] two deep/ .");
	mu_assert_info_str_eq("list pattern", list("0:arc.zip/s*"), "[0] stored sub/ seq .");
	mu_assert_info_str_eq("list empty", list("0:arc/dir/"), "[0] .");

	mu_assert_info_str_eq("read", get_str("0:arc/one"), "first");
	mu_assert_info_str_eq("read full name", get_str("0:arc.zip/one"), "first");
	mu_assert_info_str_eq("read stored", get_str("0:arc/stored"), "not packed");
	mu_assert_info_str_eq("read deep", get_str("0:arc/sub/deep/three"), "third");
	mu_assert_info_str_eq("read wildcard", get_str("0:a*/su*/t*"), "second");
	eq("read empty", get("", "0:arc/empty"), CBM_ERROR_OK);
	eq("length empty", datalen, 0);
	eq("type", get("T=S", "0:arc/seq"), CBM_ERROR_OK);
	eq("missing", get("", "0:arc/two"), CBM_ERROR_FILE_NOT_FOUND);
	eq("directory", get("", "0:arc/sub"), CBM_ERROR_FILE_TYPE_MISMATCH);

	// longer than a buffer
	zip_start("");
	fill(1, 100000);
	zip_add("long", pattern, 100000, true, 0);
	zip_end("long.zip", "", 0);
	check_fill("0:long/long", 1, 100000);

	// something else, even if there is an archive at the end
	zip_start("self extracting");
	zip_str("file", "contents");
	zip_end("sfx.zip", "", 15);
	eq("seen as file", get("", "0:sfx.zip"), CBM_ERROR_OK);
	eq("length", datalen, ziplen);
	done();
}

static void zip_protect() {
	setup();
	zip_example("arc.zip");
	host_write("file", "x", 1);
	eq("new", put_str("0:arc/new", "x"), CBM_ERROR_WRITE_PROTECT);
	eq("overwrite", put(FS_OPEN_OW, "", "0:arc/one", "x", 1), CBM_ERROR_WRITE_PROTECT);
	eq("append", put(FS_OPEN_AP, "", "0:arc/one", "x", 1), CBM_ERROR_WRITE_PROTECT);
	eq("exists", put_str("0:arc/one", "x"), CBM_ERROR_FILE_EXISTS);
	eq("scratch", scratch("0:arc/*", 0), 0);
	eq("rmdir", scratch("0:arc/dir", 1), 0);
	eq("mkdir", run(cmd_mkdir, "0:arc/new"), CBM_ERROR_WRITE_PROTECT);
	eq("rename", run(cmd_move, "0:arc/new|0:arc/one"), CBM_ERROR_WRITE_PROTECT);
	eq("copy into", run(cmd_copy, "0:arc/new|0:file") != CBM_ERROR_OK, 1);
	eq("move into", run(cmd_move, "0:arc/new|0:file") != CBM_ERROR_OK, 1);
	mu_assert_info_str_eq("file is still there", get_str("0:file"), "x");
	eq("copy out", run(cmd_copy, "0:copy|0:arc/one"), CBM_ERROR_OK);
	mu_assert_info_str_eq("copied", get_str("0:copy"), "first");
	eq("scratch the archive", scratch("0:arc", 0), 0);
	mu_assert_info_str_eq("unchanged", get_str("0:arc/one"), "first");
	done();
}

static void zip_drives() {
	setup();
	zip_example("arc.zip");
	eq("cd", run(cmd_chdir, "0:arc"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("0:one"), "first");
	eq("cd sub", run(cmd_chdir, "0:sub"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read sub", get_str("0:two"), "second");
	mu_assert_info_str_eq("read parent", get_str("0:../one"), "first");
	eq("cd deep", run(cmd_chdir, "0:deep"), CBM_ERROR_OK);
	eq("cd ../..", run(cmd_chdir, "0:../.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("read again", get_str("0:one"), "first");
	eq("cd out", run(cmd_chdir, "0:.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("list outside", list("0:a*"), "[0] arc/ .");
	eq("cd to file", run(cmd_chdir, "0:arc/one") != CBM_ERROR_OK, 1);

	eq("assign", assign("1:=fs:arc.zip"), CBM_ERROR_OK);
	eq("assign sub", assign("2:=fs:arc.zip/sub"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read 1", get_str("1:one"), "first");
	mu_assert_info_str_eq("read 2", get_str("2:two"), "second");
	eq("no way up", run(cmd_chdir, "2:.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("still there", get_str("2:two"), "second");

	// re-assign while a file is open
	char buf[100];
	int len = 0;
	int flag = 0;
	eq("open", open_file(CHAN, FS_OPEN_RD, "", "1:one"), CBM_ERROR_OK);
	eq("un-assign", assign("1:="), CBM_ERROR_OK);
	eq("read", cmd_read(CHAN, buf, &len, &flag, CHARSET_ASCII, &lastdrv), CBM_ERROR_OK);
	eq("close", close_file(CHAN), CBM_ERROR_OK);

	// a changed file must be read again
	zip_start("");
	zip_str("new", "changed");
	zip_end("new", "", 0);
	eq("replace", rename("new", "arc.zip"), 0);
	mu_assert_info_str_eq("changed", get_str("0:arc/new"), "changed");
	mu_assert_info_str_eq("still the old one", get_str("2:two"), "second");
	done();
}

// ZIP in ZIP, disk image in ZIP, ZIP in disk image
static void zip_nested() {

	static char inner[1024*1024];

	setup();
	new_image(1, "disk.d64", 174848);
	eq("write", put_str("1:file", "on disk"), CBM_ERROR_OK);
	zip_example("arc.zip");
	eq("into image", put(FS_OPEN_WR, "", "1:in.zip", zip, ziplen), CBM_ERROR_OK);
	mu_assert_info_str_eq("ZIP in image", get_str("1:in/sub/two"), "second");
	mu_assert_info_str_eq("path to ZIP in image", get_str("0:disk/in.zip/one"), "first");
	eq("un-assign", assign("1:="), CBM_ERROR_OK);

	FILE *f = fopen("disk.d64", "rb");
	int len = fread(inner, 1, sizeof(inner), f);
	fclose(f);

	zip_example("arc.zip");
	static char arc[10000];
	int arclen = ziplen;
	memcpy(arc, zip, ziplen);

	zip_start("");
	zip_add("disk.d64", inner, len, true, 0);
	zip_add("arc.zip", arc, arclen, true, 0);
	zip_end("outer.zip", "", 0);

	mu_assert_info_str_eq("list", list("0:outer/"), "[0] disk/ arc/ .");
	mu_assert_info_str_eq("image in ZIP", get_str("0:outer/disk/file"), "on disk");
	mu_assert_info_str_eq("ZIP in ZIP", get_str("0:outer/arc/sub/two"), "second");
	mu_assert_info_str_eq("ZIP in image in ZIP", get_str("0:outer/disk/in/one"), "first");
	eq("write protected", put_str("0:outer/disk/new", "x") != CBM_ERROR_OK, 1);

	// leave everything open
	eq("assign", assign("1:=fs:outer.zip/disk.d64"), CBM_ERROR_OK);
	eq("assign", assign("2:=fs:outer.zip/disk.d64/in.zip/sub"), CBM_ERROR_OK);
	eq("assign", assign("3:=fs:outer.zip/arc.zip"), CBM_ERROR_OK);
	eq("cd", run(cmd_chdir, "1:in"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get_str("1:one"), "first");
	mu_assert_info_str_eq("read", get_str("2:two"), "second");
	eq("open", open_file(CHAN, FS_OPEN_RD, "", "2:two"), CBM_ERROR_OK);
	done();
}

static void zip_damaged() {
	setup();
	zip_start("");
	zip_add("secret", "x", 1, false, 1);
	zip_str("../../evil", "x");
	zip_str("/abs//path", "x");
	zip_str("ok", "good");
	zip_end("a.zip", "", 0);
	mu_assert_info_str_eq("list", list("0:a/"), "[0] secret abs/ ok .");
	eq("encrypted", get("", "0:a/secret"), CBM_ERROR_FILE_TYPE_MISMATCH);
	mu_assert_info_str_eq("path", get_str("0:a/abs/path"), "x");

	// changed contents
	zip_start("");
	zip_add("file", "contents", 8, false, 0);
	zip_end("b.zip", "", 0);
	zip[30 + 4 + 2] ^= 1;
	host_write("b.zip", zip, ziplen);
	eq("wrong checksum", get("", "0:b/file"), CBM_ERROR_READ);

	// cut off, and random changes. This must not crash
	zip_example("c.zip");
	static char orig[10000];
	int len = ziplen;
	memcpy(orig, zip, len);
	for (int i = 4; i < len; i += 3) {
		host_write("c.zip", orig, i);
		eq("cut", get("", "0:c.zip/one") != CBM_ERROR_OK, 1);
	}
	unsigned int v = 1;
	for (int i = 0; i < 3000; i++) {
		memcpy(zip, orig, len);
		for (int j = 0; j < 1 + i % 4; j++) {
			v = v * 1103515245 + 12345;
			int pos = 4 + (v >> 8) % (len - 4);
			v = v * 1103515245 + 12345;
			zip[pos] = v >> 16;
		}
		host_write("c.zip", zip, len);
		get("", "0:c.zip/one");
		get("", "0:c.zip/sub/deep/three");
		list("0:c.zip/");
	}
	done();
}

// -----------------------------------------------------------------------
// list of assigned drives

// as in packet FS_GETDRIVE: "<drive>=<location>", relative to the temporary directory
static const char *get_drive(int first) {
	static char result[400];
	char buf[300];
	char root[200];
	int len = 0;
	int rv = cmd_get_drive(first, buf, 252, &len, CHARSET_ASCII);
	if (rv != CBM_ERROR_OK) {
		sprintf(result, "error %d", rv);
		return result;
	}
	eq("length", len, FS_GETDRIVE_NAME + (int) strlen(buf + FS_GETDRIVE_NAME) + 1);
	sprintf(root, "fs:%s", tmpdir);
	const char *name = buf + FS_GETDRIVE_NAME;
	bool inroot = !strncmp(name, root, strlen(root));
	sprintf(result, "%d=%s%s%s", buf[FS_GETDRIVE_DRIVE], inroot ? "~" : "", 
			inroot ? name + strlen(root) : name, buf[FS_GETDRIVE_FLAGS] ? "..." : "");
	return result;
}

static void get_drives() {
	setup();
	mkdir("sub", 0755);
	zip_example("sub/arc.zip");
	new_image(8, "sub/disk.d64", 174848);
	eq("into image", put(FS_OPEN_WR, "", "8:in.zip", zip, ziplen), CBM_ERROR_OK);

	eq("assign", assign("2:=fs:sub"), CBM_ERROR_OK);
	eq("assign", assign("3:=fs:sub/arc.zip"), CBM_ERROR_OK);
	eq("assign", assign("4:=2:arc/sub/deep"), CBM_ERROR_OK);
	eq("assign", assign("5:=tcp:localhost"), CBM_ERROR_OK);
	eq("assign", assign("6:=ftp://localhost"), CBM_ERROR_OK);
	eq("assign", assign("7:=8:in"), CBM_ERROR_OK);
	eq("cd", run(cmd_chdir, "0:sub"), CBM_ERROR_OK);

	mu_assert_info_str_eq("current directory does not matter", get_drive(0), "0=~");
	mu_assert_info_str_eq("skip", get_drive(1), "2=~/sub");
	mu_assert_info_str_eq("zip", get_drive(3), "3=~/sub/arc.zip");
	mu_assert_info_str_eq("zip dir", get_drive(4), "4=~/sub/arc.zip/sub/deep");
	mu_assert_info_str_eq("tcp", get_drive(5), "5=tcp:localhost");
	mu_assert_info_str_eq("ftp", get_drive(6), "6=ftp:localhost");
	mu_assert_info_str_eq("zip in image", get_drive(7), "7=~/sub/disk.d64/in.zip");
	mu_assert_info_str_eq("image", get_drive(8), "8=~/sub/disk.d64");
	mu_assert_info_str_eq("end", get_drive(9), "error 74");
	mu_assert_info_str_eq("illegal", get_drive(200), "error 74");

	// what we get can be used in an assign
	char buf[300] = "9:=";
	int len;
	for (int i = 2; i < 9; i++) {
		if (i == 5 || i == 6) {
			continue;
		}
		eq("get", cmd_get_drive(i, buf + 3 - FS_GETDRIVE_NAME + 0, 252, &len, CHARSET_ASCII), CBM_ERROR_OK);
		memcpy(buf, "9:=", 3);
		char *first = strdup(buf + 3);
		eq(first, assign(buf), CBM_ERROR_OK);
		eq("get again", cmd_get_drive(9, buf + 10, 252, &len, CHARSET_ASCII), CBM_ERROR_OK);
		mu_assert_info_str_eq("same", buf + 10 + FS_GETDRIVE_NAME, first);
		free(first);
	}
	// too long
	eq("get", cmd_get_drive(4, buf, 20, &len, CHARSET_ASCII), CBM_ERROR_OK);
	eq("cut", buf[FS_GETDRIVE_FLAGS], FS_GETDRIVE_FLAG_CUT);
	eq("length", len, 20);
	done();
}

// -----------------------------------------------------------------------
// network, with a small server that knows no encryption

static int port;

static pid_t local_server(bool ftp) {

	struct sockaddr_in addr;
	socklen_t len = sizeof(addr);
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0 || bind(fd, (struct sockaddr*) &addr, sizeof(addr)) < 0 || listen(fd, 5) < 0
			|| getsockname(fd, (struct sockaddr*) &addr, &len) < 0) {
		mu_assert_err("local server", false);
		return -1;
	}
	port = ntohs(addr.sin_port);

	pid_t pid = fork();
	if (pid != 0) {
		close(fd);
		return pid;
	}

	const char *welcome = "220 Hello\r\n";
	const char *unknown = "500 Unknown command\r\n";
	const char *header = "HTTP/1.0 200 OK\r\nConnection: close\r\n\r\n";
	signal(SIGPIPE, SIG_IGN);
	alarm(60);
	for (;;) {
		char buf[2000];
		ssize_t l = 0;
		int c = accept(fd, NULL, NULL);

		if (ftp) {
			l = write(c, welcome, strlen(welcome));
		}
		while (l >= 0 && (l = read(c, buf, sizeof(buf))) > 0) {
			// what has been received
			FILE *f = fopen("received", "a");
			fwrite(buf, 1, l, f);
			fclose(f);
			if (ftp) {
				l = write(c, unknown, strlen(unknown));
				continue;
			}
			l = write(c, header, strlen(header));
			if (l > 0 && !strncmp(buf, "GET", 3)) {
				// the end of the file comes later than the data
				for (int i = 0; i < 3 && l > 0; i++) {
					l = write(c, "data", 4);
					usleep(150000);
				}
			}
			break;
		}
		close(c);
	}
}

static void stop_server(pid_t pid) {
	if (pid > 0) {
		kill(pid, SIGKILL);
		waitpid(pid, NULL, 0);
	}
}

static bool received(const char *text) {
	bool found = false;
	char buf[10000];
	FILE *f = fopen("received", "r");
	if (f != NULL) {
		size_t len = fread(buf, 1, sizeof(buf), f);
		for (size_t i = 0; i + strlen(text) <= len; i++) {
			found = found || !memcmp(buf + i, text, strlen(text));
		}
		fclose(f);
	}
	return found;
}

static int assign_port(const char *fmt) {
	char buf[100];
	snprintf(buf, sizeof(buf), fmt, port);
	return assign(buf);
}

static void network() {
	setup();

	pid_t pid = local_server(true);
	eq("ftps, but no encryption", assign_port("1:=ftps:joe:secret@127.0.0.1:%d/pub"), CBM_ERROR_INSECURE);
	mu_assert_err("asked for encryption", received("AUTH "));
	mu_assert_err("no login without encryption", !received("USER") && !received("PASS"));
	curl_set_verify(false);
	eq("same without check", assign_port("1:=ftps:joe:secret@127.0.0.1:%d/pub"), CBM_ERROR_INSECURE);
	mu_assert_err("still no login", !received("USER") && !received("PASS"));
	curl_set_verify(true);
	eq("https, but no encryption", assign_port("1:=https:127.0.0.1:%d/pub"), CBM_ERROR_INSECURE);
	stop_server(pid);
	eq("nobody there", assign_port("1:=ftps:127.0.0.1:%d/pub"), CBM_ERROR_DRIVE_NOT_READY);
	eq("nobody there", assign_port("1:=https:127.0.0.1:%d/pub"), CBM_ERROR_DRIVE_NOT_READY);
	eq("nobody there", assign_port("1:=sftp:127.0.0.1:%d/pub"), CBM_ERROR_DRIVE_NOT_READY);
	mu_assert_info_str_eq("not assigned", get_drive(1), "error 74");

	pid = local_server(false);
	eq("http", assign_port("1:=http:127.0.0.1:%d"), CBM_ERROR_OK);
	eq("read", get("", "1:file"), CBM_ERROR_OK);
	eq("length", datalen, 12);
	mu_assert_info_str_eq("contents", data, "datadatadata");
	stop_server(pid);
	done();
}

// -----------------------------------------------------------------------

int main(int argc, const char *argv[]) {

	mu_init(argc, argv);

	mem_init();
	set_verbose(-1);

	if (mkdtemp(tmpdir) == NULL) {
		perror(tmpdir);
		return 1;
	}

	mu_add("wildcards", wildcards);
	mu_add("options", options);
	mu_add("xcmds", xcmds);
	mu_add("packets", packets);
	mu_add("drives", drives);
	mu_add("channels", channels);
	mu_add("listings", listings);
	mu_add("scratch", scratches);
	mu_add("fs_files", fs_files);
	mu_add("fs_dirs", fs_dirs);
	mu_add("fs_limit", fs_limits);
	mu_add("images", images);
	mu_add("image_d71", image_d71);
	mu_add("image_paths", image_paths);
	mu_add("image_files", image_files);
	mu_add("image_names", image_names);
	mu_add("image_open", image_open_files);
	mu_add("image_rel", image_rel);
	mu_add("nested", nested);
	mu_add("typed", typed_files);
	mu_add("zip_files", zip_files);
	mu_add("zip_protect", zip_protect);
	mu_add("zip_drives", zip_drives);
	mu_add("zip_nested", zip_nested);
	mu_add("zip_damaged", zip_damaged);
	mu_add("get_drives", get_drives);
	mu_add("network", network);

	int rv = mu_run();

	if (chdir("/") != 0 || rmdir(tmpdir) != 0) {
		char cmd[100];
		sprintf(cmd, "rm -rf %s", tmpdir);
		if (system(cmd) != 0) {
			perror(cmd);
		}
	}
	return rv;
}
