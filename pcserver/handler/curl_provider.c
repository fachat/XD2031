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

/*
 * This file is a curl provider implementation, to be
 * used with the FSTCP program on an OS/A65 computer. 
 *
 * In this file the actual command work is done for the 
 * curl-library-based internet access filesystem.
 */

#define DEBUG_CURL

#include "os.h"

#include <curl/curl.h>
#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdbool.h>


#include "wireformat.h"
#include "provider.h"
#include "handler.h"
#include "log.h"
#include "filetypes.h"
#include "dir.h"


#define	MAX_BUFFER_SIZE	64

#define	MAX_PROTO_SIZE	11	// max length of "<proto>://", like "webdavs://", plus one "/" path separator

#define	MAX_SESSIONS	10

extern provider_t ftp_provider;
extern provider_t ftps_provider;
extern provider_t sftp_provider;
extern provider_t http_provider;
extern provider_t https_provider;

static handler_t curl_file_handler;

// has init been done?
static int curl_init_done = 0;
// list of endpoints
static registry_t endpoints;

static int curl_fclose(file_t *fp, char *outbuf, int *outlen);
void curl_pfree(endpoint_t *ep);

typedef enum {
	PROTO_FTP,
	PROTO_FTPS,
	PROTO_SFTP,
	PROTO_HTTP,
	PROTO_HTTPS
} proto_t;

struct curl_endpoint_t;

typedef struct curl_file_s curl_file_t;

struct curl_file_s {
	file_t	file;			// embedded
	int	chan;			// channel
	CURL 	*session;		// curl session info
	CURLM 	*multi;			// curl session info
	char 	*path;			// path to current file
	int	(*read_converter)(struct curl_endpoint_t *cep, curl_file_t *fp, char *retbuf, int len, int *eof);

	char	*wrbuffer;		// write transfer buffer (for callback) - malloc'd
	int	wrbuflen;		// write transfer buffer length (for callback)
	int	wrbufdatalen;		// write transfer buffer content length (for callback)
	int	bufwp;			// buffer write pointer
	char	*rdbuffer;		// read transfer buffer (for callback) - malloc'd
	int	rdbuflen;		// read transfer buffer length (for callback)
	int	rdbufdatalen;		// read transfer buffer content length (for callback)
	int	bufrp;			// buffer read pointer
	// directory read state
	int	read_state;		// data for read_converter / read_file
	int	dir_eof;		// no more data for the directory
};


static void file_init(const type_t *t, void *obj) {
        (void) t;       // silence unused warning
        curl_file_t *fp = (curl_file_t*) obj;

        //log_debug("initializing fp=%p (used to be chan %d)\n", fp, fp == NULL ? -1 : fp->chan);

        fp->file.handler = &curl_file_handler;
        fp->file.recordlen = 0;

	fp->chan = -1;
	fp->session = NULL;
	fp->multi = NULL;

	fp->rdbuffer = NULL;
	fp->rdbuflen = 0;
	fp->rdbufdatalen = 0;
	fp->bufrp = 0;

	fp->wrbuffer = NULL;
	fp->wrbuflen = 0;
	fp->wrbufdatalen = 0;
	fp->bufwp = 0;

	fp->read_converter = NULL;
	fp->read_state = 0;
	fp->dir_eof = 0;

	fp->path = NULL;
}

static type_t file_type = {
        "curl_file",
        sizeof(curl_file_t),
        file_init
};


static int open_dr(curl_file_t *file, openpars_t *pars);


//#define	min(a,b)	(((a)<(b))?(a):(b))

typedef struct curl_endpoint_t {
	// derived from endpoint_t
	endpoint_t 		base;
	// payload
	proto_t			protocol;	// type of provider
	bool			explicit_tls;	// FTPS: starts unencrypted, then switches to encryption
	char			error_buffer[CURL_ERROR_SIZE];
	char			*name_buffer;
	char			*host_buffer;
	char			*path_buffer;

} curl_endpoint_t;


static void endpoint_init(const type_t *t, void *obj) {
        (void) t;       // silence unused warning
        curl_endpoint_t *fsep = (curl_endpoint_t*)obj;

        reg_init(&(fsep->base.files), "curl_endpoint_files", 16);

        fsep->base.ptype = &ftp_provider;

        fsep->base.is_temporary = 0;
        fsep->base.is_assigned = 0;

	fsep->protocol = PROTO_FTP;
	fsep->explicit_tls = false;
	fsep->error_buffer[0] = 0;
	fsep->name_buffer = NULL;
	fsep->path_buffer = NULL;
	fsep->host_buffer = NULL;

        reg_append(&endpoints, fsep);
}

static type_t endpoint_type = {
        "curl_endpoint",
        sizeof(curl_endpoint_t),
        endpoint_init
};

typedef struct {
	direntry_t	de;
} curl_dirent_t;

static void curl_dirent_init(const type_t *t, void *obj) {

	(void) t;

	curl_dirent_t *de = (curl_dirent_t*)obj;

	de->de.handler = &curl_file_handler;
	de->de.parent = NULL;
	de->de.size = 0;
	de->de.moddate = 0;
	de->de.mode = FS_DIR_MOD_FIL;
	de->de.type = 0;
	de->de.attr = 0;
	de->de.name = NULL;
	de->de.cset = CHARSET_ASCII;
}

static type_t curl_dirent_type = {
        "curl_dirent",
        sizeof(curl_dirent_t),
	curl_dirent_init
};


static void curl_free_file(registry_t *reg, void *en) {
	(void)reg;
        ((file_t*)en)->handler->fclose((file_t*)en, NULL, NULL);
}

static void curl_free_ep(registry_t *reg, void *en) {
        (void) reg;
        curl_endpoint_t *diep = (curl_endpoint_t*)en;
        // is only free'd below, not with the last file
        diep->base.is_assigned = 1;
        reg_free(&(diep->base.files), curl_free_file);

        mem_free(en);
}

static void curl_end() {
	// is called twice as well
	if (!curl_init_done) {
		return;
	}
	curl_init_done = 0;
	reg_free(&endpoints, curl_free_ep);
}

// note: curl_init is being called twice, for HTTP as well as FTP
static void curl_init() {

	if (!curl_init_done) {

		reg_init(&endpoints, "curl_endpoints", 10);

		// according to the curl man page, this init can be done multiple times
		CURLcode cc = curl_global_init(CURL_GLOBAL_ALL);
		if (cc != 0) {
			// error handling!
		}

		handler_set_defaults(&curl_file_handler);

		curl_init_done = 1;
	}
}


static curl_endpoint_t *new_endpoint(const char *path, charset_t cset) {

	curl_endpoint_t *fsep = mem_alloc(&endpoint_type);


	// separate host from path
	// if hostend is NULL, then we only have the host
	char *hostend=strchr(path, '/');
	// remove leading "/"
	while (hostend == path) {
		path++;
		hostend = strchr(path, '/');
	}

	fsep->host_buffer = conv_name_alloc(path, cset, CHARSET_ASCII);
	char *p = strchr(fsep->host_buffer, '/');
	if (p != NULL) {
		*p = 0;
	}

	if (hostend != NULL) {
		fsep->path_buffer = conv_name_alloc(hostend+1, cset, CHARSET_ASCII);
	}

	return fsep;
}


//-----------------------------------------------------
// protocol specific endpoint handling

static bool is_http(const curl_endpoint_t *cep) {
	return cep->protocol == PROTO_HTTP || cep->protocol == PROTO_HTTPS;
}

#define	TLS_TIMEOUT	5l	// seconds to wait for the connection when checking the encryption
#define	LOGIN_TIMEOUT	12l	// same, including the login

static bool verify_cert = true;

void curl_set_verify(bool verify) {
	verify_cert = verify;
}

/*
 * SFTP: the host must be in the known_hosts file. The login uses the keys of the user or the 
 * ssh agent, or a password if there is one in the URL.
 */
static void set_ssh_options(CURL *session, const curl_endpoint_t *cep) {

	const char *home = os_get_home_dir();

	if (verify_cert) {
		// curl accepts all hosts if this is not set. It is ok if the file does not exist
		char *name = NULL;
		mem_append_str2(&name, home, "/.ssh/known_hosts");
		curl_easy_setopt(session, CURLOPT_SSH_KNOWNHOSTS, name);
		mem_free(name);
	}

#ifndef _WIN32
	if (strchr(cep->host_buffer, '@') == NULL) {
		// same as the ssh command
		struct passwd *pw = getpwuid(getuid());
		if (pw != NULL) {
			curl_easy_setopt(session, CURLOPT_USERNAME, pw->pw_name);
		}
	}
#endif

	// libssh finds the keys itself, but with libssh2 curl only tries very old types
	const char *lib = curl_version_info(CURLVERSION_NOW)->libssh_version;
	if (lib != NULL && !strncmp(lib, "libssh2", 7)) {
		static const char *keys[] = { "id_ed25519", "id_ecdsa", "id_rsa", NULL };
		bool found = false;
		for (int i = 0; keys[i] && !found; i++) {
			char *name = NULL;
			mem_append_str5(&name, home, "/.ssh/", keys[i], NULL, NULL);
			if (access(name, R_OK) == 0) {
				curl_easy_setopt(session, CURLOPT_SSH_PRIVATE_KEYFILE, name);
				found = true;
			}
			mem_free(name);
		}
	}
}

// options that are needed for each connection
static void set_security(CURL *session, const curl_endpoint_t *cep) {

	if (cep->explicit_tls) {
		// Also for the data connection. Fails before the login if not possible
		curl_easy_setopt(session, CURLOPT_USE_SSL, (long) CURLUSESSL_ALL);
	}
	if (!verify_cert) {
		// depending on the ssh library this is also used for SFTP
		curl_easy_setopt(session, CURLOPT_SSL_VERIFYPEER, 0l);
		curl_easy_setopt(session, CURLOPT_SSL_VERIFYHOST, 0l);
	}
	if (cep->protocol == PROTO_SFTP) {
		set_ssh_options(session, cep);
	}
	if (is_http(cep)) {
		curl_easy_setopt(session, CURLOPT_FOLLOWLOCATION, 1l);
		// a redirect must not remove the encryption
#if LIBCURL_VERSION_NUM >= 0x075500
		curl_easy_setopt(session, CURLOPT_REDIR_PROTOCOLS_STR, 
			(cep->protocol == PROTO_HTTPS) ? "https" : "http,https");
#else
		curl_easy_setopt(session, CURLOPT_REDIR_PROTOCOLS, 
			(cep->protocol == PROTO_HTTPS) ? CURLPROTO_HTTPS : (CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
	}
}

static int curl_to_error(CURLcode cc) {
	switch (cc) {
	case CURLE_OK:
		return CBM_ERROR_OK;
	case CURLE_USE_SSL_FAILED:
	case CURLE_SSL_CONNECT_ERROR:
	case CURLE_PEER_FAILED_VERIFICATION:
	case CURLE_SSL_CERTPROBLEM:
	case CURLE_SSL_CIPHER:
	case CURLE_SSL_CACERT_BADFILE:
	case CURLE_SSL_ISSUER_ERROR:
		return CBM_ERROR_INSECURE;
	case CURLE_UNSUPPORTED_PROTOCOL:
		// a redirect to an unencrypted address, or curl has been compiled without it
		return CBM_ERROR_INSECURE;
	case CURLE_LOGIN_DENIED:
	case CURLE_REMOTE_ACCESS_DENIED:
		return CBM_ERROR_NO_PERMISSION;
	default:
		return CBM_ERROR_DRIVE_NOT_READY;
	}
}

// connect (and login) to the host of the endpoint, but do not transfer anything
static CURLcode try_connect(curl_endpoint_t *cep, const char *proto) {

	CURLcode cc = CURLE_FAILED_INIT;
	CURL *session = curl_easy_init();

	cep->error_buffer[0] = 0;
	if (session != NULL) {
		char *url = NULL;
		mem_append_str5(&url, proto, "://", cep->host_buffer, "/", NULL);

		curl_easy_setopt(session, CURLOPT_URL, url);
		curl_easy_setopt(session, CURLOPT_CONNECT_ONLY, 1l);
		curl_easy_setopt(session, CURLOPT_NOSIGNAL, 1l);
		curl_easy_setopt(session, CURLOPT_CONNECTTIMEOUT, TLS_TIMEOUT);
		curl_easy_setopt(session, CURLOPT_TIMEOUT, LOGIN_TIMEOUT);
		curl_easy_setopt(session, CURLOPT_ERRORBUFFER, cep->error_buffer);
		set_security(session, cep);

		cc = curl_easy_perform(session);

		curl_easy_cleanup(session);
		mem_free(url);
	}
	return cc;
}

static bool has_port(const char *host) {
	const char *p = strrchr(host, '@');
	p = p ? p + 1 : host;
	if (*p == '[' && strchr(p, ']')) {
		// IPv6 address
		p = strchr(p, ']');
	}
	return strchr(p, ':') != NULL;
}

/*
 * Check that there is an encrypted connection, and find out which kind of FTPS the server uses:
 *
 * - implicit: encrypted from the start, on port 990
 * - explicit: starts as normal FTP on port 21, and then switches to encryption
 *
 * There never is a fallback to an unencrypted connection.
 */
static int check_security(curl_endpoint_t *cep) {

	CURLcode cc = try_connect(cep, cep->base.ptype->name);

	if (cep->protocol == PROTO_FTPS && cc != CURLE_OK) {

		bool unreachable = (cc == CURLE_COULDNT_CONNECT || cc == CURLE_OPERATION_TIMEDOUT);

		// with a given port it can be of either kind
		bool other = has_port(cep->host_buffer) && (cc == CURLE_SSL_CONNECT_ERROR 
				|| cc == CURLE_GOT_NOTHING || cc == CURLE_RECV_ERROR);

		if (unreachable || other) {
			log_info("No implicit FTPS at %s (%s), trying explicit FTPS\n", 
					cep->host_buffer, cep->error_buffer);
			cep->explicit_tls = true;
			cc = try_connect(cep, "ftp");
		}
	}

	int rv = curl_to_error(cc);
	if (rv == CBM_ERROR_INSECURE) {
		log_error("No secure connection to %s: %s\n", cep->host_buffer, 
				cep->error_buffer[0] ? cep->error_buffer : curl_easy_strerror(cc));
		if (cep->protocol == PROTO_SFTP) {
			log_error("The host must be in ~/.ssh/known_hosts, connect once with 'ssh' to add it\n");
		}
	} else
	if (rv != CBM_ERROR_OK) {
		log_error("Can not connect to %s: %s\n", cep->host_buffer, 
				cep->error_buffer[0] ? cep->error_buffer : curl_easy_strerror(cc));
	} else
	if (cep->protocol == PROTO_FTPS) {
		log_info("Using %s FTPS for %s\n", cep->explicit_tls ? "explicit" : "implicit", cep->host_buffer);
	}
	return rv;
}

static endpoint_t *curl_temp(char **name, charset_t cset, provider_t *prov, proto_t protocol, int *err) {

	log_debug("trying to create temporary drive for '%s'\n", *name);

	// also allow "//" as in an URL
	while (**name == '/') {
		(*name)++;
	}

	// path ends with last '/'
	char *end = strrchr(*name, '/');
	if (end != NULL && protocol == PROTO_SFTP && !strcmp(end, "/~")) {
		// the home directory, does not appear in the directory listing
		end = NULL;
	}
	if (end != NULL) {
		*end = 0;
	}

	curl_endpoint_t *fsep = new_endpoint(*name, cset);

	if (end == NULL) {
		*name = (*name)+strlen(*name);
	} else {
		*name = end+1;	// filename part
	}

	fsep->protocol = protocol;
	fsep->base.ptype = prov;

	if (protocol == PROTO_FTPS || protocol == PROTO_HTTPS || protocol == PROTO_SFTP) {
		int rv = check_security(fsep);
		if (rv != CBM_ERROR_OK) {
			*err = rv;
			curl_pfree((endpoint_t*) fsep);
			return NULL;
		}
	}
	return (endpoint_t*) fsep;
}

static endpoint_t *ftp_temp(char **name, charset_t cset, int priv, int *err) {
	(void) priv;
	return curl_temp(name, cset, &ftp_provider, PROTO_FTP, err);
}

static endpoint_t *ftps_temp(char **name, charset_t cset, int priv, int *err) {
	(void) priv;
	return curl_temp(name, cset, &ftps_provider, PROTO_FTPS, err);
}

static endpoint_t *sftp_temp(char **name, charset_t cset, int priv, int *err) {
	(void) priv;
	return curl_temp(name, cset, &sftp_provider, PROTO_SFTP, err);
}

static endpoint_t *http_temp(char **name, charset_t cset, int priv, int *err) {
	(void) priv;
	return curl_temp(name, cset, &http_provider, PROTO_HTTP, err);
}

static endpoint_t *https_temp(char **name, charset_t cset, int priv, int *err) {
	(void) priv;
	return curl_temp(name, cset, &https_provider, PROTO_HTTPS, err);
}

static char* add_parent_path(char *buffer, file_t *file) {

	if (file->parent != NULL) {
		buffer = add_parent_path(buffer, file->parent);
	}
	if (file->filename != NULL) {

		//strcat(buffer, file->filename);

		char *p = mem_alloc_str2(file->filename, "curl_parent_path");
		char *newbuf = malloc_path(buffer, p);
		mem_free(p);
		mem_free(buffer);
		buffer = newbuf;
	}
	return buffer;
}

/**
 *make a dir into an endpoint (only called with isdir=1)
 */
static int curl_to_endpoint(file_t *file, endpoint_t **outep) {

        if (file->handler != &curl_file_handler) {
                log_error("Wrong file type (unexpected)\n");
                return CBM_ERROR_FAULT;
        }

        curl_file_t *fp = (curl_file_t*) file;
        curl_endpoint_t *parentep = (curl_endpoint_t*) file->endpoint;

        if (parentep == NULL) {
		return CBM_ERROR_FAULT;
	}

        // alloc and init a new endpoint struct
        curl_endpoint_t *newep = mem_alloc(&endpoint_type);


	// ftp or http
	newep->base.ptype = parentep->base.ptype;
	newep->protocol = parentep->protocol;
	newep->explicit_tls = parentep->explicit_tls;
	newep->host_buffer = mem_alloc_str2(parentep->host_buffer, "curl_dirname_to_endpoint");
	if (parentep->path_buffer != NULL) {
		newep->path_buffer = mem_alloc_str2(parentep->path_buffer, "curl_to_endpoint_name");
	}
	
	newep->path_buffer = add_parent_path(newep->path_buffer, file);

        // free resources
        curl_fclose((file_t*)fp, NULL, NULL);

        *outep = (endpoint_t*)newep;
        return CBM_ERROR_OK;

}


//-----------------------------------------------------


static void close_fd(curl_file_t *fp) {

	reg_remove(&fp->file.endpoint->files, fp);

	if (fp->session != NULL) {
		curl_multi_remove_handle(fp->multi, fp->session);
		curl_easy_cleanup(fp->session);
		curl_multi_cleanup(fp->multi);
		if (fp->rdbuffer != NULL) {
			free(fp->rdbuffer);
		}
		if (fp->wrbuffer != NULL) {
			free(fp->wrbuffer);
		}
	}

	endpoint_t *ep = fp->file.endpoint;

	mem_free(fp->file.filename);
	mem_free(fp->path);
	mem_free(fp);

	if (!ep->is_temporary && ep->is_assigned == 0 && reg_size(&(ep->files)) == 0) {
		// endpoint was not needed anymore, except for this file. See provider_cleanup()
		curl_pfree(ep);
	}
}

static curl_file_t *reserve_file(endpoint_t *ep) {

	curl_file_t *file = mem_alloc(&file_type);

	file->file.endpoint = ep;

	reg_append(&ep->files, file);

	return file;
}

void curl_pfree(endpoint_t *ep) {

	if (ep->is_assigned > 0) {
		ep->is_assigned--;
	}

        if (reg_size(&ep->files)) {
                log_warn("curl_free(): trying to close endpoint %p with %d open files!\n",
                        ep, reg_size(&ep->files));
                return;
        }
        if (ep->is_assigned > 0) {
                log_warn("curl_free(): trying to free endpoint %p still assigned\n", ep);
                return;
        }

        reg_remove(&endpoints, ep);

	curl_endpoint_t *cep = (curl_endpoint_t*) ep;
	
	if (cep->host_buffer != NULL) {
		mem_free(cep->host_buffer);
	}
	if (cep->path_buffer != NULL) {
		mem_free(cep->path_buffer);
	}
	if (cep->name_buffer != NULL) {
		mem_free(cep->name_buffer);
	}

        mem_free(ep);
}

// ----------------------------------------------------------------------------------
// commands as sent from the device

// close a file descriptor
static int curl_fclose(file_t *fp, char *outbuf, int *outlen) {
	(void) outbuf;

        close_fd((curl_file_t*)fp);

	if (outlen != NULL) 
		*outlen = 0;
	return CBM_ERROR_OK;
}

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *user) {

	curl_file_t *fp = (curl_file_t*) user;

	// can be called more than once in a single curl_multi_perform(), so add to
	// the data that is already there
	long inlen = size * nmemb;

#ifdef DEBUG_CURL
printf("write_cb-> %ld (buffer is %d): ", inlen, fp->rdbuflen);
if (fp->rdbuflen > 0) {
	printf("%02x ", ptr[0]);
}
printf("\n");
#endif

	if (fp->rdbufdatalen + inlen > fp->rdbuflen) {
		int alloclen = fp->rdbuflen < 8192 ? 8192 : fp->rdbuflen;
		while (alloclen < fp->rdbufdatalen + inlen) {
			alloclen *= 2;
		}
		char *newbuf = realloc(fp->rdbuffer, alloclen);
		if (newbuf == NULL) {
			log_error("Out of memory for %d bytes of data\n", alloclen);
			return 0;
		}
		fp->rdbuffer = newbuf;
		fp->rdbuflen = alloclen;
	}
	memcpy(fp->rdbuffer + fp->rdbufdatalen, ptr, inlen);
	
	fp->rdbufdatalen += inlen;

	return inlen;
}

static CURLMcode pull_data(curl_endpoint_t *cep, curl_file_t *fp, int *eof) {
	int running_handles = 0;
	
	*eof = 0;
	// move the data that has not been read yet to the beginning of the buffer
	int rest = fp->rdbufdatalen - fp->bufrp;
	if (rest > 0) {
		memmove(fp->rdbuffer, fp->rdbuffer + fp->bufrp, rest);
	}
	fp->rdbufdatalen = rest;
	fp->bufrp = 0;

	CURLMcode rv = CURLM_OK;
	do {
		rv = curl_multi_perform(fp->multi, &running_handles);
#ifdef DEBUG_CURL
		if (rv != 0 || running_handles != 1) {
			printf("curl read file returns: %d, running=%d\n", rv, running_handles);
		}
#endif
	} while (rv == CURLM_CALL_MULTI_PERFORM);

	// note that on R/W files EOF will not be set by the read side ending,
	// as the write side will keep running_handles>0, except of course this also
	// ends
	if (running_handles == 0) {
		// no more data will be available
		log_debug("pull_data sets EOF (running=0), rv=%d, datalen=%d\n", rv, fp->rdbufdatalen);
		*eof = READFLAG_EOF;
	}

	if (running_handles > 0 && fp->rdbufdatalen == rest && rv == CURLM_OK) {
		// the caller tries again, but do not use all of the CPU in the meantime
		curl_multi_wait(fp->multi, NULL, 0, 100, NULL);
	}

	int msgs_in_queue = 0;
	CURLMsg *cmsg = NULL;
	while ((cmsg = curl_multi_info_read(fp->multi, &msgs_in_queue)) != NULL) {
#ifdef DEBUG_CURL	
		printf("cmsg=%p, in queue=%d\n", (void*)cmsg, msgs_in_queue);
#endif	
		// we only added one easy handle, so easy_handle is known
		CURLMSG msg = cmsg->msg;
		if (msg == CURLMSG_DONE) {
			CURLcode cc = cmsg->data.result;
			//printf("cc = %d\n", cc);
			if (cc != CURLE_OK) {
				log_error("errorbuffer = %s\n", cep->error_buffer);
			}
			log_debug("pull_data sets EOF (err msg)\n");
			*eof = READFLAG_EOF;
			break;
		}
	}
	return rv;
}

/*
 * Give back data from the buffer. The EOF must be sent with the last byte, but it can arrive later than 
 * the data. So the last byte in the buffer is kept back until it is known if more data is coming. 
 * Returns zero if the caller has to try again.
 */
static int reply_with_data(curl_endpoint_t *cep, curl_file_t *fp, char *retbuf, int len, int *eof) {

	int avail = fp->rdbufdatalen - fp->bufrp;

	if (avail <= 1 && !fp->read_state) {
		// keeps the last byte in the buffer
		CURLMcode rv = pull_data(cep, fp, &(fp->read_state));
		if (rv != CURLM_OK) {
			log_error("Error reading file data (%d)\n", rv);
			fp->read_state = READFLAG_EOF;
		}
		avail = fp->rdbufdatalen - fp->bufrp;
	}

	int datalen = fp->read_state ? avail : avail - 1;
	if (datalen > len) {
		// we have more data than requested
		datalen = len;
	}
	if (datalen <= 0) {
		return 0;
	}
	memcpy(retbuf, &(fp->rdbuffer[fp->bufrp]), datalen);
	fp->bufrp += datalen;

	if (fp->read_state && fp->rdbufdatalen <= fp->bufrp) {
		log_debug("reply with data sets EOF\n");
		*eof = READFLAG_EOF;
	}
	return datalen;
}

// read file data
static int read_file(file_t *file, char *retbuf, int len, int *readflag, charset_t outcset) {

	(void) outcset;

	curl_file_t *fp = (curl_file_t*) file;

		curl_endpoint_t *cep = (curl_endpoint_t*) fp->file.endpoint;

		if (fp->read_converter != NULL) {
			// mostly used for directory
			// I'll never understand where I need a "struct" ...
			return fp->read_converter((struct curl_endpoint_t*)cep, fp, retbuf, len, readflag);
		}

		if (fp->rdbufdatalen > fp->bufrp) {
#ifdef DEBUG_CURL
			printf("Got some data already: datalen=%d\n", fp->rdbufdatalen);
#endif
			return reply_with_data(cep, fp, retbuf, len, readflag);
		}
		// we don't have enough data to send something
		CURLMcode rv = pull_data(cep, fp, &(fp->read_state));

		if (fp->rdbufdatalen > fp->bufrp) {
			// we should now have some data to give back
#ifdef DEBUG_CURL
			printf("Pulled some data: datalen=%d, eof=%d\n", fp->rdbufdatalen, *readflag);
#endif
			return reply_with_data(cep, fp, retbuf, len, readflag);
		}
		// no data left
			
		if (fp->read_state != 0) {
			log_warn("adding bogus zero byte, to make CBM noticing the EOF\n");
			*readflag = READFLAG_EOF;
			*retbuf = 0;
			return 1;
		}

		if (rv == CURLM_OK) {
			return 0;
		}
	
	return -CBM_ERROR_FAULT;
}

// ----------------------------------------------------------------------------------
// resolve and directory handling

#define	HTTP_TIMEOUT	10l	// seconds to wait for a reply when looking for a file

static void append_path(char **url, const char *path) {
	while (path != NULL && *path == '/') {
		path++;
	}
	if (path != NULL && *path) {
		mem_append_str2(url, "/", path);
	}
}

// host and path without additional slashes, starting with prefix
static char *curl_address(curl_endpoint_t *cep, const char *prefix, const char *path) {
	char *url = NULL;
	mem_append_str5(&url, cep->base.ptype->name, prefix, cep->host_buffer, NULL, NULL);
	append_path(&url, cep->path_buffer);
	append_path(&url, path);
	return url;
}

// replace characters that are not allowed in an URL. File names may contain blanks. Frees url
static char *encode_url(char *url) {

	char *enc = mem_alloc_c(3 * strlen(url) + 1, "curl_url");
	char *q = enc;
	for (const char *p = url; *p; p++) {
		if (*p <= ' ' || *p >= 127 || strchr("\"<>#", *p)) {
			q += sprintf(q, "%%%02X", *p & 0xff);
		} else {
			*q++ = *p;
		}
	}
	*q = 0;
	mem_free(url);
	return enc;
}

static char *http_url(curl_endpoint_t *cep, const char *path) {
	return encode_url(curl_address(cep, "://", path));
}

static char *curl_location(endpoint_t *ep) {
	return curl_address((curl_endpoint_t*) ep, ":", NULL);
}

static char *curl_file_location(file_t *fp) {
	return curl_address((curl_endpoint_t*) fp->endpoint, ":", ((curl_file_t*) fp)->path);
}

static file_t *curl_root(endpoint_t *ep) {

        log_entry("curl_root");

        curl_file_t *fp = reserve_file(ep);

        return (file_t*) fp;
}


static int curl_declose(direntry_t *dirent) {

	mem_free(dirent->name);
	mem_free(dirent);

	return CBM_ERROR_OK;
}

/*
 * HTTP has no directory listing. So when looking for a file, check if there is one with 
 * exactly this name.
 */
static int http_direntry(curl_file_t *fp, direntry_t **outentry, int isdirscan, int *readflag, 
			const char *preview, charset_t cset) {

	curl_endpoint_t *cep = (curl_endpoint_t*) fp->file.endpoint;
	curl_dirent_t *de = NULL;

	int state = fp->read_state++;

	if (isdirscan) {
		if (state > 1) {
			return CBM_ERROR_FAULT;
		}
		de = mem_alloc(&curl_dirent_type);
		de->de.parent = (file_t*) fp;
		if (state == 0) {
			de->de.mode = FS_DIR_MOD_NAM;
			de->de.name = (uint8_t*) mem_alloc_str2(cep->host_buffer, "curl_de_diskname");
		} else {
			de->de.mode = FS_DIR_MOD_FRE;
			*readflag = READFLAG_EOF;
		}
		*outentry = (direntry_t*) de;
		return CBM_ERROR_OK;
	}

	// first part of the path
	char *name = conv_name_alloc(preview, cset, CHARSET_ASCII);
	char *p = strchr(name, '/');
	if (p != NULL) {
		*p = 0;
	}
	if (state > 0 || *name == 0 || strpbrk(name, "*?")) {
		mem_free(name);
		return CBM_ERROR_FILE_NOT_FOUND;
	}

	char *path = NULL;
	if (fp->path != NULL) {
		mem_append_str2(&path, fp->path, "/");
	}
	mem_append_str2(&path, name, NULL);
	char *url = http_url(cep, path);
	mem_free(path);

	long code = 0;
	CURLcode cc = CURLE_FAILED_INIT;
	CURL *session = curl_easy_init();
	if (session != NULL) {
		curl_easy_setopt(session, CURLOPT_URL, url);
		curl_easy_setopt(session, CURLOPT_NOBODY, 1l);
		set_security(session, cep);
		curl_easy_setopt(session, CURLOPT_CONNECTTIMEOUT, HTTP_TIMEOUT);
		curl_easy_setopt(session, CURLOPT_TIMEOUT, HTTP_TIMEOUT);
		curl_easy_setopt(session, CURLOPT_ERRORBUFFER, cep->error_buffer);
		cep->error_buffer[0] = 0;
		cc = curl_easy_perform(session);
		curl_easy_getinfo(session, CURLINFO_RESPONSE_CODE, &code);
	}

	log_info("HTTP check '%s' -> %ld\n", url, code);
	mem_free(url);

	int rv = CBM_ERROR_OK;
	if (cc != CURLE_OK) {
		log_error("%s\n", cep->error_buffer);
		rv = curl_to_error(cc);
	} else
	if (code == 401 || code == 403) {
		rv = CBM_ERROR_NO_PERMISSION;
	} else
	if (code >= 400 && code != 405 && code != 501) {
		// some servers do not support this request; then opening the file will show it
		rv = CBM_ERROR_FILE_NOT_FOUND;
	}

	if (rv == CBM_ERROR_OK) {
		curl_off_t size = -1;
		curl_easy_getinfo(session, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &size);

		de = mem_alloc(&curl_dirent_type);
		de->de.parent = (file_t*) fp;
		de->de.name = (uint8_t*) name;
		de->de.size = (size > 0) ? size : 0;
		de->de.attr |= extension_to_filetype(name, FS_DIR_TYPE_PRG, FS_DIR_TYPE_SEQ);
		*outentry = (direntry_t*) de;
	} else {
		mem_free(name);
	}
	if (session != NULL) {
		curl_easy_cleanup(session);
	}
	return rv;
}

/*
 * Get the next file name from a directory listing, mem_alloc'd. It is empty at the end of the
 * directory. The last names can arrive together with the end of the data.
 */
static int next_name(curl_endpoint_t *cep, curl_file_t *fp, char **outname) {

	int alloc = 64;
	int len = 0;
	char *name = mem_alloc_c(alloc, "curl_direntry");

	for (;;) {
		if (fp->bufrp >= fp->rdbufdatalen) {
			if (fp->dir_eof) {
				break;
			}
			CURLMcode rv = pull_data(cep, fp, &fp->dir_eof);
			if (rv != CURLM_OK) {
				log_error("Error retrieving directory data (%d)\n", rv);
				mem_free(name);
				return CBM_ERROR_DIR_ERROR;
			}
			continue;
		}
		char c = fp->rdbuffer[fp->bufrp++];
		if (c == 10) {
			name[len] = 0;
			if (len > 0 && strcmp(name, ".") && strcmp(name, "..")) {
				break;
			}
			len = 0;
		} else
		if (c != 13) {
			if (len + 1 >= alloc) {
				alloc *= 2;
				char *n = mem_alloc_c(alloc, "curl_direntry");
				memcpy(n, name, len);
				mem_free(name);
				name = n;
			}
			name[len++] = c;
		}
	}
	name[len] = 0;
	*outname = name;
	return CBM_ERROR_OK;
}

static int curl_direntry2(file_t *dirfp, direntry_t **outentry, int isdirscan, int *readflag, const char *preview, charset_t cset) {

	int err = CBM_ERROR_OK;
        *outentry = NULL;	// just in case

        log_debug("ENTER: curl_direntry2 '%s' fp=%p, dirstate=%d\n", dirfp->filename, dirfp, dirfp->dirstate);

        if (dirfp->handler != &curl_file_handler) {
                return CBM_ERROR_FAULT;
        }

	curl_file_t *fp = (curl_file_t*) dirfp;
	
	*readflag = READFLAG_DENTRY;

	if (is_http((curl_endpoint_t*) dirfp->endpoint)) {
		return http_direntry(fp, outentry, isdirscan, readflag, preview, cset);
	}
	
	if (fp->session == NULL) {
		err = open_dr(fp, NULL);
	}

        curl_endpoint_t *cep = (curl_endpoint_t*) dirfp->endpoint;

	// create direntry to return
	curl_dirent_t *de = mem_alloc(&curl_dirent_type);
	de->de.parent = dirfp;

	switch(fp->read_state) {
	case 0:		// disk name
		if (isdirscan) {
			de->de.mode = FS_DIR_MOD_NAM;
			de->de.name = (uint8_t*)mem_alloc_str2(cep->path_buffer, "curl_de_diskname");
			de->de.cset = CHARSET_ASCII;
			fp->read_state++;
			break;
		}
		// falls through
	case 1:
		// file names
		de->de.mode = FS_DIR_MOD_FIL;
		err = next_name(cep, fp, (char**) &de->de.name);
		if (err != CBM_ERROR_OK) {
			mem_free(de);
			return err;
		}
		if (de->de.name[0] != 0) {
			de->de.attr |= extension_to_filetype((char*) de->de.name,
					FS_DIR_TYPE_PRG, FS_DIR_TYPE_SEQ);
			break;
		}
		// end of the list
		mem_free(de->de.name);
		de->de.name = NULL;
		fp->read_state = 2;
		if (!isdirscan) {
			mem_free(de);
			return CBM_ERROR_FILE_NOT_FOUND;
		}
		// falls through
	case 2:
		if (isdirscan) {
			log_debug("final dir entry\n");
			de->de.mode = FS_DIR_MOD_FRE;
			*readflag |= READFLAG_EOF;
			fp->read_state++;
			break;
		}
		// falls through
	case 3:
		err = CBM_ERROR_FAULT;
	}

	*outentry = (direntry_t*) de;

	return err;
}


// ----------------------------------------------------------------------------------

// open a file for reading, writing, or appending
static int open_file(curl_file_t *file, openpars_t *pars, int type) {

	(void)pars; // silence warning unused parameter

	int rv = CBM_ERROR_FAULT;

	curl_endpoint_t *cep = (curl_endpoint_t*) file->file.endpoint;
	curl_file_t *fp = (curl_file_t*) file;

		// create session	
		fp->multi = curl_multi_init();

		if (fp->multi == NULL) {
			log_error("multi session is NULL\n");
			return rv;
		}

		fp->session = curl_easy_init();

		if (fp->session == NULL) {
			log_error("easy session is NULL\n");
			curl_multi_cleanup(fp->multi);
			return rv;
		}

		// set options
		curl_easy_setopt(fp->session, CURLOPT_VERBOSE, (long)1);
		//curl_easy_setopt(fp->session, CURLOPT_WRITEFUNCTION, write_cb);
		curl_easy_setopt(fp->session, CURLOPT_WRITEDATA, fp);
		//curl_easy_setopt(fp->session, CURLOPT_READFUNCTION, read_cb);
		curl_easy_setopt(fp->session, CURLOPT_READDATA, fp);
		curl_easy_setopt(fp->session, CURLOPT_ERRORBUFFER, &(cep->error_buffer));

		mem_free(cep->name_buffer);
		cep->name_buffer = NULL;
		
		set_security(fp->session, cep);

		if (is_http(cep)) {
			cep->name_buffer = http_url(cep, fp->path);
			// do not take the error page as file
			curl_easy_setopt(fp->session, CURLOPT_FAILONERROR, 1l);
		} else {
			// prepare name
			mem_append_str5(&cep->name_buffer, 
				cep->explicit_tls ? "ftp" : cep->base.ptype->name,
				"://",
				cep->host_buffer,
				"/",
				cep->path_buffer);

			mem_append_str2(&cep->name_buffer, "/", fp->path);

			if (type == FS_OPEN_DR) {
				// end with a slash "/" to indicate a dir list
				mem_append_str2(&cep->name_buffer, "/", NULL);
			}
			cep->name_buffer = encode_url(cep->name_buffer);
		}

		log_info("curl URL: %s\n", cep->name_buffer);

		// set URL
		curl_easy_setopt(fp->session, CURLOPT_URL, cep->name_buffer);

		// debatable...
		curl_easy_setopt(fp->session, CURLOPT_BUFFERSIZE, (long) MAX_BUFFER_SIZE);

		// add to multi session
		//curl_multi_add_handle(fp->multi, fp->session);

		rv = CBM_ERROR_OK;
	
	return rv;
}

static int open_rd(curl_file_t *file, openpars_t *pars, int type) {

	int rv = open_file(file, pars, type);

	if (rv == CBM_ERROR_OK) {
		curl_file_t *fp = (curl_file_t*) file;

		// set for receiving
		curl_easy_setopt(fp->session, CURLOPT_WRITEFUNCTION, write_cb);

// HTTP
//  curl_easy_setopt(curl_handle, CURLOPT_USERAGENT, "libcurl-agent/1.0");
		// protocol specific stuff	
		//if (fp->protocol == FTP) {
		// 	// FTP append
		// 	curl_easy_setopt(fp->session, CURLOPT_APPEND);
		//}	

		//add to multi session
		CURLMcode rv = curl_multi_add_handle(fp->multi, fp->session);

		printf("multi add returns %d\n", rv);

		return CBM_ERROR_OK;
	}
	return rv;
}


static int open_dr(curl_file_t *file, openpars_t *pars) {

	// curl_endpoint_t *cep = (curl_endpoint_t*) file->endpoint;
	curl_file_t *fp = (curl_file_t*) file;

	int rv = open_file(fp, pars, FS_OPEN_DR);
	if (rv == CBM_ERROR_OK) {

		// set for receiving
		curl_easy_setopt(fp->session, CURLOPT_WRITEFUNCTION, write_cb);

		// TODO: support for MLST/MLSD FTP commands,
		// only they are so new, I still need to find a running one for tests
		//
		// NLST is the "name list" without other data
		char *cmd = NULL;
		mem_append_str2(&cmd, "NLST ", "" /*file->filename*/);
		// custom FTP command to make info more grokable
		if (((curl_endpoint_t*) file->file.endpoint)->protocol == PROTO_SFTP) {
			curl_easy_setopt(fp->session, CURLOPT_DIRLISTONLY, 1l);
		} else {
			curl_easy_setopt(fp->session, CURLOPT_CUSTOMREQUEST, cmd);
		}
		mem_free(cmd);

		//add to multi session
		CURLMcode rv = curl_multi_add_handle(fp->multi, fp->session);

		printf("multi add returns %d\n", rv);

		return CBM_ERROR_OK;
	}
	return CBM_ERROR_FAULT;
}


// write file data
#if 0

static size_t read_cb(char *ptr, size_t size, size_t nmemb, void *user) {

	curl_file_t *fp = (curl_file_t*) user;

	long rdlen = size * nmemb;
	long datalen = fp->wrbufdatalen - fp->bufwp;

#ifdef DEBUG_CURL
printf("read_cb-> %ld (buffer is %ld): ", rdlen, datalen);
printf("\n");
#endif
	if (datalen > rdlen) {
		datalen = rdlen;
	}

	memcpy(ptr, fp->wrbuffer+fp->bufwp, datalen);

	fp->bufwp += datalen;
	if (fp->bufwp >= fp->wrbufdatalen) {
		fp->bufwp = 0;
		fp->wrbufdatalen = 0;
	}
	return datalen;
}

// write file data
static int write_file(endpoint_t *ep, int tfd, char *buf, int len, int iseof) {

	curl_endpoint_t *cep = (curl_endpoint_t*) ep;
	curl_file_t *fp = find_file(ep, tfd);

	CURLMcode rv = CURLM_OK;

#ifdef DEBUG_CURL
	log_debug("write_file: tfd=%d, len=%d\n", tfd, len);
#endif
	
	if (len == 0) {
		return 0;
	}
	
	if (fp != NULL) {

		if (fp->wrbufdatalen + len > fp->wrbuflen) {
			// buffer would overflow, so flush it
			while (fp->wrbufdatalen > 0) {
				// we haven't sent it yet
				rv = pull_data(cep, fp, &(fp->read_state));

				if (rv != CURLM_OK) {
					log_error("Error writing data to curl\n");
					fp->wrbufdatalen = 0;
					fp->bufwp = 0;
					break;
				}
			}
		}

		memcpy(fp->wrbuffer + fp->wrbufdatalen, buf, len);
		fp->wrbufdatalen += len;

		CURLMcode rv = pull_data(cep, fp, &(fp->read_state));

		if (rv == CURLM_OK) {
			return 0;
		}
	} else {
		log_error("fp is NULL on read attempt\n");
	}
	return -CBM_ERROR_FAULT;
}

#endif

static int curl_open2(direntry_t *dirent, openpars_t *pars, int type, file_t **outfp) {

	int err = CBM_ERROR_OK;

	curl_file_t *cfp = reserve_file(dirent->parent->endpoint);
	cfp->file.filename = mem_alloc_str2((char*)dirent->name, "curl_open_filename");

	char *p = ((curl_file_t*)dirent->parent)->path;
	if (p) {
		// the original belongs to the parent
		cfp->path = mem_alloc_str2(p, "curl_open_path");
		mem_append_str2(&cfp->path, "/", (char*)dirent->name);
	} else {
		cfp->path = mem_alloc_str2((char*)dirent->name, "curl_open_path");
	}

        switch (type) {
                case FS_OPEN_RD:
                        err = open_rd(cfp, pars, FS_OPEN_RD);
			break;
                case FS_OPEN_DR:
                        err = open_dr(cfp, pars);
			break;
                default:
                        err = CBM_ERROR_FAULT;
        }

	if (err == CBM_ERROR_OK) {
		*outfp = (file_t*) cfp;
	} else {
		close_fd(cfp);
		*outfp = NULL;
	}
	return err;
}


// ----------------------------------------------------------------------------------

static void curl_dump_file(file_t *fp, int recurse, int indent) {

        curl_file_t *file = (curl_file_t*)fp;
        const char *prefix = dump_indent(indent);

        log_debug("%shandler='%s';\n", prefix, file->file.handler->name);
        log_debug("%sparent='%p';\n", prefix, file->file.parent);
        if (recurse) {
                log_debug("%s{\n", prefix);
                if (file->file.parent != NULL && file->file.parent->handler->dump != NULL) {
                        file->file.parent->handler->dump(file->file.parent, 1, indent+1);
                }
                log_debug("%s}\n", prefix);

        }
        log_debug("%sisdir='%d';\n", prefix, file->file.isdir);
        log_debug("%sdirstate='%d';\n", prefix, file->file.dirstate);
        //log_debug("%spattern='%s';\n", prefix, file->file.pattern);
        log_debug("%sfilesize='%d';\n", prefix, file->file.filesize);
        log_debug("%sfilename='%s';\n", prefix, file->file.filename);
        log_debug("%srecordlen='%d';\n", prefix, file->file.recordlen);
        log_debug("%smode='%d';\n", prefix, file->file.mode);
        log_debug("%stype='%d';\n", prefix, file->file.type);
        log_debug("%sattr='%d';\n", prefix, file->file.attr);
        log_debug("%swritable='%d';\n", prefix, file->file.writable);
        log_debug("%sseekable='%d';\n", prefix, file->file.seekable);
}

static void curl_dump_ep(curl_endpoint_t *fsep, int indent) {

        const char *prefix = dump_indent(indent);
        int newind = indent + 1;
        const char *eppref = dump_indent(newind);

        log_debug("%sprovider='%s';\n", prefix, fsep->base.ptype->name);
        log_debug("%sis_temporary='%d';\n", prefix, fsep->base.is_temporary);
        log_debug("%sis_assigned='%d';\n", prefix, fsep->base.is_assigned);
        log_debug("%sfiles={;\n", prefix);
        for (int i = 0; ; i++) {
                curl_file_t *file = (curl_file_t*) reg_get(&fsep->base.files, i);
                log_debug("%s// file at %p\n", eppref, file);
                if (file != NULL) {
                        log_debug("%s{\n", eppref, file);
                        if (file->file.handler->dump != NULL) {
                                file->file.handler->dump((file_t*)file, 0, newind+1);
                        }
                        log_debug("%s{\n", eppref, file);
                } else {
                        break;
                }
        }
        log_debug("%s}\n", prefix);
}

static void curl_dump(int indent) {

        const char *prefix = dump_indent(indent);
        int newind = indent + 1;
        const char *eppref = dump_indent(newind);

        log_debug("%s// tcp system provider\n", prefix);
        log_debug("%sendpoints={\n", prefix);
        for (int i = 0; ; i++) {
                curl_endpoint_t *fsep = (curl_endpoint_t*) reg_get(&endpoints, i);
                if (fsep != NULL) {
                        log_debug("%s// endpoint %p\n", eppref, fsep);
                        log_debug("%s{\n", eppref);
                        curl_dump_ep(fsep, newind+1);
                        log_debug("%s}\n", eppref);
                } else {
                        break;
                }
        }
        log_debug("%s}\n", prefix);
}

// ----------------------------------------------------------------------------------

provider_t ftp_provider = {
	"ftp",
	CHARSET_ASCII_NAME,
	false,		// not flat
	curl_init,
	curl_end,
	ftp_temp,
	curl_to_endpoint,
	curl_pfree,
	curl_root,
	NULL, 	// direct
	NULL,	// format
	curl_dump, 	// dump
	curl_location	// location
};

provider_t ftps_provider = {
	"ftps",
	CHARSET_ASCII_NAME,
	false,		// not flat
	curl_init,
	curl_end,
	ftps_temp,
	curl_to_endpoint,
	curl_pfree,
	curl_root,
	NULL, 	// direct
	NULL,	// format
	curl_dump, 	// dump
	curl_location	// location
};

provider_t sftp_provider = {
	"sftp",
	CHARSET_ASCII_NAME,
	false,		// not flat
	curl_init,
	curl_end,
	sftp_temp,
	curl_to_endpoint,
	curl_pfree,
	curl_root,
	NULL, 	// direct
	NULL,	// format
	curl_dump, 	// dump
	curl_location	// location
};

provider_t http_provider = {
	"http",
	CHARSET_ASCII_NAME,
	false,		// not flat
	curl_init,
	curl_end,
	http_temp,
	curl_to_endpoint,
	curl_pfree,
	curl_root,
	NULL, 	// direct
	NULL,	// format
	curl_dump, 	// dump
	curl_location	// location
};

provider_t https_provider = {
	"https",
	CHARSET_ASCII_NAME,
	false,		// not flat
	curl_init,
	curl_end,
	https_temp,
	curl_to_endpoint,
	curl_pfree,
	curl_root,
	NULL, 	// direct
	NULL,	// format
	curl_dump, 	// dump
	curl_location	// location
};

static handler_t curl_file_handler = {
        "curl_file_handler",
        NULL, 		        // resolve2
        NULL,                   // wrap
	curl_fclose,		// fclose
	curl_declose,		// declose
        curl_open2, 	       	// open2
        handler_parent,         // default parent() implementation
        NULL,                   // fs_seek,                // seek
        read_file,              // readfile
        NULL,			// writefile unsupported for now
        NULL,                   // truncate
        curl_direntry2,         // direntry2
        NULL,                   // fs_create,              // create
        NULL,                   // fs_flush,               // flush data out to disk
        NULL,                   // fs_equals,              // check if two files (e.g. d64 files are the same)
        NULL,                   // fs_realsize2,            // real size of file (same as file->filesize here)
        NULL,                   // fs_delete2,              // delete file
        NULL,                   // fs_mkdir,               // create a directory
        NULL,                   // fs_rmdir2,               // remove a directory
        NULL,                   // fs_move2,                // move a file or directory
        curl_dump_file,            // dump file
        curl_file_location        // location
};


