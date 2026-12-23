
# Links the complete server except for its main program, so the commands can be called
# directly, with real files in a temporary directory

SERVER=../../pcserver

# note: "-I.." must be last, as its config.h is for the firmware
INCLUDES=-I$(SERVER) -I$(SERVER)/util -I$(SERVER)/os -I$(SERVER)/handler -I$(SERVER)/posix -I../../common -I..
CFLAGS=-g -std=gnu11 -Wall -funsigned-char -DSERVER -fsanitize=address,undefined
LIBS=-lncurses -lcurl -lz

SRC=$(filter-out $(SERVER)/xdserver.c, $(wildcard $(SERVER)/*.c)) $(wildcard $(SERVER)/util/*.c) \
	$(wildcard $(SERVER)/os/*.c) $(wildcard $(SERVER)/handler/*.c) $(wildcard $(SERVER)/posix/*.c) \
	$(wildcard ../../common/*.c)
TESTSRC=../myunit.c

all: servertest randomtest

tests: servertest randomtest
	./servertest -q
	./randomtest

clean:
	rm -f servertest randomtest server.a; rm -rf obj

servertest: servertest.c ${TESTSRC} server.a
	gcc ${CFLAGS} -o $@ ${INCLUDES} $^ ${LIBS}

randomtest: randomtest.c server.a
	gcc ${CFLAGS} -o $@ ${INCLUDES} $^ ${LIBS}

# compile the server only once for both programs
server.a: ${SRC} $(wildcard $(SERVER)/*.h) $(wildcard $(SERVER)/*/*.h) $(wildcard ../../common/*.h)
	rm -rf obj $@; mkdir obj
	cd obj && gcc ${CFLAGS} -c $(patsubst -I%,-I../%,${INCLUDES}) $(addprefix ../,${SRC})
	ar rc $@ obj/*.o
	rm -rf obj

.PHONY: all tests clean
