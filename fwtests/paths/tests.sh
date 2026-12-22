#!/bin/bash
#
# Tests changing directories and using paths from the Commodore side
# See ../../servertests/paths for more detailed tests of the PC server.
#
# Call this script without params to run all *.frs tests in this directory
# Providing a .frs file as parameter only runs the given test script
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
	mkdir -p tree/sub/deep
	printf FILE1 > tree/file1
	printf FILE2 > tree/sub/file2
	printf FILE3 > tree/sub/deep/file3
	cp disk.d64 tree/disk.d64
'

# remove after tests
CLEANDIRS="tree"

# server options
SERVEROPTS="-v -A0:=fs:tree"

# firmware options
# switch off drive in error messages
FWOPTS=-Xsock488:E=-

EXCLUDE=""
FILTER=

########################
# source and execute actual functionality
. ../func.sh

