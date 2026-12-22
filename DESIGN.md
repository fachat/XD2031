
# XD2031 architecture and design

The XD2031 consists of two major parts:

- An AtMega firmware that handles the I/O lines for an IEEE488 bus (and in some cases
  also a serial IEC bus) to connect to Commodore computers. It acts as a disk drive,
  and communicates with a server via a serial line (over USB)
- A PC server, that can connect to a serial line device (/dev/tty\*) and receive commands
  to open, serve, close files and connections to the internet etc.

There are two additional components used for testing:

- A test runner that can read scripts for serial line communication and drive the 
  the PC server via socket connection (instead of serial line), and compare 
  the expected outcome of the communication
- A test runner that can read scripts for the Commodore IEEE488/IEC bus protocol.
  It drives a PC-compiled version of the firmware (via socket), that then drives
  the PC server via socket as well.

Test scripts that set up the runners, and firmware / PC server under test also 
set up sample Commodore disk images, that can be compared to the expected state
of the disk image. 

In some cases, deviations are accepted and those are also stored as ".expected" files.

## Internals

The architecture of the software on the PC side is tried to be modular, so features can be clearly
tested, and also features can be stacked in a single request. An example:

A file can be used that is in a directory, and is a Disk image file itself. The path
can then even point into the disk image file, which could contain another disk image
file, and so on. Also filename conversions should be done on-the-fly, like P00 files
that have the actual filenam in the file itself.
As a bonus, internet files can be used in such a way as well, using a HTTP or FTP
provider (with the latter allowing to show the directory).

## Current issues / todos:

- A lot of unit tests for different components do not exist (yet)
- the main resolver, that resolves a path on the PC server does not work reliably. Esp. it seems to have issues with 
  CDing to the parent directory using "..".
- 



