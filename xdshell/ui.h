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

#ifndef XDSHELL_UI_H
#define XDSHELL_UI_H

#include <stdbool.h>

// "key" returned when something has changed, so the screen needs to be updated
#define	UI_KEY_REFRESH	(-2)
#define	UI_KEY_ESC	27
#define	UI_KEY_RETURN	10

// colors
enum {
	UI_NORMAL,
	UI_TITLE,
	UI_ERROR,
	UI_WARN,
	UI_OK,
	UI_TERM,
	UI_DIM
};

/*
 * A screen fills the whole terminal except the last two lines: the last one but one is for
 * messages and input, the last one shows the available keys.
 */
typedef struct screen_s {
	const char *title;
	const char *keys;
	void (*draw)(void *data, int y, int height);
	void *data;
	struct screen_s *prev;
} screen_t;

// called regularly while waiting for a key; returns true if the screen needs an update
typedef bool (*ui_idle_t)(void);

// returns false if there is no usable terminal
bool ui_init(ui_idle_t idle);
void ui_end(void);

// end the program as soon as possible (from signal handler)
void ui_set_quit(void);
bool ui_quit(void);

void ui_push(screen_t *s);
void ui_pop(void);

// Draw the current screen
void ui_draw(void);

// Draw the current screen and wait for a key. Returns UI_KEY_ESC when the program is to end
int ui_getkey(void);

// Show a message until the next key is pressed
void ui_message(int color, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Print a text with exactly the given width. If it is too long the end is cut off, 
// or the start if keepend is set (useful for paths)
void ui_text(int y, int x, int width, const char *text, int color, bool reverse, bool keepend);

// Ask a yes/no question
bool ui_confirm(const char *question);

// Ask for a drive number, returns -1 if aborted
int ui_ask_drive(const char *question);

// Edit a line of text. Returns a new string, or NULL if aborted
char *ui_edit(const char *prompt, const char *value);

// Handles the cursor keys in a list of num entries. *top is the first entry shown
// returns true if the key has been used
bool ui_list_key(int key, int *pos, int num);

// make sure pos is visible
void ui_list_scroll(int pos, int *top, int num, int height);

#endif
