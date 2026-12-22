
SERVER=../../pcserver

INCLUDES=-I.. -I$(SERVER) -I$(SERVER)/util -I$(SERVER)/os -I../../common
CFLAGS=-g -std=gnu11 -Wall -Wextra -funsigned-char -DSERVER -fsanitize=address,undefined
LIBS=-lncurses

SRC=$(SERVER)/drives.c $(SERVER)/util/log.c $(SERVER)/util/mem.c $(SERVER)/util/registry.c $(SERVER)/os/terminal.c ../../common/charconvert.c ../../common/wildcard.c
TESTSRC=../myunit.c

all: drivestest

tests: drivestest
	./drivestest -q

clean:
	rm -f drivestest

drivestest: drivestest.c ${SRC} ${TESTSRC}
	gcc ${CFLAGS} -o $@ ${INCLUDES} $^ ${LIBS}

.PHONY: all tests clean
