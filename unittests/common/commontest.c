/****************************************************************************

    Unit tests for character set and channel code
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

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>

#include "myunit.h"

#include "mem.h"
#include "log.h"
#include "charconvert.h"
#include "provider.h"
#include "channel.h"

static void charset_names() {
	mu_assert_info("ASCII", cconv_getcharset(CHARSET_ASCII_NAME) == CHARSET_ASCII);
	mu_assert_info("PETSCII", cconv_getcharset(CHARSET_PETSCII_NAME) == CHARSET_PETSCII);
	mu_assert_info("unknown", cconv_getcharset("KLINGON") < 0);
	mu_assert_info("name of unknown", cconv_charsetname(-1) == NULL);
}

static void check_scan(const char *pattern, charset_t cset, const char *expected, bool expected_match) {
	bool matched = false;
	mu_assert_info_str_eq("scan", cconv_scan(pattern, cset, '/', "*?", &matched), expected);
	mu_assert_info("matched", matched == expected_match);
}

static void charset_scan() {
	check_scan("dir/file", CHARSET_ASCII, "file", false);
	check_scan("file", CHARSET_ASCII, NULL, false);
	check_scan("", CHARSET_ASCII, NULL, false);
	check_scan("d*/file", CHARSET_ASCII, "file", true);
	// only look at the first part
	check_scan("dir/f*", CHARSET_ASCII, "f*", false);
	check_scan("dir/file", CHARSET_PETSCII, "file", false);
	// result of an unknown charset name
	check_scan("dir/file", -1, "file", false);
	check_scan("dir/file", 99, "file", false);
}

// -----------------------------------------------------------------------

static int num_closed;

static int count_fclose(file_t *file, char *buf, int *len) {
	(void) file;
	(void) buf;
	(void) len;
	num_closed++;
	return 0;
}

static void channels() {
	handler_t handler;
	file_t file;
	memset(&handler, 0, sizeof(handler));
	memset(&file, 0, sizeof(file));
	handler.fclose = count_fclose;
	file.handler = &handler;
	num_closed = 0;

	channel_init();
	mu_assert_info("not there", channel_get(3) == NULL);

	for (int i = 0; i < MAX_NUMBER_OF_ENDPOINTS; i++) {
		mu_assert_info("set", channel_set(i, &file));
	}
	mu_assert_info("table is full", !channel_set(100, &file));
	mu_assert_info("not set", channel_get(100) == NULL);

	// a leftover file is closed and replaced
	mu_assert_info("replace in full table", channel_set(3, &file));
	mu_assert_info("closed", num_closed == 1);

	// must not use the free slot, and thus have the channel twice
	channel_free(0);
	mu_assert_info("replace with free slot", channel_set(3, NULL));
	mu_assert_info("closed", num_closed == 2);
	channel_free(3);
	mu_assert_info("only once in the table", channel_get(3) == NULL);
}

int main(int argc, const char *argv[]) {

	mu_init(argc, argv);

	mem_init();

	mu_add("charset_names", charset_names);
	mu_add("charset_scan", charset_scan);
	mu_add("channels", channels);

	int number_failed = mu_run();

	return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
