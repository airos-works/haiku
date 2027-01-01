// ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~
//
//  Copyright (c) 2001-2003, Haiku
//
//  This software is part of the Haiku distribution and is covered
//  by the MIT License.
//
//
//  File:        unchop.c
//  Author:      Daniel Reinhold (danielre@users.sf.net)
//  Description: recreates a file previously split with chop
//
// ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~

#include <OS.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>


static char sBlock[64 * 1024];


static int
append_file(int input, int output)
{
	for (;;) {
		ssize_t count = read(input, sBlock, sizeof(sBlock));
		if (count == 0)
			return 0;
		if (count < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}

		ssize_t offset = 0;
		while (offset < count) {
			ssize_t written = write(output, sBlock + offset, count - offset);
			if (written < 0 && errno == EINTR)
				continue;
			if (written <= 0) {
				if (written == 0)
					errno = EIO;
				return -1;
			}
			offset += written;
		}
	}
}


static int
join_parts(const char* name, int output)
{
	for (unsigned int i = 0; ; i++) {
		char part[B_PATH_NAME_LENGTH];
		if (snprintf(part, sizeof(part), "%s%02u", name, i) >= (int)sizeof(part)) {
			fprintf(stderr, "Chunk name too long\n");
			return 1;
		}

		int input = open(part, O_RDONLY | O_NONBLOCK);
		if (input < 0) {
			if (i > 0 && errno == ENOENT)
				return 0;
			perror(part);
			return 1;
		}

		struct stat info;
		if (fstat(input, &info) != 0 || !S_ISREG(info.st_mode)) {
			fprintf(stderr, "Cannot read chunk '%s' as a regular file\n", part);
			close(input);
			return 1;
		}
		if (append_file(input, output) != 0) {
			perror(part);
			close(input);
			return 1;
		}
		close(input);
	}
}


int
main(int argc, char** argv)
{
	if (argc != 2 || strcmp(argv[1], "--help") == 0) {
		printf("Usage: unchop file\n");
		printf("Concatenates files named file00, file01... into file\n");
		return argc == 2 ? 0 : 1;
	}

	// Keep the temporary file on the destination volume for rename().
	const char* name = argv[1];
	const char* slash = strrchr(name, '/');
	int prefix = slash == NULL ? 0 : slash - name + 1;
	char temp[B_PATH_NAME_LENGTH];
	if (snprintf(temp, sizeof(temp), "%.*s.unchop-XXXXXX", prefix, name)
		>= (int)sizeof(temp)) {
		fprintf(stderr, "Destination path too long\n");
		return 1;
	}

	int output = mkstemp(temp);
	if (output < 0) {
		perror(temp);
		return 1;
	}

	int result = join_parts(name, output);
	if (close(output) != 0) {
		perror(temp);
		result = 1;
	}
	if (result == 0) {
		if (rename(temp, name) == 0)
			return 0;
		perror(name);
	}
	unlink(temp);
	return 1;
}
