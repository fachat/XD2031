/****************************************************************************

    xd2031 filesystem server - curses shell
    Helpers for the curses user interface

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

#include <curses.h>
#include <errno.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#include "server.h"
#include "settings.h"
#include "ui.h"

#define	IDLE_TIME	200	// ms

static screen_t *current = NULL;
static ui_idle_t idle_func;
static volatile sig_atomic_t quit_flag = 0;

static char *status = NULL;
static char *message = NULL;
static int message_color;

// input line; shown instead of the message
static const char *edit_prompt = NULL;
static const char *edit_text;
static int edit_pos;

// ----------------------------------------------------------------------------

bool ui_init(ui_idle_t idle) {

	idle_func = idle;

	setlocale(LC_ALL, "");

	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
		return false;
	}
	if (getenv("ESCDELAY") == NULL) {
		// default is a whole second
		setenv("ESCDELAY", "50", 1);
	}
	if (newterm(NULL, stdout, stdin) == NULL) {
		return false;
	}
	cbreak();
	noecho();
	keypad(stdscr, TRUE);
	nodelay(stdscr, TRUE);
	curs_set(0);

	if (has_colors()) {
		start_color();
		use_default_colors();
		init_pair(UI_ERROR, COLOR_RED, -1);
		init_pair(UI_WARN, COLOR_YELLOW, -1);
		init_pair(UI_OK, COLOR_GREEN, -1);
		init_pair(UI_TERM, COLOR_CYAN, -1);
	}
	return true;
}

void ui_end(void) {
	endwin();
	free(message);
	message = NULL;
}

void ui_set_quit(void)	{ quit_flag = 1; }
bool ui_quit(void)	{ return quit_flag; }

void ui_push(screen_t *s) {
	s->prev = current;
	current = s;
}

void ui_pop(void) {
	current = current->prev;
}

// ----------------------------------------------------------------------------
// output

static attr_t ui_attr(int color) {
	switch (color) {
	case UI_NORMAL:	return A_NORMAL;
	case UI_TITLE:	return A_REVERSE | A_BOLD;
	case UI_DIM:	return A_DIM;
	default:	return has_colors() ? COLOR_PAIR(color) : A_NORMAL;
	}
}

/*
 * get the next character, replacing everything that would disturb the screen
 * returns its length in bytes
 */
static int next_char(const char *p, wchar_t *wc, int *width) {

	mbstate_t st;
	memset(&st, 0, sizeof(st));

	size_t n = mbrtowc(wc, p, strlen(p), &st);
	if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
		*wc = L'?';
		*width = 1;
		return 1;
	}
	*width = wcwidth(*wc);
	if (*width < 0) {
		*wc = (*wc == L'\t') ? L' ' : L'?';
		*width = 1;
	}
	return (int)n;
}

static int text_width(const char *p) {
	int w = 0;
	while (*p) {
		wchar_t wc;
		int cw;
		p += next_char(p, &wc, &cw);
		w += cw;
	}
	return w;
}

void ui_text(int y, int x, int width, const char *text, int color, bool reverse, bool keepend) {

	if (y < 0 || y >= LINES || x >= COLS) {
		return;
	}
	if (width > COLS - x) {
		width = COLS - x;
	}
	if (width <= 0) {
		return;
	}

	attrset(ui_attr(color) | (reverse ? A_REVERSE : 0));

	wchar_t wc;
	int cw;
	int used = 0;
	int total = text_width(text);

	move(y, x);
	if (keepend && total > width) {
		// skip the start and leave room for the marker
		while (total > width - 1 && *text) {
			text += next_char(text, &wc, &cw);
			total -= cw;
		}
		addch('<');
		used = 1;
	}
	while (*text) {
		const char *p = text;
		text += next_char(text, &wc, &cw);
		if (used + cw > width) {
			break;
		}
		if (wc == L'?' || wc == L' ') {
			// maybe replaced
			addch(wc);
		} else {
			addnstr(p, text - p);
		}
		used += cw;
	}
	while (used < width) {
		addch(' ');
		used++;
	}
	attrset(A_NORMAL);
}

static void draw_bottom(void) {

	int y = LINES - 3;

	ui_text(LINES - 2, 0, COLS, status ? status : "", UI_TERM, false, false);

	// two blanks between the keys look better, but only if there is enough room
	char *keys = xstrdup(current->keys);
	if (text_width(keys) > COLS) {
		char *q = keys;
		for (const char *p = keys; *p; p++) {
			if (p[0] != ' ' || p[1] != ' ') {
				*q++ = *p;
			}
		}
		*q = 0;
	}
	ui_text(LINES - 1, 0, COLS, keys, UI_TITLE, false, false);
	free(keys);

	if (edit_prompt == NULL) {
		curs_set(0);
		ui_text(y, 0, COLS, message ? message : "", message ? message_color : UI_NORMAL, false, false);
		return;
	}

	// show the part of the text around the cursor
	int x = text_width(edit_prompt) + 1;
	int width = COLS - x - 1;
	if (width < 10) {
		x = 0;
		width = COLS - 1;
	} else {
		ui_text(y, 0, x, edit_prompt, UI_TITLE, false, false);
	}

	char *before = xstrdup(edit_text);
	before[edit_pos] = 0;
	const char *start = edit_text;
	int bw = text_width(before);
	while (bw >= width) {
		wchar_t wc;
		int cw;
		start += next_char(start, &wc, &cw);
		bw -= cw;
	}
	free(before);

	ui_text(y, x, width + 1, start, UI_NORMAL, false, false);
	move(y, x + bw);
	curs_set(1);
}

void ui_draw(void) {

	erase();
	if (LINES >= 5) {
		ui_text(0, 0, COLS, current->title, UI_TITLE, false, false);
		current->draw(current->data, 1, LINES - 4);
	}
	draw_bottom();
	refresh();
}

void ui_status(const char *text) {
	free(status);
	status = xstrdup(text);
}

void ui_message(int color, const char *fmt, ...) {

	va_list args;
	char buf[1000];

	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);

	free(message);
	message = xstrdup(buf);
	message_color = color;
}

// ----------------------------------------------------------------------------
// input

/*
 * Wait for input, but handle the server at the same time
 */
static int wait_key(void) {

	for (;;) {
		if (quit_flag) {
			return UI_KEY_ESC;
		}

		int key = getch();
		if (key != ERR) {
			return (key == KEY_ENTER || key == '\r') ? UI_KEY_RETURN : key;
		}

		struct pollfd p[2] = {
			{ STDIN_FILENO, POLLIN, 0 },
			{ server_log_fd(), POLLIN, 0 }
		};
		int n = poll(p, 2, IDLE_TIME);

		if (n > 0 && (p[0].revents & (POLLHUP | POLLERR | POLLNVAL))) {
			// terminal is gone
			quit_flag = 1;
			return UI_KEY_ESC;
		}
		if (idle_func()) {
			return UI_KEY_REFRESH;
		}
	}
}

int ui_getkey(void) {

	ui_draw();

	int key = wait_key();

	if (key == KEY_RESIZE) {
		key = UI_KEY_REFRESH;
	}
	if (key != UI_KEY_REFRESH) {
		free(message);
		message = NULL;
	}
	return key;
}

bool ui_confirm(const char *question) {

	int key;
	do {
		ui_message(UI_WARN, "%s (y/n)", question);
		key = ui_getkey();
	} while (key == UI_KEY_REFRESH);

	return key == 'y' || key == 'Y';
}

static bool is_continuation(char c) {
	return MB_CUR_MAX > 1 && ((unsigned char)c & 0xc0) == 0x80;
}

char *ui_edit(const char *prompt, const char *value) {

	int len = strlen(value);
	int size = len + 100;
	int pos = len;
	bool done = false;
	char *buf = malloc(size);

	if (buf == NULL) {
		abort();
	}
	strcpy(buf, value);

	while (!done) {
		edit_prompt = prompt;
		edit_text = buf;
		edit_pos = pos;

		int key = ui_getkey();

		// bytes of the character before and at the cursor
		int before = 0;
		int at = 0;
		if (pos > 0) {
			do {
				before++;
			} while (before < pos && is_continuation(buf[pos - before]));
		}
		if (pos < len) {
			do {
				at++;
			} while (pos + at < len && is_continuation(buf[pos + at]));
		}

		switch (key) {
		case UI_KEY_RETURN:
			done = true;
			break;
		case UI_KEY_ESC:
			free(buf);
			buf = NULL;
			done = true;
			break;
		case KEY_LEFT:
			pos -= before;
			break;
		case KEY_RIGHT:
			pos += at;
			break;
		case KEY_HOME:
		case 1:		// Ctrl-A
			pos = 0;
			break;
		case KEY_END:
		case 5:		// Ctrl-E
			pos = len;
			break;
		case KEY_BACKSPACE:
		case 8:
		case 127:
			memmove(buf + pos - before, buf + pos, len - pos + 1);
			pos -= before;
			len -= before;
			break;
		case KEY_DC:
			memmove(buf + pos, buf + pos + at, len - pos - at + 1);
			len -= at;
			break;
		case 21:	// Ctrl-U
			buf[0] = 0;
			pos = len = 0;
			break;
		default:
			if (key >= 32 && key < 256) {
				if (len + 2 > size) {
					size += 100;
					buf = realloc(buf, size);
					if (buf == NULL) {
						abort();
					}
				}
				memmove(buf + pos + 1, buf + pos, len - pos + 1);
				buf[pos++] = key;
				len++;
			}
			break;
		}
	}
	edit_prompt = NULL;
	return buf;
}

// ----------------------------------------------------------------------------
// lists

bool ui_list_key(int key, int *pos, int num) {

	int page = LINES > 9 ? LINES - 7 : 2;
	int p = *pos;

	switch (key) {
	case KEY_UP:	p--;		break;
	case KEY_DOWN:	p++;		break;
	case KEY_PPAGE:	p -= page;	break;
	case KEY_NPAGE:	p += page;	break;
	case KEY_HOME:	p = 0;		break;
	case KEY_END:	p = num - 1;	break;
	default:	return false;
	}
	if (p >= num) {
		p = num - 1;
	}
	if (p < 0) {
		p = 0;
	}
	*pos = p;
	return true;
}

void ui_list_scroll(int pos, int *top, int num, int height) {

	if (*top > num - height) {
		*top = num - height;
	}
	if (*top < 0) {
		*top = 0;
	}
	if (pos < *top) {
		*top = pos;
	}
	if (height > 0 && pos >= *top + height) {
		*top = pos - height + 1;
	}
}
