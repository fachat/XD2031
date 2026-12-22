/****************************************************************************

    Unit tests for firmware code that can run on the PC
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

#include "packet.h"
#include "wireformat.h"
#include "charconvert.h"
#include "provider.h"
#include "name.h"
#include "dirconverter.h"
#include "ff.h"
#include "diskio.h"
#include "fat_provider.h"

static void eq(const char *name, int is, int shouldbe) {
	if (is != shouldbe) {
		mu_info("Assert '%s' failed - is %d, should be %d\n", name, is, shouldbe);
		mu_numerr++;
	}
}

// -----------------------------------------------------------------------
// replacements for the rest of the firmware

void term_rom_printf(const char *format, ...) {
	(void) format;
}

void term_rom_puts(const char *s) {
	(void) s;
}

void term_flush(void) {
}

void debug_putc(char c) {
	(void) c;
}

void debug_putcrlf(void) {
}

void debug_dump_packet(packet_t *p) {
	(void) p;
}

DWORD get_fattime(void) {
	// 2026-12-22 12:30
	return ((DWORD)(2026 - 1980) << 25) | (12L << 21) | (22L << 16) | (12 << 11) | (30 << 5);
}

// -----------------------------------------------------------------------
// the emulated SD card, with an empty FAT16 file system of 4 MByte

#define	SECTORS		8192
#define	FATSIZE		32
#define	ROOTENTRIES	512

static uint8_t card[SECTORS][512];

static void card_format() {
	memset(card, 0, sizeof(card));
	uint8_t *b = card[0];
	b[0] = 0xeb; b[1] = 0x3c; b[2] = 0x90;
	memcpy(b+3, "XD2031  ", 8);
	b[11] = 0; b[12] = 2;			// bytes per sector
	b[13] = 1;				// sectors per cluster
	b[14] = 1;				// reserved sectors
	b[16] = 2;				// number of FATs
	b[17] = ROOTENTRIES & 255; b[18] = ROOTENTRIES >> 8;
	b[19] = SECTORS & 255; b[20] = SECTORS >> 8;
	b[21] = 0xf8;
	b[22] = FATSIZE;
	b[38] = 0x29;
	memcpy(b+43, "NO NAME    FAT16   ", 19);
	b[510] = 0x55; b[511] = 0xaa;
	for (int i = 0; i < 2; i++) {
		uint8_t *fat = card[1 + i * FATSIZE];
		fat[0] = 0xf8; fat[1] = 0xff; fat[2] = 0xff; fat[3] = 0xff;
	}
}

DSTATUS disk_initialize(BYTE drv) {
	(void) drv;
	return 0;
}

DSTATUS disk_status(BYTE drv) {
	(void) drv;
	return 0;
}

DRESULT disk_read(BYTE drv, BYTE *buf, DWORD sector, UINT count) {
	(void) drv;
	if (sector + count > SECTORS) {
		return RES_PARERR;
	}
	memcpy(buf, card[sector], count * 512);
	return RES_OK;
}

DRESULT disk_write(BYTE drv, const BYTE *buf, DWORD sector, UINT count) {
	(void) drv;
	if (sector + count > SECTORS) {
		return RES_PARERR;
	}
	memcpy(card[sector], buf, count * 512);
	return RES_OK;
}

DRESULT disk_ioctl(BYTE drv, BYTE cmd, void *buf) {
	(void) drv;
	(void) buf;
	return cmd == CTRL_SYNC ? RES_OK : RES_PARERR;
}

// -----------------------------------------------------------------------
// call the provider as file.c and channel.c do

#define	CHAN	2

static endpoint_t ep;
static rtconfig_t rtc;
static packet_t rx;
static uint8_t rxbuf[128];
static uint8_t txbuf[128];
static int num_callbacks;

static uint8_t callback(int8_t channelno, int8_t errnum, packet_t *p) {
	eq("channel", channelno, CHAN);
	num_callbacks++;
	(void) errnum;
	(void) p;
	return 0;
}

static void check_callback() {
	eq("one callback", num_callbacks, 1);
	num_callbacks = 0;
}

// send a command with names, and return the error number
static int command(uint8_t type, const char *line, uint8_t parsehint) {
	nameinfo_t ninfo;
	strcpy((char*) txbuf, line);
	parse_filename(txbuf, strlen(line), sizeof(txbuf), &ninfo, parsehint);
	int len = assemble_filename_packet(txbuf, &ninfo);

	packet_t tx;
	packet_init(&tx, len, txbuf);
	packet_set_filled(&tx, CHAN, type, len);
	packet_init(&rx, 5, rxbuf);
	memset(rxbuf, 0xff, sizeof(rxbuf));
	ep.provider->submit_call_cmd(ep.provdata, CHAN, &tx, &rx, &rtc, callback);
	check_callback();
	return rxbuf[0];
}

static int cmd(uint8_t type, const char *line) {
	return command(type, line, PARSEHINT_COMMAND);
}

static int data(uint8_t type, const char *buf, int len) {
	packet_t tx;
	memcpy(txbuf, buf, len);
	packet_init(&tx, sizeof(txbuf), txbuf);
	packet_set_filled(&tx, CHAN, type, len);
	if (type == FS_WRITE || type == FS_WRITE_EOF) {
		// written from and replied in the same packet
		rx = tx;
	} else {
		packet_init(&rx, 100, rxbuf);
	}
	ep.provider->submit_call_data(ep.provdata, CHAN, &tx, &rx, callback);
	check_callback();
	return packet_get_type(&rx);
}

static int put(uint8_t type, const char *name, const char *contents) {
	int rv = command(type, name, 0);
	if (rv == CBM_ERROR_OK) {
		data(FS_WRITE_EOF, contents, strlen(contents));
		data(FS_CLOSE, "", 0);
		rv = rxbuf[0];
	}
	return rv;
}

static const char *get(const char *name) {
	static char result[200];
	int rv = command(FS_OPEN_RD, name, 0);
	if (rv != CBM_ERROR_OK) {
		sprintf(result, "error %d", rv);
		return result;
	}
	eq("eof", data(FS_READ, "", 0), FS_DATA_EOF);
	memcpy(result, rxbuf, rx.wp);
	result[rx.wp] = 0;
	data(FS_CLOSE, "", 0);
	return result;
}

// directory as "[drive] name name/ ."
static const char *list(const char *pattern) {
	static char result[500];
	char *p = result;
	*p = 0;
	int rv = command(FS_OPEN_DR, pattern, PARSEHINT_LOAD);
	if (rv != CBM_ERROR_OK) {
		sprintf(result, "error %d", rv);
		return result;
	}
	int type = 0;
	for (int i = 0; i < 20 && type != FS_DATA_EOF; i++) {
		memset(rxbuf, 0, sizeof(rxbuf));
		type = data(FS_READ, "", 0);
		if (rx.wp == 0) {
			continue;
		}
		switch (rxbuf[FS_DIR_MODE]) {
		case FS_DIR_MOD_NAM: p += sprintf(p, "[%d] ", rxbuf[FS_DIR_LEN]); break;
		case FS_DIR_MOD_FIL: p += sprintf(p, "%s ", rxbuf + FS_DIR_NAME); break;
		case FS_DIR_MOD_DIR: p += sprintf(p, "%s/ ", rxbuf + FS_DIR_NAME); break;
		case FS_DIR_MOD_FRE: p += sprintf(p, "."); break;
		}
	}
	data(FS_CLOSE, "", 0);
	return result;
}

static void sdcard() {
	card_format();
	memset(&rtc, 0, sizeof(rtc));
	ep.provider = &fat_provider;
	ep.provdata = fat_provider.prov_assign(3, "/");
	mu_assert_info("assign", ep.provdata != NULL);

	eq("write", put(FS_OPEN_WR, "3:hello", "Hello World"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get("3:hello"), "Hello World");
	eq("exists", put(FS_OPEN_WR, "3:hello", "x"), CBM_ERROR_FILE_EXISTS);
	eq("append", put(FS_OPEN_AP, "3:hello", "!"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get("3:hello"), "Hello World!");
	eq("overwrite", put(FS_OPEN_OW, "@3:hello", "new"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get("3:hello"), "new");
	// with a file type, i.e. with an option string
	eq("with type", put(FS_OPEN_WR, "3:typed,S,W", "seq"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get("3:typed"), "seq");
	mu_assert_info_str_eq("read with type", get("3:typed,S"), "seq");
	mu_assert_info_str_eq("missing", get("3:nofile"), "error 62");

	mu_assert_info_str_eq("list", list("$3"), "[3] hello typed .");
	mu_assert_info_str_eq("list some", list("$3:h*"), "[3] hello .");
	// characters behind the '*' are only used with advanced wildcards
	mu_assert_info_str_eq("wildcard", list("$3:*x"), "[3] hello typed .");
	rtc.advanced_wildcards = true;
	mu_assert_info_str_eq("advanced wildcard", list("$3:*d"), "[3] typed .");
	rtc.advanced_wildcards = false;

	eq("rename", cmd(FS_MOVE, "R3:renamed=hello"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read", get("3:renamed"), "new");
	eq("rename to existing", cmd(FS_MOVE, "R3:typed=renamed"), CBM_ERROR_FILE_EXISTS);
	eq("rename missing", cmd(FS_MOVE, "R3:other=nofile"), CBM_ERROR_FILE_NOT_FOUND);

	eq("mkdir", cmd(FS_MKDIR, "MD3:sub"), CBM_ERROR_OK);
	eq("write in sub", put(FS_OPEN_WR, "3:sub/deep", "deep"), CBM_ERROR_OK);
	mu_assert_info_str_eq("list", list("$3:sub/d*"), "[3] deep .");
	eq("cd", cmd(FS_CHDIR, "CD3:sub"), CBM_ERROR_OK);
	mu_assert_info_str_eq("read in sub", get("3:deep"), "deep");
	eq("cd ..", cmd(FS_CHDIR, "CD3:.."), CBM_ERROR_OK);
	mu_assert_info_str_eq("list", list("$3"), "[3] sub/ typed renamed .");

	eq("scratch", cmd(FS_DELETE, "S3:sub/d*"), CBM_ERROR_SCRATCHED);
	eq("files", rxbuf[1], 1);
	eq("rmdir", cmd(FS_RMDIR, "RD3:sub"), CBM_ERROR_OK);
	eq("scratch two", cmd(FS_DELETE, "S3:typed,ren*"), CBM_ERROR_SCRATCHED);
	eq("files", rxbuf[1], 2);
	mu_assert_info_str_eq("empty", list("$3"), "[3] .");
}

// -----------------------------------------------------------------------
// directory converter

static charset_t ascii(void *data) {
	(void) data;
	return CHARSET_ASCII;
}

static provider_t dir_provider = { .charset = ascii };
static endpoint_t dir_ep = { .provider = &dir_provider };

// convert an entry to a BASIC line, and return the line number. The rest is in line
static char line[100];
static int linelen;

static int convert(uint8_t mode, uint8_t attr, uint32_t size, const char *name) {
	uint8_t buf[100];
	packet_t p;
	packet_init(&p, sizeof(buf), buf);
	memset(buf, 0, sizeof(buf));
	buf[FS_DIR_LEN] = size;
	buf[FS_DIR_LEN+1] = size >> 8;
	buf[FS_DIR_LEN+2] = size >> 16;
	buf[FS_DIR_LEN+3] = size >> 24;
	buf[FS_DIR_ATTR] = attr;
	buf[FS_DIR_MODE] = mode;
	strcpy((char*) buf + FS_DIR_NAME, name);
	packet_set_filled(&p, 0, FS_DATA, FS_DIR_NAME + strlen(name) + 1);
	// the drive used to open the directory must not matter
	eq("convert", directory_converter(&dir_ep, &p, 7), 0);

	uint8_t *b = buf;
	linelen = p.wp;
	if (mode == FS_DIR_MOD_NAM) {
		eq("load address", b[0] | (b[1] << 8), 0x0401);
		b += 2;
		linelen -= 2;
	}
	memcpy(line, b + 4, linelen - 4);
	return b[2] | (b[3] << 8);
}

// note: lower case ASCII letters are the codes of the upper case letters in PETSCII
static void dir_header() {
	eq("drive", convert(FS_DIR_MOD_NAM, 0, 1, "title           01 2a"), 1);
	mu_assert_info_str_eq("header", line, "\x12\"TITLE           \" 01 2A");
	int len = linelen;
	eq("drive", convert(FS_DIR_MOD_NAS, 0, 0, "title           01 2a"), 0);
	mu_assert_info_str_eq("second header", line, "\x12\"TITLE           \" 01 2A  ");
	eq("second header length", linelen, len + 2);
}

static void dir_footer() {
	eq("blocks", convert(FS_DIR_MOD_FRE, FS_DIR_ATTR_ESTIMATE, 664 * 256, ""), 664);
	int len = linelen;
	eq("end bytes", line[linelen - 5] | line[linelen - 6], 0);
	eq("blocks", convert(FS_DIR_MOD_FRS, FS_DIR_ATTR_ESTIMATE, 664 * 256, ""), 664);
	eq("same length", linelen, len);
	eq("no end bytes", line[linelen - 7], ' ');
}

static void dir_blocks() {
	// real sizes are in 254 byte blocks
	static const int blocks[] = { 1, 2, 9, 10, 127, 128, 129, 255, 256, 257, 659, 664, 4133, 65000 };
	for (unsigned int i = 0; i < sizeof(blocks)/sizeof(blocks[0]); i++) {
		eq("full blocks", convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG, blocks[i] * 254, "x"), blocks[i]);
	}
	eq("empty", convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG, 0, "x"), 0);
	eq("one byte", convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG, 1, "x"), 1);
	eq("one more", convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG, 255, "x"), 2);
	eq("too large", convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG, 0xffffffff, "x"), 65535);
}

static void dir_files() {
	convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_SEQ, 254, "name");
	mu_assert_info_str_eq("seq", line, "   \"NAME\"             SEQ  ");
	convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG | FS_DIR_ATTR_LOCKED | FS_DIR_ATTR_SPLAT, 254, "name");
	mu_assert_info_str_eq("locked and open", line, "   \"NAME\"            *PRG< ");
	convert(FS_DIR_MOD_DIR, 0, 0, "sub");
	mu_assert_info_str_eq("directory", line, "   \"SUB\"              DIR  ");
	// cut to 16 characters
	convert(FS_DIR_MOD_FIL, FS_DIR_TYPE_PRG, 254, "abcdefghijklmnopqrstuvwxyz");
	mu_assert_info_str_eq("long name", line, "   \"ABCDEFGHIJKLMNOP\" PRG  ");
}

int main(int argc, const char *argv[]) {

	mu_init(argc, argv);

	mu_add("dir_header", dir_header);
	mu_add("dir_footer", dir_footer);
	mu_add("dir_blocks", dir_blocks);
	mu_add("dir_files", dir_files);
	mu_add("sdcard", sdcard);

	return mu_run();
}
