
# Tests everything except for the user interface. Needs a compiled ../../pcserver/xdserver

XDSHELL=../../xdshell

INCLUDES=-I$(XDSHELL) -I../../common -I..
CFLAGS=-g -std=gnu11 -Wall -Wextra -funsigned-char -D_GNU_SOURCE -DPCTEST -fsanitize=address,undefined

SRC=$(XDSHELL)/settings.c $(XDSHELL)/server.c ../../common/errnames.c
TESTSRC=../myunit.c

all: xdshelltest

tests: xdshelltest
	./xdshelltest -q

clean:
	rm -f xdshelltest

xdshelltest: xdshelltest.c ${SRC} ${TESTSRC} $(wildcard $(XDSHELL)/*.h)
	gcc ${CFLAGS} -o $@ ${INCLUDES} $(filter %.c,$^)

.PHONY: all tests clean
