/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Built with -O2 -D_FORTIFY_SOURCE=3 (Jamfile). The C++ headers are
	included too, to see that the fortified C headers work under them.
*/


#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "hardening_test.h"


#ifndef __HAIKU_FORTIFY_LEVEL
#	error "_FORTIFY_SOURCE is not in effect"
#endif


struct record {
	char	name[8];
	int		after;
};


// keeps the compiler from seeing the values
static volatile int sOpaque = 0;


int
fortify_level()
{
	return __HAIKU_FORTIFY_LEVEL;
}


int
fortify_fits()
{
	char buffer[32];
	record entry = {};
	int length = 16 + sOpaque;

	memset(buffer, 'x', length);
	buffer[length] = '\0';
	memcpy(entry.name, "1234567", 8 + sOpaque);
	strcpy(entry.name, "abc");
	strcat(entry.name, "def");
	strncat(entry.name, "ghijkl", 1);
	if (strcmp(entry.name, "abcdefg") != 0)
		return 1;

	snprintf(buffer, sizeof(buffer), "%d-%s", 42, "fits");
	if (strcmp(buffer, "42-fits") != 0)
		return 2;
	sprintf(buffer, "%s", "short");
	if (std::strcmp(buffer, "short") != 0)
		return 3;

	char* allocated = (char*)malloc(length);
	if (allocated == NULL)
		return 4;
	memset(allocated, 0, length);
	free(allocated);

	int fd = open("/dev/zero", O_RDONLY);
	if (fd < 0 || read(fd, buffer, sizeof(buffer)) != (ssize_t)sizeof(buffer))
		return 5;
	close(fd);

	char cwd[PATH_MAX];
	if (getcwd(cwd, sizeof(cwd)) == NULL)
		return 6;
	char resolved[PATH_MAX];
	if (realpath("/boot/system", resolved) == NULL)
		return 7;

	std::string text("C++ string");
	if (text.size() != 10)
		return 8;
	return 0;
}


/*!	Overflows the buffer the case names by length - its size bytes: must not
	return.
*/
int
fortify_overflow(int which, int length)
{
	char buffer[16];
	record entry = {};
	length += sOpaque;

	switch (which) {
		case 0:
		{
			char source[128] = {};
			memcpy(buffer, source, length);
			break;
		}
		case 1:
		{
			std::string text(length, 'y');
			strcpy(entry.name, text.c_str());
			break;
		}
		case 2:
			snprintf(buffer, length, "%s", "overflow");
			break;
		case 3:
		{
			char* allocated = (char*)malloc(length);
			if (allocated == NULL)
				return 4;
			memset(allocated, 0, length + 1);
			// used, or the compiler drops the memset() as a dead store
			buffer[0] = ((volatile char*)allocated)[length - 1];
			free(allocated);
			break;
		}
		case 4:
		{
			int fd = open("/dev/zero", O_RDONLY);
			read(fd, buffer, length);
			close(fd);
			break;
		}
		case 5:
		{
			std::string text(length, 'z');
			strcpy(buffer, "start");
			strcat(buffer, text.c_str());
			break;
		}
	}

	printf("  the overflow returned: %d %d\n", buffer[0], entry.after);
	return 3;
}
