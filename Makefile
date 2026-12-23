# First target, invoked by "make" without parameters
code:	pcserver cmds xdshell firmware imgtool testrunner

all:	pcserver testrunner firmware doc samples imgtool cmds xdshell unittests

local:	pcserver testrunner sockserv samples imgtool cmds xdshell unittests

samples: sample/telnet sample/u1test sample/webcat

pcserver:
	make -C pcserver

imgtool:
	make -C imgtool

firmware:
	make -C firmware zoo

cmds:
	make -C cmds

xdshell:
	make -C xdshell

doc:
	make -C pcserver doc
	make -C firmware doc
clean:
	make -C pcserver veryclean
	make -C imgtool clean
	make -C firmware veryclean
	make -C testrunner clean
	make -C cmds veryclean
	make -C xdshell veryclean
	make -C unittests clean

install:
	make -C pcserver install
	make -C imgtool install
	make -C cmds install
	make -C xdshell install

uninstall:
	make -C pcserver uninstall
	make -C imgtool uninstall
	make -C xdshell uninstall

testrunner:
	make -C testrunner

unittests:
	make -C unittests

sockserv:
	DEVICE=sockserv make -C firmware

tests: pcserver testrunner sockserv
	@rc=0; for d in unittests servertests fwtests; do $(MAKE) -C $$d tests || rc=1; done; exit $$rc

rebuildserver: clean pcserver xdshell cmds
	
sample/webcat: doc/webcat.lst
	petcat -l 0401 -w4 doc/webcat.lst > sample/webcat
sample/telnet: doc/telnet.lst
	petcat -l 0401 -w4 doc/telnet.lst > sample/telnet
sample/u1test: doc/u1test.lst
	petcat -l 0401 -w4 doc/u1test.lst > sample/u1test

.PHONY:	pcserver install uninstall firmware doc imgtool testrunner cmds xdshell unittests
