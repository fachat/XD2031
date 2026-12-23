/****************************************************************************

    Commodore filesystem server
    Copyright (C) 2012,2018 Andre Fachat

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

#include <stdio.h>
#include <string.h>

#include "log.h"
#include "hashmap.h"
#include "provider.h"
#include "drives.h"
#include "resolver.h"

// TODO: this is ... awkward
extern provider_t http_provider;
extern provider_t https_provider;
extern provider_t ftp_provider;
extern provider_t ftps_provider;
extern provider_t sftp_provider;
extern provider_t di_provider;
extern provider_t zip_provider;
extern provider_t fs_provider;
extern provider_t tcp_provider;

//------------------------------------------------------------------------------------
// handling the registered list of providers

typedef struct {
        provider_t      *provider;
	charset_t	native_cset_idx;
} providers_t;

static void providers_init(const type_t *type, void *obj) {
	(void)type; // silence unused warning

	providers_t *p = (providers_t*) obj;

	p->provider = NULL;
}

static type_t providers_type = {
	"providers",
	sizeof(providers_t),
	providers_init
};

static registry_t providers;
static hash_t *provider_map;

int provider_register(provider_t *provider) {

	providers_t *p = mem_alloc(&providers_type);

	p->provider = provider;
	if (provider->native_charset != NULL) {
		p->native_cset_idx = cconv_getcharset(provider->native_charset);
	} else {
		p->native_cset_idx = -1;
	}

	hash_put(provider_map, provider);
	reg_append(&providers, p);

	return 0;
}

bool provider_is_remote(const provider_t *prov) {
	return prov == &ftp_provider || prov == &ftps_provider || prov == &sftp_provider
		|| prov == &http_provider || prov == &https_provider;
}

provider_t *provider_find(const char *name) {
	return (provider_t*) hash_get(provider_map, name);
}

static const char* name_from_provider(const void *entry) {
	return ((provider_t*)entry)->name;
}


//------------------------------------------------------------------------------------
/**
 * resolve the path in to_addr starting from the root of the given endpoint, and
 * convert the directory found there into a new endpoint (or a re-used one).
 * With an empty path this is the given endpoint itself.
 */
static int provider_path_to_endpoint(endpoint_t *start, drive_and_name_t *to_addr, charset_t cset, 
				endpoint_t **newep) {

	if (strlen((char*)to_addr->name) == 0) {
		*newep = start;
		return CBM_ERROR_OK;
	}

	file_t *parentdir = NULL;
	file_t *dir = NULL;

	int err = resolve_root(start, &parentdir);
	if (err == CBM_ERROR_OK) {
		err = resolve_dir((const char**)&to_addr->name, cset, &parentdir);
	}
	if (err == CBM_ERROR_OK) {
		openpars_t pars;
		openpars_init_options(&pars);
		// got the enclosing directory, now get the dir itself
		err = resolve_open(parentdir, to_addr, cset, &pars, FS_OPEN_DR, &dir);
	}
	if (err == CBM_ERROR_OK) {
		provider_t *prov = dir->endpoint->ptype;

		err = (prov->to_endpoint != NULL) ? prov->to_endpoint(dir, newep) : CBM_ERROR_DIR_NOT_SUPPORTED;

		if (err != CBM_ERROR_OK) {
			dir->handler->fclose(dir, NULL, NULL);
		}
	}
	if (parentdir != NULL) {
		parentdir->handler->fclose(parentdir, NULL, NULL);
	}
	return err;
}

/**
 * replace whatever is assigned to the drive with the new endpoint
 */
static void provider_reassign(int drive, endpoint_t *newep) {

	// newep may be the very same endpoint that is already assigned to the drive,
	// so make sure it survives the unassign
	newep->is_assigned++;

	drive_unassign(drive);

	drive_assign(drive, newep);

	newep->is_assigned--;
}

/**
 * drive is the endpoint number to assign the new provider to.
 * name denotes the actual provider for the given drive/endpoint
 * 
 * of the "A0:=fs:foo/bar" the "0" becomes the drive, "fs" becomes the wirename,
 * and "foo/bar" becomes the assign_to.
 */
int provider_assign(int drive, drive_and_name_t *to_addr, charset_t cset, int from_cmdline) {

	int err = CBM_ERROR_FAULT;

	log_info("Assign provider '%s' with '%s' to drive %d\n", to_addr->drivename, to_addr->name, drive);

	endpoint_t *target = NULL;
	endpoint_t *newep = NULL;

	if (to_addr->name == NULL || strlen((char*)to_addr->name) == 0) {
		drive_unassign(drive);
		return CBM_ERROR_OK;
	}

	if (to_addr->drive == NAMEINFO_UNUSED_DRIVE) { // || to_addr->drivename == NULL || strlen(to_addr->drivename) == 0) {
		to_addr->drivename = (uint8_t*) "fs";
		to_addr->drive = NAMEINFO_UNDEF_DRIVE;
	}

	err = resolve_endpoint(to_addr, cset, from_cmdline, &target);
	if (err == CBM_ERROR_OK) {

	    if (strlen((char*)to_addr->name) > 0) {

		// the path can be relative to the current directory of another drive
		endpoint_t *start = resolve_start(target, to_addr, true);

		err = provider_path_to_endpoint(start, to_addr, cset, &newep);
		
		provider_cleanup(target);
	    } else {
		// make permanent
		target->is_temporary = 0;
		newep = target;
	    }
	}

	if (newep != NULL) {
		provider_reassign(drive, newep);

		return CBM_ERROR_OK;
	}

	return err;
}

char *provider_location(endpoint_t *ep) {

	char *loc = (ep->ptype->location != NULL) ? ep->ptype->location(ep) : NULL;

	if (loc == NULL) {
		mem_append_str2(&loc, ep->ptype->name, ":");
	}
	return loc;
}

void provider_cleanup(endpoint_t *ep) {
	if (ep != NULL && ep->is_temporary && !ep->is_assigned) {
		if (reg_size(&ep->files) > 0) {
			// There still is an open file. The provider frees the endpoint
			// when the last file is closed and it is not temporary anymore.
			ep->is_temporary = 0;
		} else {
			log_debug("Freeing temporary endpoint %p\n", ep);
			provider_t *prevprov = ep->ptype;
			prevprov->freeep(ep);
		}
	}
}

static void provider_free_entry(registry_t *reg, void *entry) {
	(void)reg;
	((providers_t*)entry)->provider->free();
	mem_free(entry);
}

void provider_free() {

	drives_free();

	reg_free(&providers, provider_free_entry);
}

void provider_init() {

	reg_init(&providers, "providers", 10);

	provider_map = hash_init_stringkey_nocase(10, 7, name_from_provider);

	drives_init();

        // manually handle the initial provider
        fs_provider.init();

        ftp_provider.init();
	provider_register(&ftp_provider);

        ftps_provider.init();
	provider_register(&ftps_provider);

        sftp_provider.init();
	provider_register(&sftp_provider);

        http_provider.init();
	provider_register(&http_provider);

        https_provider.init();
	provider_register(&https_provider);

#ifndef _WIN32
        tcp_provider.init();
	provider_register(&tcp_provider);
#endif

	// These register themselves. They are freed in the reverse order, and a disk image can
	// be in a ZIP file, so di must be the last one
        zip_provider.init();
        di_provider.init();
}


int provider_chdir(int drive, drive_and_name_t *to_addr, charset_t cset) {

	log_info("Chdir provider '%s' with '%s' to drive %d\n", to_addr->drivename, to_addr->name, drive);

	if (to_addr->name == NULL || strlen((char*)to_addr->name) == 0) {
		// keep the drive as it is
		return CBM_ERROR_SYNTAX_INVAL;
	}

	drive_t *drv = drive_find(drive);
	if (drv == NULL) {
		return CBM_ERROR_DRIVE_NOT_READY;
	}

	// The new directory stack. Only replaces the one in the drive when all went well.
	endpoint_t *stack[MAX_CD_DEPTH];
	int depth = drv->cddepth;
	for (int i = 0; i < depth; i++) {
		stack[i] = drv->cdstack[i];
		stack[i]->is_assigned++;
	}

	int err = CBM_ERROR_OK;
	char *path = mem_alloc_str2((const char*) to_addr->name, "chdir_path");
	char *p = path;

	if (*p == '/') {
		// back to the assigned directory
		while (depth > 0) {
			depth--;
			stack[depth]->ptype->freeep(stack[depth]);
		}
	}

	// go through the path one by one, so each directory gets onto the stack
	while (err == CBM_ERROR_OK && *p != 0) {

		endpoint_t *current = (depth > 0) ? stack[depth - 1] : drv->ep;

		// find end of path part
		char *end = strchr(p, '/');
		if (end != NULL) {
			*end = 0;
		}

		if (p[0] == 0 || !strcmp(p, ".")) {
			// stay where we are
		} else
		if (!strcmp(p, "..")) {
			// never go above the assigned directory
			if (depth > 0) {
				depth--;
				current->ptype->freeep(current);
			}
		} else
		if (depth >= MAX_CD_DEPTH) {
			log_error("Too many directory levels\n");
			err = CBM_ERROR_DIR_ERROR;
		} else {
			endpoint_t *newep = NULL;
			drive_and_name_t name;
			drive_and_name_init(&name);
			name.name = (uint8_t*) p;

			err = provider_path_to_endpoint(current, &name, cset, &newep);

			if (err == CBM_ERROR_OK) {
				newep->is_assigned++;
				stack[depth++] = newep;
			}
		}
		p = (end != NULL) ? end + 1 : p + strlen(p);
	}

	if (err == CBM_ERROR_OK) {
		drive_set_cdstack(drv, stack, depth);
	} else {
		while (depth > 0) {
			depth--;
			stack[depth]->ptype->freeep(stack[depth]);
		}
	}
	mem_free(path);

	return err;
}


/*
 * dump the in-memory structures (for analysis / debug)
 */
void provider_dump() {
	int indent = 1;
	const char *prefix = dump_indent(indent);
	const char *eppref = dump_indent(indent+1);

	drives_dump(prefix, eppref);

	for (int i = 0; ; i++) {
		providers_t *p = reg_get(&providers, i);
		if (p != NULL) {
			log_debug("%s// Dumping provider %s\n", prefix, p->provider->name);
			log_debug("%s{\n", prefix);
			log_debug("%sname='%s';\n", eppref, p->provider->name);
			log_debug("%snative_charset='%s';\n", eppref, p->provider->native_charset);
			log_debug("%sprovider={\n", eppref);
			if (p->provider->dump != NULL) {
				p->provider->dump(indent+2);
			}
			log_debug("%s}\n", eppref);
			log_debug("%s}\n", prefix);
		} else {
			// no provider left
			break;
		}
	}
}

