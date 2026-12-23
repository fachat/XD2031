
TARGET=xdshell

SRC=$(wildcard *.c) ../common/errnames.c

# note: no pcserver here, as this does not use any of its modules
INCPATHS=. ../common

EXTCFLAGS=-D_GNU_SOURCE -DPCTEST

include ../pcserver/Makefile.common

# Needs neither curl and zlib, nor the ncurses without wide characters
NCURSES=$(shell pkg-config --libs ncursesw 2>/dev/null || echo -lncurses)
LDFLAGS:=$(filter-out -lcurl -lz -lncurses,$(LDFLAGS)) $(NCURSES)

.PHONY: all install uninstall
