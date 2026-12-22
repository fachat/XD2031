/*
    Titel:	 Socket server - Configuration
    Funktion: common configurations
    Copyright (C) 2012,14  Andre Fachat <afachat@gmx.de>
    Copyright (C) 2008  Thomas Winkler <t.winkler@tirol.com>

    This program is free software; you can redistribute it and/or
    modify it under the terms of the GNU General Public License
    as published by the Free Software Foundation; either version 2
    of the License, or (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
    MA  02110-1301, USA.
*/  
    
#ifndef CONFIG_H
#define CONFIG_H

// compile time default device address
#define DEV_ADDR                        8
    
// buffer sizes
#define CONFIG_COMMAND_BUFFER_SIZE      120
#define CONFIG_ERROR_BUFFER_SIZE        46
    
// REL files and block commands need the direct buffers
#define	HAS_BUFFERS

// number of direct buffers (for U1/U2/B-* commands)
// Note: 12 is the number of buffers in the old dual drives, which we use to test
#define	CONFIG_NUM_DIRECT_BUFFERS	12
    
// max. opened files for FAT provider (SD card provider)
#define FAT_MAX_FILES			4
    
// max. drives for the FAT provider (each holds a current directory)
#define FAT_MAX_ASSIGNS                 10

// number of maximum open channels
#define       MAX_CHANNELS              4  
    
#endif	/* 
 */
