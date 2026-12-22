
Tests with two assigned drives, recorded with a CBM 4040 in VICE.

Some scripts have a "*.frs_expected" file, as XD2031 differs from CBM DOS on purpose:

copy0		CBM DOS does not allow wildcards in the source name of a COPY and returns 
		30, SYNTAX ERROR. XD2031 copies the first file that matches.

drv1, scratch2, scratch3, scratch4, scratch5
		After an operation on both drives, CBM DOS starts the next directory without a 
		drive number (LOAD"$") with the drive that was handled last. XD2031 can have up to
		ten drives, and starts with the drive that was given last in a command.
