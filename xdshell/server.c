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

/*
 * The server is a child process with two pipes. We read its log from stdout, and
 * send console commands to stdin.
 *
 * Drives are assigned with FS_ASSIGN packets on the tools socket, same as xdcmd does. Unlike
 * the console this returns an error code, does not wait for the timeout in the
 * main loop of the server, and allows a ',' in a path.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "errnames.h"
#include "errors.h"
#include "wireformat.h"

#include "server.h"

#define	MAX_LOG		2000
#define	MAX_LINE	1000

#define	REPLY_TIMEOUT	5000	// ms to wait for a reply
#define	NET_TIMEOUT	30000	// same, when the server has to connect to another host
#define	QUIT_TIMEOUT	3000	// ms before the server is terminated the hard way
#define	ERROR_TIME	2000	// ms an error in the log is regarded as the reason for the end
#define	STDIN_DELAY	1500	// ms between commands if we can't see if they are read

static srv_state_t state = SRV_STOPPED;
static pid_t pid = -1;
static int in_fd = -1;		// write end of stdin of the server
static int log_fd = -1;		// read end of its stdout
static bool loop_seen;		// the server has reached its main loop
static long long stop_time;	// when to send the next signal
static int stop_signal;
static char *tools_name = NULL;
static char *limit = NULL;	// real path of the run directory if set with -R

static char errbuf[600];
static long long log_error_time;	// time of the last error in the log

static int events = 0;

// ----------------------------------------------------------------------------
// helpers

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static bool no_answer;		// the last command was not answered in time

static bool set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// always returns false
static bool set_error(const char *fmt, ...) {
	va_list args;
	va_start(args, fmt);
	vsnprintf(errbuf, sizeof(errbuf), fmt, args);
	va_end(args);
	return false;
}

const char *server_error(void)	{ return errbuf; }
bool server_no_answer(void)	{ return no_answer; }
srv_state_t server_state(void)	{ return state; }
pid_t server_pid(void)		{ return pid; }
int server_log_fd(void)		{ return log_fd; }

static void close_fd(int *fd) {
	if (*fd >= 0) {
		close(*fd);
		*fd = -1;
	}
}

// ----------------------------------------------------------------------------
// log

static char *log_lines[MAX_LOG];	// ring buffer
static int log_first = 0;
static int log_num = 0;

static char line_buf[MAX_LINE + 1];
static int line_len = 0;

int server_log_num(void) {
	return log_num;
}

const char *server_log_line(int n) {
	return log_lines[(log_first + n) % MAX_LOG];
}

void server_log_add(const char *line) {

	int pos = (log_first + log_num) % MAX_LOG;
	if (log_num == MAX_LOG) {
		free(log_lines[pos]);
		log_first = (log_first + 1) % MAX_LOG;
	} else {
		log_num++;
	}
	log_lines[pos] = xstrdup(line);
	events |= SRV_EV_CHANGED;
}

static devinfo_t devinfo;
static char *last_term = NULL;		// text of the last line if it came from the device

const devinfo_t *server_devinfo(void) {
	return &devinfo;
}

static void set_unit(devinfo_t *info, const char *bus, int unit) {
	if (unit < 4 || unit > 30) {
		return;
	}
	if (!strncmp(bus, "ieee", 4)) {
		info->ieee_unit = unit;
	} else
	if (!strncmp(bus, "iec", 3)) {
		info->iec_unit = unit;
	}
}

// messages from the firmware
static void parse_term(devinfo_t *info, const char *text) {

	static const char set[] = "SETTING UNIT# TO ";
	static const char notfound[] = "NV conf '";

	int unit;
	char bus[5];

	for (const char *p = text; *p; p++) {
		if (!strncmp(p, "ERROR ", 6)) {
			// "ERROR SETTING UNIT# ..."
			p += 6;
			if (*p == 0) {
				break;
			}
		} else
		// after an X-command
		if (!strncmp(p, set, sizeof(set) - 1)) {
			if (sscanf(p + sizeof(set) - 1, "%d ON %4s", &unit, bus) == 2) {
				set_unit(info, bus, unit);
			}
		} else
		// Read from the EEPROM when the device starts. The comma is checked, as the number may be cut
		if (!strncmp(p, "NV i", 4)) {
			char comma;
			if (sscanf(p + 3, "%4[a-z]: XU=%d%c", bus, &unit, &comma) == 3 && comma == ',') {
				set_unit(info, bus, unit);
			}
		} else
		// nothing in the EEPROM, uses the default
		if (!strncmp(p, notfound, sizeof(notfound) - 1)) {
			set_unit(info, p + sizeof(notfound) - 1, 8);
		}
	}
}

void devinfo_parse(devinfo_t *info, const char *line) {

	if (!strncmp(line, ">>>: ", 5)) {
		line += 5;
		if (!strncmp(line, "Starting...", 11)) {
			// the device has been reset
			info->iec_unit = 0;
			info->ieee_unit = 0;
			set_str(&last_term, "");
		}
		// The device sends its messages in packets, so a line can be split into two
		char *text = xasprintf("%s%s", last_term ? last_term : "", line);
		parse_term(info, text);
		free(text);
		set_str(&last_term, line);
		return;
	}
	// sent by the device, and used by the server. If it is not known the server keeps the old one
	if (!strcmp(line, "INF:CHARSET: PETSCII") || !strcmp(line, "INF:CHARSET: ASCII")) {
		info->petscii = (line[13] == 'P');
		info->charset_known = true;
	}
}

static void log_line_done(void) {

	line_buf[line_len] = 0;
	line_len = 0;

	if (!strncmp(line_buf, "Did not free memory at", 22)) {
		// Memory statistics at the end of the server. Would only hide why it ended
		return;
	}
	if (!strncmp(line_buf, "INF:Create poll list ", 21)) {
		// It is not enough to wait for the tools socket. This is opened first, then the server
		// may still wait for the device
		loop_seen = true;
	}
	if (!strncmp(line_buf, "ERR:Trying to free memory", 25)) {
		// also from the end of the server; not the reason for it
	} else
	if (!strncmp(line_buf, "ERR:", 4) || !strncmp(line_buf, "ERN:", 4)) {
		set_error("%.500s", line_buf + 4);
		log_error_time = now_ms();
	}
	devinfo_parse(&devinfo, line_buf);
	server_log_add(line_buf);
}

static void read_log(void) {

	char buf[4096];
	ssize_t n;

	// not endless, so the user interface still works with lots of output
	for (int i = 0; i < 16 && log_fd >= 0; i++) {
		n = read(log_fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			return;
		}
		if (n <= 0) {
			close_fd(&log_fd);
			break;
		}
		for (int j = 0; j < n; j++) {
			if (buf[j] == '\n') {
				log_line_done();
			} else {
				if (line_len == MAX_LINE) {
					log_line_done();
				}
				line_buf[line_len++] = buf[j];
			}
		}
	}
}

// ----------------------------------------------------------------------------
// console commands

static loclist_t cmds;		// commands not yet sent
static long long cmd_time;	// when the last one was sent

void server_command(const char *cmd) {

	if (in_fd < 0) {
		return;
	}
	cmds.loc = realloc(cmds.loc, (cmds.num + 1) * sizeof(char*));
	if (cmds.loc == NULL) {
		abort();
	}
	cmds.loc[cmds.num++] = xasprintf("%s\n", cmd);
}

/*
 * Only send a command when the previous one has been read. The server uses select() to
 * check for input, but reads with fgets(). So if there were two lines, the second one would
 * stay in the stdio buffer until there is even more input.
 */
static void send_commands(void) {

	int pending = 0;

	if (cmds.num == 0 || in_fd < 0) {
		return;
	}
	if (ioctl(in_fd, FIONREAD, &pending) < 0) {
		pending = (now_ms() - cmd_time < STDIN_DELAY);
	}
	if (pending) {
		return;
	}
	// less than PIPE_BUF and the pipe is empty, so this is all or nothing
	if (write(in_fd, cmds.loc[0], strlen(cmds.loc[0])) < 0 && errno == EINTR) {
		return;
	}
	cmd_time = now_ms();
	loclist_remove(&cmds, 0);
}

// ----------------------------------------------------------------------------
// tools socket

/*
 * returns the fd, or -1 on error. If checkpid is set, there must be our own server on the other
 * end, not one that has been started by someone else with the same socket name
 */
static int tools_connect(bool checkpid) {

	struct sockaddr_un addr;

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (strlen(tools_name) >= sizeof(addr.sun_path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	strcpy(addr.sun_path, tools_name);

	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) {
		return -1;
	}
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	fcntl(fd, F_SETFL, O_NONBLOCK);

	if (connect(fd, (struct sockaddr*) &addr, sizeof(addr)) < 0) {
		int err = errno;
		close(fd);
		errno = err;
		return -1;
	}

#if defined(SO_PEERCRED) && defined(__linux__)
	if (checkpid) {
		struct ucred cred;
		socklen_t len = sizeof(cred);
		if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.pid != pid) {
			close(fd);
			errno = ECONNREFUSED;
			return -1;
		}
	}
#else
	(void) checkpid;
#endif
	return fd;
}

/*
 * realpath() that also works for a path in a disk image or ZIP file, or if the path does
 * not exist at all. The part that can not be resolved is just appended.
 */
static char *resolve_path(const char *path) {

	char *start = xstrdup(path);
	char *result = NULL;

	for (;;) {
		char *real = realpath(start, NULL);
		size_t len = strlen(start);
		if (real != NULL) {
			result = xasprintf("%s%s", strcmp(real, "/") || !path[len] ? real : "", path + len);
			free(real);
			break;
		}
		char *slash = strrchr(start, '/');
		if (slash == NULL || slash == start) {
			result = xstrdup(path);
			break;
		}
		*slash = 0;
	}
	free(start);
	return result;
}

const char *check_location(const char *loc) {

	if (strncmp(loc, "fs:/", 4) || access(loc + 3, R_OK) == 0) {
		return NULL;
	}
	// ENOTDIR: there is a file in the path, so this should be a path in a ZIP file or disk image
	return errno == ENOTDIR ? NULL : strerror(errno);
}

bool same_location(const char *loc1, const char *loc2) {

	if (strncmp(loc1, "fs:/", 4) || strncmp(loc2, "fs:/", 4)) {
		return !strcmp(loc1, loc2);
	}
	char *path1 = resolve_path(loc1 + 3);
	char *path2 = resolve_path(loc2 + 3);
	bool same = !strcmp(path1, path2);
	free(path1);
	free(path2);
	return same;
}

/*
 * convert a location into what the server expects; returns NULL on error
 *
 * With a run directory a "/" at the start of a path in a packet is the run directory, not
 * the root of the host file system.
 */
static char *server_location(const char *loc) {

	if (limit == NULL || strncmp(loc, "fs:/", 4)) {
		return xstrdup(loc);
	}

	char *real = resolve_path(loc + 3);

	// the limit may be "/"
	size_t len = strcmp(limit, "/") ? strlen(limit) : 0;
	char *result = NULL;

	if (strncmp(real, limit, len) || (real[len] != 0 && real[len] != '/')) {
		set_error("%s is outside of the run directory %s", loc + 3, limit);
	} else {
		result = xasprintf("fs:%s", real[len] ? real + len : "/");
	}
	free(real);
	return result;
}

/*
 * Send a packet and wait for the reply, that is written to the reply buffer of 256 bytes. 
 * Returns the length of the reply, or -1 on error.
 * Handles the log output while waiting, as otherwise the server may block on a full pipe
 */
static int transact(const uint8_t *buf, int len, uint8_t *reply, int timeout) {

	int n = 0;
	int need = FSP_DATA;		// until we know the length
	long long end = now_ms() + timeout;

	no_answer = false;

	// The server only allows a single waiting connection. EAGAIN means that it has not
	// yet handled the one before
	int fd;
	while ((fd = tools_connect(true)) < 0 && errno == EAGAIN && now_ms() < end) {
		read_log();
		poll(NULL, 0, 10);
	}
	if (fd < 0) {
		set_error("No connection to the server at %s: %s", tools_name, strerror(errno));
		return -1;
	}

	// fits into the socket buffer
	if (send(fd, buf, len, 0) != len) {
		set_error("Can not send to the server: %s", strerror(errno));
		close(fd);
		return -1;
	}

	while (n < need) {

		long long rest = end - now_ms();
		if (rest <= 0) {
			set_error("No answer from the server");
			no_answer = true;
			break;
		}

		struct pollfd p[2] = {
			{ fd, POLLIN, 0 },
			{ log_fd, POLLIN, 0 }
		};
		if (poll(p, 2, (int)rest) < 0) {
			continue;
		}
		if (p[1].revents) {
			read_log();
		}
		if (p[0].revents) {
			ssize_t r = recv(fd, reply + n, need - n, 0);
			if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
				set_error("The server closed the connection");
				break;
			}
			if (r > 0) {
				n += r;
			}
			if (n == FSP_DATA && need == FSP_DATA) {
				need = reply[FSP_LEN];
			}
		}
	}
	close(fd);
	if (n < need) {
		return -1;
	}
	if (n <= FSP_DATA) {
		set_error("Unexpected reply from the server");
		return -1;
	}
	return n;
}

bool server_get_drives(char *locs[NUM_DRIVES]) {

	uint8_t buf[FSP_DATA + 1];
	uint8_t reply[257];
	bool ok = false;

	for (int i = 0; i < NUM_DRIVES; i++) {
		locs[i] = NULL;
	}
	if (state != SRV_RUNNING) {
		return set_error("The server is not running");
	}

	// each reply has the next assigned drive
	for (int drive = 0; drive < NUM_DRIVES; ) {
		buf[FSP_CMD] = FS_GETDRIVE;
		buf[FSP_LEN] = sizeof(buf);
		buf[FSP_FD] = 0;
		buf[FSP_DATA] = drive;

		int len = transact(buf, sizeof(buf), reply, REPLY_TIMEOUT);
		if (len < 0) {
			break;
		}
		if (reply[FSP_CMD] == FS_REPLY) {
			ok = (reply[FSP_DATA] == CBM_ERROR_DRIVE_NOT_READY);
			if (!ok) {
				set_error("The server can not list the drives, it is too old");
			}
			break;
		}
		const uint8_t *data = reply + FSP_DATA;
		int next = data[FS_GETDRIVE_DRIVE];
		if (reply[FSP_CMD] != FS_DATA_EOF || len <= FSP_DATA + FS_GETDRIVE_NAME 
				|| next < drive || next >= NUM_DRIVES) {
			set_error("Unexpected reply from the server");
			break;
		}
		reply[len] = 0;
		const char *name = (const char*) data + FS_GETDRIVE_NAME;
		bool cut = (data[FS_GETDRIVE_FLAGS] & FS_GETDRIVE_FLAG_CUT) || (*name && name[strlen(name) - 1] == ':');
		locs[next] = xasprintf("%s%s", name, cut ? "..." : "");
		drive = next + 1;
		ok = (drive == NUM_DRIVES);
	}
	if (!ok) {
		for (int i = 0; i < NUM_DRIVES; i++) {
			free(locs[i]);
			locs[i] = NULL;
		}
	}
	return ok;
}

bool server_assign(int drive, const char *loc) {

	if (state != SRV_RUNNING) {
		return set_error("The server is not running");
	}

	// an empty path un-assigns the drive
	char *name = server_location(loc ? loc : "fs:");
	if (name == NULL) {
		return false;
	}

	uint8_t buf[256];
	size_t len = strlen(name);
	int p = FSP_DATA;

	// options, drive number and name, provider and path; all zero-terminated
	if (FSP_DATA + 5 + len > 255) {
		free(name);
		return set_error("The path is too long for the server");
	}
	buf[p++] = 0;
	buf[p++] = drive;
	buf[p++] = 0;
	buf[p++] = NAMEINFO_UNDEF_DRIVE;
	memcpy(buf + p, name, len + 1);
	p += len + 1;
	free(name);

	buf[FSP_CMD] = FS_ASSIGN;
	buf[FSP_LEN] = p;
	buf[FSP_FD] = 0;

	bool remote = loc && is_remote(loc);
	uint8_t reply[257];

	if (transact(buf, p, reply, remote ? NET_TIMEOUT : REPLY_TIMEOUT) < 0) {
		return false;
	}
	if (reply[FSP_CMD] != FS_REPLY) {
		return set_error("Unexpected reply from the server");
	}
	int rv = reply[FSP_DATA];
	if (rv != CBM_ERROR_OK) {
		const char *msg = errmsg(rv);
		if (rv == CBM_ERROR_INSECURE) {
			return set_error("%02d,%s - see the log (l) for the reason", rv, msg);
		}
		return set_error("%02d,%s", rv, *msg == ' ' ? msg + 1 : msg);
	}
	return true;
}

// ----------------------------------------------------------------------------
// start and stop

static bool make_pipe(int p[2]) {
	if (pipe(p) < 0) {
		return false;
	}
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	return true;
}

static void add_arg(loclist_t *args, const char *opt, const char *value) {
	// not loclist_add(), as this would skip duplicates
	args->loc = realloc(args->loc, (args->num + 2) * sizeof(char*));
	if (args->loc == NULL) {
		abort();
	}
	args->loc[args->num++] = xasprintf("%s%s", opt, value);
	args->loc[args->num] = NULL;
}

static void build_args(loclist_t *args, const settings_t *s) {

	add_arg(args, s->server, "");
	// without this the server reads ~/.xdconfig, that may assign drives we do not know about
	add_arg(args, "-c", s->config[0] ? s->config : "/dev/null");
	if (s->rundir[0]) {
		add_arg(args, "-R", s->rundir);
	}
	if (s->socket[0]) {
		add_arg(args, "-s", s->socket);
	} else {
		add_arg(args, "-d", s->device[0] ? s->device : "auto");
	}
	add_arg(args, "-T", tools_name);
	if (s->verbose) {
		add_arg(args, "-v", "");
	}
	if (!s->verify_cert) {
		add_arg(args, "--no-verify-cert", "");
	}

	char *x = xstrdup(s->xcmds);
	for (char *p = strtok(x, " \t"); p != NULL; p = strtok(NULL, " \t")) {
		add_arg(args, "-X", p);
	}
	free(x);

	// after the X-commands, so these are what is used
	if (s->iec_unit[0]) {
		add_arg(args, "-Xiec:U=", s->iec_unit);
	}
	if (s->ieee_unit[0]) {
		add_arg(args, "-Xieee:U=", s->ieee_unit);
	}
}

bool server_start(const settings_t *s) {

	int in[2];
	int out[2];

	if (state != SRV_STOPPED) {
		return set_error("The server is already running");
	}

	free(tools_name);
	if (s->tools[0]) {
		tools_name = xstrdup(s->tools);
	} else {
		const char *home = getenv("HOME");
		tools_name = xasprintf("%s/.xdtools", home ? home : "");
	}

	// The server just replaces the socket, so check that we do not disturb another one
	int fd = tools_connect(false);
	if (fd >= 0) {
		close(fd);
		return set_error("Another xdserver already uses %s", tools_name);
	}

	free(limit);
	limit = NULL;
	if (s->rundir[0]) {
		limit = realpath(s->rundir, NULL);
		if (limit == NULL) {
			return set_error("Run directory %s: %s", s->rundir, strerror(errno));
		}
	}

	if (!make_pipe(in)) {
		return set_error("Can not create pipe: %s", strerror(errno));
	}
	if (!make_pipe(out)) {
		int err = errno;
		close(in[0]);
		close(in[1]);
		return set_error("Can not create pipe: %s", strerror(err));
	}

	memset(&devinfo, 0, sizeof(devinfo));
	set_str(&last_term, "");

	loclist_t args = { NULL, 0 };
	build_args(&args, s);

	char *line = xstrdup("--- Starting");
	for (int i = 0; i < args.num; i++) {
		char *l = xasprintf("%s %s", line, args.loc[i]);
		free(line);
		line = l;
	}
	server_log_add(line);
	free(line);

	pid = fork();
	if (pid == 0) {
		// own process group, so the server does not get a Ctrl-C from the terminal
		setpgid(0, 0);
		signal(SIGINT, SIG_DFL);
		signal(SIGTERM, SIG_DFL);
		signal(SIGHUP, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGTSTP, SIG_DFL);
#ifdef __linux__
		// do not leave the server alone if the shell gets killed
		prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
		dup2(in[0], STDIN_FILENO);
		dup2(out[1], STDOUT_FILENO);
		dup2(out[1], STDERR_FILENO);
		execvp(args.loc[0], args.loc);

		printf("ERR:Can not run %s: %s\n", args.loc[0], strerror(errno));
		fflush(stdout);
		_exit(127);
	}
	int err = errno;

	while (args.num > 0) {
		loclist_remove(&args, args.num - 1);
	}
	free(args.loc);

	close(in[0]);
	close(out[1]);
	in_fd = in[1];
	log_fd = out[0];

	if (pid < 0) {
		close_fd(&in_fd);
		close_fd(&log_fd);
		return set_error("Can not start a process: %s", strerror(err));
	}
	fcntl(in_fd, F_SETFL, O_NONBLOCK);
	fcntl(log_fd, F_SETFL, O_NONBLOCK);

	errbuf[0] = 0;
	line_len = 0;
	loop_seen = false;
	state = SRV_STARTING;
	events |= SRV_EV_CHANGED;
	return true;
}

void server_stop(void) {

	if (state == SRV_STOPPED || state == SRV_STOPPING) {
		return;
	}
	stop_time = now_ms();
	stop_signal = SIGTERM;
	if (state == SRV_RUNNING) {
		// regular end, so all files are closed
		server_command("quit");
		stop_time += QUIT_TIMEOUT;
	}
	state = SRV_STOPPING;
	events |= SRV_EV_CHANGED;
}

static void check_exit(void) {

	int status;

	if (waitpid(pid, &status, WNOHANG) != pid) {
		return;
	}

	read_log();
	if (line_len > 0) {
		log_line_done();
	}
	close_fd(&log_fd);
	close_fd(&in_fd);
	while (cmds.num > 0) {
		loclist_remove(&cmds, cmds.num - 1);
	}

	if (now_ms() - log_error_time > ERROR_TIME) {
		// has nothing to do with it
		errbuf[0] = 0;
	}

	char *msg;
	if (WIFSIGNALED(status)) {
		msg = xasprintf("--- Server ended by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
		if (state != SRV_STOPPING) {
			set_error("Killed by signal %d (%s)", WTERMSIG(status), strsignal(WTERMSIG(status)));
		}
	} else {
		msg = xasprintf("--- Server ended with code %d", WEXITSTATUS(status));
	}
	server_log_add(msg);
	free(msg);

	memset(&devinfo, 0, sizeof(devinfo));
	pid = -1;
	state = SRV_STOPPED;
	events |= SRV_EV_CHANGED | SRV_EV_EXIT;
}

int server_tick(void) {

	if (state != SRV_STOPPED) {

		read_log();

		if (state == SRV_STARTING && loop_seen) {
			int fd = tools_connect(true);
			if (fd >= 0) {
				close(fd);
				state = SRV_RUNNING;
				events |= SRV_EV_CHANGED | SRV_EV_READY;
			}
		}

		send_commands();

		if (state == SRV_STOPPING && now_ms() >= stop_time) {
			kill(pid, stop_signal);
			stop_signal = SIGKILL;
			stop_time = now_ms() + QUIT_TIMEOUT;
		}
		check_exit();
	}

	int ev = events;
	events = 0;
	return ev;
}
