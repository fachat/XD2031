#!/bin/bash
#
# Tests for resolving paths, with the focus on paths that do not exist and on 
# other errors. The server must survive all of them.
#
# Call this script without params to run all *.trs tests in this directory
# Providing a .trs file as parameter only runs the given test script
# See ../func.sh for the options
#

THISDIR=`dirname $0`

# necessary files to copy to temp
TESTFILES="disk.d64"

# files to compare after test
COMPAREFILES=""

# each test starts with a fresh directory tree in drive 0
CUSTOMPRECMD='
	rm -rf tree
	mkdir -p tree/sub/deep tree/sub/gone
	printf FILE1 > tree/file1
	printf FILE2 > tree/sub/file2
	printf FILE3 > tree/sub/deep/file3
	cp disk.d64 tree/disk.d64
	# x00 file with a valid ID, but without the zero-byte after the file name
	printf "C64File\\0NAMENAMENAMENAMEXXXXXXXXXXXX" > tree/bad.P00
	# x00 file that is too short for the header
	printf "C64" > tree/short.S00
	# not a disk image
	printf "x" > tree/bad.d64
'

# remove after tests
CLEANDIRS="tree"

# find files that are not closed
ulimit -n 32

# server options
SERVEROPTS="-v -A0:=fs:tree"

# tsr scripts from the directory to exclude
EXCLUDE=""

########################
# source and execute actual functionality
. ../func.sh

