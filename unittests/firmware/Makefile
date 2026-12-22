
# Tests firmware code on the PC: the conversion of directory entries, and the provider for
# FAT file systems on SD cards, with an emulated card in memory

FW=../../firmware

INCLUDES=-I$(FW) -I$(FW)/fatfs -I$(FW)/rtc -I$(FW)/sockserv -I$(FW)/pc -I../../common -I..
# note: FatFS uses unaligned access on purpose
CFLAGS=-g -std=gnu11 -Wall -funsigned-char -DPC -DUSE_FAT -DSW_NAME=\"XD2031\" -fsanitize=address,undefined -fno-sanitize=alignment

SRC=$(FW)/dirconverter.c $(FW)/packet.c $(FW)/fatfs/fat_provider.c $(FW)/fatfs/ff.c $(FW)/fatfs/dir.c \
	$(FW)/fatfs/errcompat.c $(FW)/fatfs/option/ccsbcs.c \
	../../common/charconvert.c ../../common/wildcard.c ../../common/name.c ../../common/cmdnames.c
TESTSRC=../myunit.c

all: firmwaretest

tests: firmwaretest
	./firmwaretest -q

clean:
	rm -f firmwaretest

firmwaretest: firmwaretest.c ${SRC} ${TESTSRC}
	gcc ${CFLAGS} -o $@ ${INCLUDES} $^

.PHONY: all tests clean
