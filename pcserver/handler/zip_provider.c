/****************************************************************************

    xd2031 filesystem server - ZIP file handler
    Shows ZIP files as read-only directories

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
 * Files that end with ".zip" are wrapped, so they are seen as a directory.
 *
 * The central directory of the archive is read when it is opened. A file in it is completely
 * unpacked into memory when it is opened, so that seeking works for e.g. disk images in the
 * archive, and a damaged file is detected before any data is sent.
 *
 * The archive file itself stays open if it is in the file system. From all other places (disk
 * images, another ZIP file, FTP...) it is read into memory first, as there is no (reliable) seek.
 */

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <zlib.h>

#include "log.h"
#include "provider.h"
#include "handler.h"
#include "errors.h"
#include "mem.h"
#include "wireformat.h"

// limit for what is read into memory: an unpacked file, or an archive that can not be seeked
#define	MAX_MEMORY	(64l * 1024 * 1024)

// sizes of the structures in the archive, without the variable parts
#define	LOCAL_LEN	30
#define	CENTRAL_LEN	46
#define	END_LEN		22
#define	MAX_COMMENT	65535

#define	METHOD_STORED	0
#define	METHOD_DEFLATED	8

#define	FLAG_ENCRYPTED	0x0001

extern provider_t zip_provider;
extern handler_t fs_file_handler;

static handler_t zip_archive_handler;
static handler_t zip_file_handler;

// a file or directory in the archive
typedef struct {
	char *name;		// without path
	int parent;		// index of directory
	bool isdir;
	uint16_t flags;
	uint16_t method;
	uint32_t crc;
	uint32_t csize;		// compressed size
	uint32_t size;
	uint32_t offset;	// of the local header
	time_t date;
} node_t;

typedef struct {
	int refcnt;		// number of endpoints
	file_t *fp;		// archive file, or NULL if it is in memory
	uint8_t *data;		// archive in memory, or NULL
	uint32_t size;
	time_t date;
	char *location;		// where the archive is, may be NULL
	node_t *nodes;		// node 0 is the root directory
	int num;
} archive_t;

typedef struct {
	endpoint_t base;
	archive_t *arc;
	int node;		// the directory this endpoint stands for
} zip_endpoint_t;

typedef struct {
	file_t file;
	int node;
	int pos;		// next node when reading a directory
	uint8_t *data;		// contents of a file
	uint32_t datapos;
} zip_file_t;

// entry within an archive
typedef struct {
	direntry_t de;
	int node;
} zip_dirent_t;

// an archive as seen in the outer directory
typedef struct {
	direntry_t de;
	direntry_t *parent_de;
} zip_archive_dirent_t;

static registry_t endpoints;

static type_t endpoint_type = { "zip_endpoint", sizeof(zip_endpoint_t), NULL };
static type_t archive_type = { "zip_archive", sizeof(archive_t), NULL };
static type_t file_type = { "zip_file", sizeof(zip_file_t), NULL };
static type_t dirent_type = { "zip_dirent", sizeof(zip_dirent_t), NULL };
static type_t archive_dirent_type = { "zip_archive_dirent", sizeof(zip_archive_dirent_t), NULL };

// ----------------------------------------------------------------------------------
// archive file

static uint16_t get16(const uint8_t *p) {
	return p[0] | (p[1] << 8);
}

static uint32_t get32(const uint8_t *p) {
	return get16(p) | ((uint32_t) get16(p + 2) << 16);
}

// malloc() that never returns NULL for a size of zero
static void *zip_malloc(size_t size) {
	void *p = malloc(size + 1);
	if (p == NULL) {
		log_error("No memory for %zu bytes\n", size);
	}
	return p;
}

// read exactly len bytes from the current position, returns false on error
static bool read_fully(file_t *fp, uint8_t *buf, uint32_t len) {

	while (len > 0) {
		int readflag = 0;
		int n = fp->handler->readfile(fp, (char*) buf, len > 32768 ? 32768 : len, &readflag, CHARSET_ASCII);
		if (n < 0) {
			return false;
		}
		buf += n;
		len -= n;
		if (len > 0 && (n == 0 || (readflag & READFLAG_EOF))) {
			return false;
		}
	}
	return true;
}

static bool archive_read(archive_t *arc, uint32_t offset, uint8_t *buf, uint32_t len) {

	if (offset > arc->size || len > arc->size - offset) {
		return false;
	}
	if (arc->data != NULL) {
		memcpy(buf, arc->data + offset, len);
		return true;
	}
	if (arc->fp->handler->seek(arc->fp, offset, SEEKFLAG_ABS) != CBM_ERROR_OK) {
		return false;
	}
	return read_fully(arc->fp, buf, len);
}

// read the whole archive, when its size is not (exactly) known
static int archive_load(archive_t *arc, file_t *fp) {

	uint32_t alloc = 0;
	int readflag = 0;
	int idle = 0;

	arc->size = 0;
	while (!(readflag & READFLAG_EOF)) {
		if (alloc - arc->size < 4096) {
			if (alloc >= MAX_MEMORY) {
				log_error("ZIP file is too large to be read into memory\n");
				return CBM_ERROR_TOO_LARGE;
			}
			alloc = alloc ? 2 * alloc : 65536;
			uint8_t *p = realloc(arc->data, alloc);
			if (p == NULL) {
				return CBM_ERROR_TOO_LARGE;
			}
			arc->data = p;
		}
		readflag = 0;
		int n = fp->handler->readfile(fp, (char*) arc->data + arc->size, 4096, &readflag, CHARSET_ASCII);
		if (n < 0) {
			return -n;
		}
		arc->size += n;

		// FTP and HTTP return 0 as long as there is no data yet
		if (n > 0) {
			idle = 0;
		} else
		if (!(readflag & READFLAG_EOF)) {
			if (++idle > 300) {
				log_error("Timeout while reading a ZIP file\n");
				return CBM_ERROR_READ;
			}
			struct timespec ts = { 0, 10 * 1000 * 1000 };
			nanosleep(&ts, NULL);
		}
	}
	return CBM_ERROR_OK;
}

static int add_node(archive_t *arc, int *alloc, const char *name, int namelen, int parent, bool isdir) {

	if (arc->num >= *alloc) {
		int n = *alloc ? 2 * *alloc : 64;
		node_t *p = realloc(arc->nodes, n * sizeof(node_t));
		if (p == NULL) {
			return -1;
		}
		arc->nodes = p;
		*alloc = n;
	}
	node_t *node = &arc->nodes[arc->num];
	memset(node, 0, sizeof(*node));
	node->name = zip_malloc(namelen);
	if (node->name == NULL) {
		return -1;
	}
	memcpy(node->name, name, namelen);
	node->name[namelen] = 0;
	node->parent = parent;
	node->isdir = isdir;
	return arc->num++;
}

/*
 * find or create a directory. Usually the files of a directory follow each other, so check
 * the last one first
 */
static int add_dir(archive_t *arc, int *alloc, const char *name, int namelen, int parent, int last) {

	for (int i = -1; i < arc->num; i++) {
		int n = (i < 0) ? last : i;
		// go up from the last directory
		while (i < 0 && n > 0 && arc->nodes[n].parent != parent) {
			n = arc->nodes[n].parent;
		}
		node_t *node = &arc->nodes[n];
		if (n > 0 && node->isdir && node->parent == parent && (int) strlen(node->name) == namelen 
				&& !memcmp(node->name, name, namelen)) {
			return n;
		}
	}
	return add_node(arc, alloc, name, namelen, parent, true);
}

static time_t dos_date(uint16_t time, uint16_t date) {
	struct tm tm;
	memset(&tm, 0, sizeof(tm));
	tm.tm_year = (date >> 9) + 80;
	tm.tm_mon = ((date >> 5) & 15) - 1;
	tm.tm_mday = date & 31;
	tm.tm_hour = time >> 11;
	tm.tm_min = (time >> 5) & 63;
	tm.tm_sec = (time & 31) * 2;
	tm.tm_isdst = -1;
	time_t t = mktime(&tm);
	return t < 0 ? 0 : t;
}

/*
 * read the central directory. The archive may have something else in front, e.g. when it is
 * self-extracting. Then all offsets are too small.
 */
static int archive_read_dir(archive_t *arc) {

	int rv = CBM_ERROR_DIR_ERROR;
	int alloc = 0;
	int last = 0;

	if (add_node(arc, &alloc, "", 0, -1, true) < 0) {
		return CBM_ERROR_FAULT;
	}

	// find the end record, it is followed by a comment
	uint32_t taillen = arc->size < END_LEN + MAX_COMMENT ? arc->size : END_LEN + MAX_COMMENT;
	uint8_t *tail = zip_malloc(taillen);
	uint8_t *dir = NULL;
	if (tail == NULL || !archive_read(arc, arc->size - taillen, tail, taillen)) {
		goto end;
	}
	int pos;
	for (pos = (int) taillen - END_LEN; pos >= 0; pos--) {
		if (!memcmp(tail + pos, "PK\5\6", 4) && pos + END_LEN + get16(tail + pos + 20) <= (int) taillen) {
			break;
		}
	}
	if (pos < 0) {
		log_error("ZIP file has no directory\n");
		goto end;
	}
	unsigned int count = get16(tail + pos + 10);
	uint32_t dirlen = get32(tail + pos + 12);
	uint32_t diroff = get32(tail + pos + 16);
	uint32_t endpos = arc->size - taillen + pos;

	if (count == 0xffff || dirlen == 0xffffffff || diroff == 0xffffffff) {
		log_error("ZIP64 files are not supported\n");
		rv = CBM_ERROR_FILE_TYPE_MISMATCH;
		goto end;
	}
	if (dirlen > endpos || diroff > endpos - dirlen) {
		log_error("ZIP directory is damaged\n");
		goto end;
	}
	uint32_t skip = endpos - dirlen - diroff;

	dir = zip_malloc(dirlen);
	if (dir == NULL || !archive_read(arc, diroff + skip, dir, dirlen)) {
		goto end;
	}

	const uint8_t *p = dir;
	const uint8_t *end = dir + dirlen;
	for (unsigned int i = 0; i < count; i++) {
		if (end - p < CENTRAL_LEN || memcmp(p, "PK\1\2", 4)) {
			log_error("ZIP directory is damaged\n");
			goto end;
		}
		int namelen = get16(p + 28);
		int len = CENTRAL_LEN + namelen + get16(p + 30) + get16(p + 32);
		if (end - p < len) {
			log_error("ZIP directory is damaged\n");
			goto end;
		}

		// split the path
		const char *name = (const char*) p + CENTRAL_LEN;
		const char *nameend = name + namelen;
		int parent = 0;

		while (name < nameend) {
			const char *part = name;
			while (name < nameend && *name != '/' && *name != '\\') {
				name++;
			}
			int partlen = name - part;
			bool isdir = (name < nameend);
			if (isdir) {
				name++;
			}
			if (partlen == 0 || (partlen == 1 && part[0] == '.')) {
				continue;
			}
			if ((partlen == 2 && part[0] == '.' && part[1] == '.') || memchr(part, 0, partlen)) {
				log_warn("Ignoring ZIP entry with an illegal name\n");
				break;
			}
			if (isdir) {
				parent = add_dir(arc, &alloc, part, partlen, parent, last);
				if (parent < 0) {
					rv = CBM_ERROR_FAULT;
					goto end;
				}
				last = parent;
				if (arc->nodes[parent].date == 0) {
					arc->nodes[parent].date = dos_date(get16(p + 12), get16(p + 14));
				}
				continue;
			}
			int n = add_node(arc, &alloc, part, partlen, parent, false);
			if (n < 0) {
				rv = CBM_ERROR_FAULT;
				goto end;
			}
			node_t *node = &arc->nodes[n];
			node->flags = get16(p + 8);
			node->method = get16(p + 10);
			node->date = dos_date(get16(p + 12), get16(p + 14));
			node->crc = get32(p + 16);
			node->csize = get32(p + 20);
			node->size = get32(p + 24);
			node->offset = get32(p + 42) + skip;
		}
		p += len;
	}
	log_debug("ZIP file has %d entries\n", arc->num - 1);
	rv = CBM_ERROR_OK;
end:
	free(dir);
	free(tail);
	return rv;
}

// unpack a file into memory; returned in *out
static int archive_unpack(archive_t *arc, const node_t *node, uint8_t **out) {

	uint8_t hdr[LOCAL_LEN];

	*out = NULL;

	if ((node->flags & FLAG_ENCRYPTED) 
			|| (node->method != METHOD_STORED && node->method != METHOD_DEFLATED)) {
		log_error("ZIP entry '%s' is encrypted, or uses the unknown compression %d\n", node->name, 
				node->method);
		return CBM_ERROR_FILE_TYPE_MISMATCH;
	}
	if (node->size > MAX_MEMORY) {
		log_error("ZIP entry '%s' is too large\n", node->name);
		return CBM_ERROR_TOO_LARGE;
	}
	if (!archive_read(arc, node->offset, hdr, LOCAL_LEN) || memcmp(hdr, "PK\3\4", 4)) {
		log_error("ZIP entry '%s' is damaged\n", node->name);
		return CBM_ERROR_READ;
	}
	uint32_t offset = node->offset + LOCAL_LEN + get16(hdr + 26) + get16(hdr + 28);

	if (offset > arc->size || node->csize > arc->size - offset
			|| (node->method == METHOD_STORED && node->csize != node->size)) {
		log_error("ZIP entry '%s' is damaged\n", node->name);
		return CBM_ERROR_READ;
	}

	bool ok = false;
	uint8_t *data = zip_malloc(node->size);
	uint8_t *packed = NULL;

	if (data == NULL) {
		return CBM_ERROR_TOO_LARGE;
	}
	if (node->method == METHOD_STORED) {
		ok = archive_read(arc, offset, data, node->size);
	} else {
		packed = zip_malloc(node->csize);
		if (packed != NULL && archive_read(arc, offset, packed, node->csize)) {
			z_stream z;
			memset(&z, 0, sizeof(z));
			// negative: no zlib header
			if (inflateInit2(&z, -MAX_WBITS) == Z_OK) {
				z.next_in = packed;
				z.avail_in = node->csize;
				z.next_out = data;
				// one more, to detect when there is too much
				z.avail_out = node->size + 1;
				ok = (inflate(&z, Z_FINISH) == Z_STREAM_END && z.total_out == node->size);
				inflateEnd(&z);
			}
		}
		free(packed);
	}
	if (ok && crc32(crc32(0, NULL, 0), data, node->size) != node->crc) {
		ok = false;
	}
	if (!ok) {
		log_error("ZIP entry '%s' is damaged\n", node->name);
		free(data);
		return CBM_ERROR_READ;
	}
	*out = data;
	return CBM_ERROR_OK;
}

static void archive_free(archive_t *arc) {

	if (arc->fp != NULL) {
		arc->fp->handler->fclose(arc->fp, NULL, NULL);
	}
	for (int i = 0; i < arc->num; i++) {
		free(arc->nodes[i].name);
	}
	free(arc->nodes);
	free(arc->data);
	mem_free(arc->location);
	mem_free(arc);
}

// takes over the open archive file fp, also on error
static int archive_open(file_t *fp, direntry_t *dirent, archive_t **outarc) {

	int rv = CBM_ERROR_OK;
	archive_t *arc = mem_alloc(&archive_type);

	arc->refcnt = 0;
	arc->fp = NULL;
	arc->data = NULL;
	arc->size = dirent->handler->realsize2(dirent);
	arc->date = dirent->moddate;
	arc->nodes = NULL;
	arc->num = 0;
	arc->location = fp->handler->location ? fp->handler->location(fp) : NULL;

	if (fp->handler == &fs_file_handler) {
		arc->fp = fp;
	} else {
		rv = archive_load(arc, fp);
		fp->handler->fclose(fp, NULL, NULL);
	}
	if (rv == CBM_ERROR_OK) {
		rv = archive_read_dir(arc);
	}
	if (rv != CBM_ERROR_OK) {
		archive_free(arc);
		arc = NULL;
	}
	*outarc = arc;
	return rv;
}

// ----------------------------------------------------------------------------------
// endpoints. All endpoints of the same archive share the archive_t

static endpoint_t *new_endpoint(archive_t *arc, int node) {

	zip_endpoint_t *ep = mem_alloc(&endpoint_type);

	reg_init(&ep->base.files, "zip_endpoint_files", 16);
	ep->base.ptype = &zip_provider;
	ep->base.is_assigned = 0;
	ep->base.is_temporary = 1;
	ep->arc = arc;
	ep->node = node;
	arc->refcnt++;

	reg_append(&endpoints, ep);

	return (endpoint_t*) ep;
}

static void free_endpoint(endpoint_t *ep) {

	zip_endpoint_t *zep = (zip_endpoint_t*) ep;

	if (reg_size(&ep->files) || ep->is_assigned > 0) {
		log_warn("zip: trying to free endpoint %p that is still in use\n", ep);
		return;
	}
	reg_remove(&endpoints, ep);
	reg_free(&ep->files, NULL);

	if (--zep->arc->refcnt == 0) {
		archive_free(zep->arc);
	}
	mem_free(ep);
}

static void zip_freeep(endpoint_t *ep) {

	if (ep->is_assigned > 0) {
		ep->is_assigned--;
	}
	// otherwise it is freed when the last file is closed
	if (ep->is_assigned == 0 && reg_size(&ep->files) == 0) {
		free_endpoint(ep);
	}
}

static zip_file_t *new_file(endpoint_t *ep, int n) {

	node_t *node = &((zip_endpoint_t*) ep)->arc->nodes[n];
	zip_file_t *file = mem_alloc(&file_type);

	memset(file, 0, sizeof(*file));
	file->file.handler = &zip_file_handler;
	file->file.endpoint = ep;
	file->file.isdir = node->isdir;
	file->file.dirstate = node->isdir ? DIRSTATE_FIRST : DIRSTATE_NONE;
	file->file.seekable = !node->isdir;
	file->file.filesize = node->size;
	file->file.lastmod = node->date;
	file->file.type = FS_DIR_TYPE_PRG;
	file->file.attr = FS_DIR_ATTR_LOCKED;
	file->file.filename = mem_alloc_str2(n ? node->name : "/", "zip_file_name");
	file->node = n;
	file->pos = 1;

	// this keeps the endpoint as long as the file is open
	reg_append(&ep->files, file);

	return file;
}

static file_t *zip_root(endpoint_t *ep) {
	return (file_t*) new_file(ep, ((zip_endpoint_t*) ep)->node);
}

static int zip_fclose(file_t *fp, char *outbuf, int *outlen) {

	(void) outbuf;

	zip_file_t *file = (zip_file_t*) fp;
	endpoint_t *ep = fp->endpoint;

	if (outlen != NULL) {
		*outlen = 0;
	}
	reg_remove(&ep->files, file);
	free(file->data);
	mem_free(fp->filename);
	mem_free(file);

	if (reg_size(&ep->files) == 0 && ep->is_assigned == 0) {
		free_endpoint(ep);
	}
	return CBM_ERROR_OK;
}

static int zip_to_endpoint(file_t *fp, endpoint_t **outep) {

	if (fp->handler != &zip_file_handler || !fp->isdir) {
		log_error("Wrong file type (unexpected)\n");
		return CBM_ERROR_FAULT;
	}

	zip_endpoint_t *ep = (zip_endpoint_t*) fp->endpoint;
	int node = ((zip_file_t*) fp)->node;

	if (node == ep->node) {
		// prevent it from being freed here
		ep->base.is_assigned++;
		zip_fclose(fp, NULL, NULL);
		ep->base.is_assigned--;
		*outep = (endpoint_t*) ep;
	} else {
		*outep = new_endpoint(ep->arc, node);
		zip_fclose(fp, NULL, NULL);
	}
	return CBM_ERROR_OK;
}

// path within the archive, starting with "/"; empty for the root
static char *node_location(archive_t *arc, int n) {

	if (arc->location == NULL) {
		return NULL;
	}
	if (n <= 0) {
		return mem_alloc_str2(arc->location, "zip_location");
	}
	char *path = node_location(arc, arc->nodes[n].parent);
	mem_append_str2(&path, "/", arc->nodes[n].name);
	return path;
}

static char *zip_ep_location(endpoint_t *ep) {
	return node_location(((zip_endpoint_t*) ep)->arc, ((zip_endpoint_t*) ep)->node);
}

static char *zip_file_location(file_t *fp) {
	return node_location(((zip_endpoint_t*) fp->endpoint)->arc, ((zip_file_t*) fp)->node);
}

// ----------------------------------------------------------------------------------
// the archive in the outer directory

static int zip_wrap(direntry_t *dirent, direntry_t **outde) {

	*outde = NULL;

	if (dirent->mode != FS_DIR_MOD_FIL || dirent->name == NULL) {
		return CBM_ERROR_OK;
	}

	char *name = conv_name_alloc((const char*) dirent->name, dirent->cset, CHARSET_ASCII);
	int len = strlen(name);
	bool match = len > 4 && !strcasecmp(name + len - 4, ".zip");
	mem_free(name);

	if (!match) {
		return CBM_ERROR_OK;
	}

	// Check the contents, so that other files can still be used as a file. Not with FTP, HTTP...,
	// as this would need a connection for each of the ZIP files in a directory
	provider_t *prov = dirent->parent ? dirent->parent->endpoint->ptype : NULL;

	if (!provider_is_remote(prov)) {
		openpars_t pars;
		file_t *fp = NULL;
		uint8_t magic[4];

		openpars_init_options(&pars);
		if (dirent->handler->open2(dirent, &pars, FS_OPEN_RD, &fp) != CBM_ERROR_OK || fp == NULL) {
			return CBM_ERROR_OK;
		}
		match = read_fully(fp, magic, 4) && (!memcmp(magic, "PK\3\4", 4) || !memcmp(magic, "PK\5\6", 4));
		fp->handler->fclose(fp, NULL, NULL);

		if (!match) {
			log_info("'%s' is not a ZIP file\n", dirent->name);
			return CBM_ERROR_OK;
		}
	}

	zip_archive_dirent_t *de = mem_alloc(&archive_dirent_type);

	de->de = *dirent;
	de->de.parent = NULL;
	de->de.handler = &zip_archive_handler;
	de->de.recordlen = 0;
	de->de.mode = FS_DIR_MOD_DIR;
	de->de.attr = FS_DIR_ATTR_LOCKED;
	de->de.type = FS_DIR_TYPE_DEL;
	// cut off the extension, as with disk images
	de->de.name = (uint8_t*) mem_alloc_str2((const char*) dirent->name, "zip_archive_name");
	de->de.name[len - 4] = 0;
	de->parent_de = dirent;

	*outde = (direntry_t*) de;
	return CBM_ERROR_OK;
}

static int zip_archive_declose(direntry_t *dirent) {

	direntry_t *parent = ((zip_archive_dirent_t*) dirent)->parent_de;

	parent->handler->declose(parent);
	mem_free(dirent->name);
	mem_free(dirent);
	return CBM_ERROR_OK;
}

static int zip_archive_open2(direntry_t *dirent, openpars_t *pars, int opentype, file_t **outfp) {

	(void) pars;

	direntry_t *parent = ((zip_archive_dirent_t*) dirent)->parent_de;
	openpars_t arcpars;
	file_t *fp = NULL;

	*outfp = NULL;
	if (opentype != FS_OPEN_DR) {
		// is seen as a directory, so it can not be read or written as a file
		return CBM_ERROR_FILE_TYPE_MISMATCH;
	}

	openpars_init_options(&arcpars);
	int rv = parent->handler->open2(parent, &arcpars, FS_OPEN_RD, &fp);
	if (rv != CBM_ERROR_OK) {
		return rv;
	}

	// share an archive that is already open, unless the file has been changed
	archive_t *arc = NULL;
	zip_endpoint_t *ep;
	for (int i = 0; arc == NULL && (ep = reg_get(&endpoints, i)) != NULL; i++) {
		archive_t *a = ep->arc;
		if (a->fp != NULL && a->size == parent->handler->realsize2(parent) && a->date == parent->moddate
				&& !a->fp->handler->equals(a->fp, fp)) {
			arc = a;
		}
	}
	if (arc != NULL) {
		fp->handler->fclose(fp, NULL, NULL);
	} else {
		rv = archive_open(fp, parent, &arc);
	}
	if (rv == CBM_ERROR_OK) {
		*outfp = zip_root(new_endpoint(arc, 0));
	}
	return rv;
}

// ----------------------------------------------------------------------------------
// files and directories in the archive

static zip_dirent_t *new_dirent(file_t *dir, int mode) {

	zip_dirent_t *de = mem_alloc(&dirent_type);

	memset(de, 0, sizeof(*de));
	de->de.handler = &zip_file_handler;
	de->de.parent = dir;
	de->de.mode = mode;
	de->de.cset = CHARSET_ASCII;
	return de;
}

static int zip_direntry2(file_t *dir, direntry_t **outde, int isdirscan, int *readflag, 
			const char *preview, charset_t cset) {
	(void) preview;
	(void) cset;

	zip_file_t *file = (zip_file_t*) dir;
	archive_t *arc = ((zip_endpoint_t*) dir->endpoint)->arc;

	*outde = NULL;
	*readflag = READFLAG_DENTRY;

	if (!dir->isdir) {
		return CBM_ERROR_FAULT;
	}

	if (isdirscan && dir->dirstate == DIRSTATE_FIRST) {
		// the name of the directory. For the archive itself it is only in the location
		const char *name = arc->nodes[file->node].name;
		if (file->node == 0 && arc->location != NULL) {
			const char *p = strrchr(arc->location, '/');
			name = p ? p + 1 : arc->location;
		}
		char header[17];
		snprintf(header, sizeof(header), "%-16.16s", name);

		zip_dirent_t *de = new_dirent(dir, FS_DIR_MOD_NAM);
		de->de.name = (uint8_t*) mem_alloc_str2(header, "zip_header");
		dir->dirstate = DIRSTATE_ENTRIES;
		*outde = (direntry_t*) de;
		return CBM_ERROR_OK;
	}

	while (file->pos < arc->num) {
		int n = file->pos++;
		node_t *node = &arc->nodes[n];
		if (node->parent == file->node) {
			zip_dirent_t *de = new_dirent(dir, node->isdir ? FS_DIR_MOD_DIR : FS_DIR_MOD_FIL);
			de->node = n;
			de->de.name = (uint8_t*) mem_alloc_str2(node->name, "zip_dirent_name");
			de->de.size = node->size;
			de->de.moddate = node->date;
			de->de.type = FS_DIR_TYPE_PRG;
			de->de.attr = FS_DIR_ATTR_LOCKED | (node->isdir ? 0 : FS_DIR_ATTR_SEEK);
			*outde = (direntry_t*) de;
			return CBM_ERROR_OK;
		}
	}
	if (!isdirscan) {
		return CBM_ERROR_FILE_NOT_FOUND;
	}

	// there never are any blocks free
	*outde = (direntry_t*) new_dirent(dir, FS_DIR_MOD_FRE);
	*readflag = READFLAG_EOF;
	return CBM_ERROR_OK;
}

static int zip_declose(direntry_t *de) {
	mem_free(de->name);
	mem_free(de);
	return CBM_ERROR_OK;
}

static int zip_open2(direntry_t *dirent, openpars_t *pars, int opentype, file_t **outfp) {

	(void) pars;

	endpoint_t *ep = dirent->parent->endpoint;
	archive_t *arc = ((zip_endpoint_t*) ep)->arc;
	int n = ((zip_dirent_t*) dirent)->node;
	node_t *node = &arc->nodes[n];

	*outfp = NULL;

	if (opentype != FS_OPEN_RD && opentype != FS_OPEN_DR) {
		return CBM_ERROR_WRITE_PROTECT;
	}
	if (node->isdir != (opentype == FS_OPEN_DR)) {
		return CBM_ERROR_FILE_TYPE_MISMATCH;
	}

	uint8_t *data = NULL;
	if (!node->isdir) {
		int rv = archive_unpack(arc, node, &data);
		if (rv != CBM_ERROR_OK) {
			return rv;
		}
	}
	zip_file_t *file = new_file(ep, n);
	file->data = data;
	*outfp = (file_t*) file;
	return CBM_ERROR_OK;
}

static int zip_seek(file_t *fp, long position, int flag) {

	long size = fp->filesize;

	if (flag == SEEKFLAG_END) {
		position += size;
	}
	if (fp->isdir || position < 0 || position > size) {
		return CBM_ERROR_RECORD_NOT_PRESENT;
	}
	((zip_file_t*) fp)->datapos = position;
	return CBM_ERROR_OK;
}

static int zip_readfile(file_t *fp, char *buf, int len, int *readflag, charset_t outcset) {

	(void) outcset;
	zip_file_t *file = (zip_file_t*) fp;

	if (fp->isdir) {
		return -CBM_ERROR_FAULT;
	}
	uint32_t rest = fp->filesize - file->datapos;
	if ((uint32_t) len > rest) {
		len = rest;
	}
	memcpy(buf, file->data + file->datapos, len);
	file->datapos += len;
	if (file->datapos >= fp->filesize) {
		*readflag = READFLAG_EOF;
	}
	return len;
}

static int zip_equals(file_t *thisfile, file_t *otherfile) {

	if (otherfile->handler != &zip_file_handler) {
		return 1;
	}
	return ((zip_endpoint_t*) thisfile->endpoint)->arc == ((zip_endpoint_t*) otherfile->endpoint)->arc
		&& ((zip_file_t*) thisfile)->node == ((zip_file_t*) otherfile)->node ? 0 : 1;
}

static int zip_protected(direntry_t *dirent) {
	(void) dirent;
	return CBM_ERROR_WRITE_PROTECT;
}

static int zip_mkdir(file_t *dir, const char *name, charset_t cset, openpars_t *pars) {
	(void) dir;
	(void) name;
	(void) cset;
	(void) pars;
	return CBM_ERROR_WRITE_PROTECT;
}

static int zip_move2(direntry_t *dirent, file_t *todir, const char *toname, charset_t cset) {
	(void) dirent;
	(void) todir;
	(void) toname;
	(void) cset;
	return CBM_ERROR_WRITE_PROTECT;
}

// ----------------------------------------------------------------------------------

static void zip_init(void) {

	reg_init(&endpoints, "zip_endpoints", 10);

	provider_register(&zip_provider);

	handler_register(&zip_archive_handler);
	handler_set_defaults(&zip_file_handler);
}

static void zip_free_file(registry_t *reg, void *en) {
	(void) reg;
	((file_t*) en)->handler->fclose((file_t*) en, NULL, NULL);
}

static void zip_free(void) {

	endpoint_t *ep;

	while ((ep = reg_get(&endpoints, 0)) != NULL) {
		// make sure it is only freed below
		ep->is_assigned = 1;
		file_t *fp;
		while ((fp = reg_get(&ep->files, 0)) != NULL) {
			zip_free_file(&ep->files, fp);
		}
		ep->is_assigned = 0;
		free_endpoint(ep);
	}
	reg_free(&endpoints, NULL);
}

static void zip_dump(int indent) {

	const char *prefix = dump_indent(indent);
	zip_endpoint_t *ep;

	log_debug("%s// zip files\n", prefix);
	log_debug("%sendpoints={\n", prefix);
	for (int i = 0; (ep = reg_get(&endpoints, i)) != NULL; i++) {
		log_debug("%s  // endpoint %p\n", prefix, ep);
		log_debug("%s  {\n", prefix);
		log_debug("%s    is_assigned='%d';\n", prefix, ep->base.is_assigned);
		log_debug("%s    archive='%s'; // %p, %d endpoints\n", prefix, 
					ep->arc->location ? ep->arc->location : "?", ep->arc, ep->arc->refcnt);
		log_debug("%s    directory='%s';\n", prefix, ep->arc->nodes[ep->node].name);
		log_debug("%s    open_files='%d';\n", prefix, reg_size(&ep->base.files));
		log_debug("%s  }\n", prefix);
	}
	log_debug("%s}\n", prefix);
}

// handler for the archive as entry in the outer directory
static handler_t zip_archive_handler = {
	.name = "zip_archive_handler",
	.wrap = zip_wrap,
	.declose = zip_archive_declose,
	.open2 = zip_archive_open2,
	.scratch2 = zip_protected,
	.rmdir2 = zip_protected,
};

// handler for everything in the archive; the rest are the defaults that return an error
static handler_t zip_file_handler = {
	.name = "zip_file_handler",
	.fclose = zip_fclose,
	.declose = zip_declose,
	.open2 = zip_open2,
	.seek = zip_seek,
	.readfile = zip_readfile,
	.direntry2 = zip_direntry2,
	.equals = zip_equals,
	.scratch2 = zip_protected,
	.mkdir = zip_mkdir,
	.rmdir2 = zip_protected,
	.move2 = zip_move2,
	.location = zip_file_location,
};

provider_t zip_provider = {
	.name = "zip",
	.native_charset = CHARSET_ASCII_NAME,
	.flat = false,
	.init = zip_init,
	.free = zip_free,
	.to_endpoint = zip_to_endpoint,
	.freeep = zip_freeep,
	.root = zip_root,
	.dump = zip_dump,
	.location = zip_ep_location,
};
