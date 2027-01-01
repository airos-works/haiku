// ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~
//
//  Copyright (c) 2001-2003, Haiku
//
//  This software is part of the Haiku distribution and is covered
//  by the MIT License.
//
//
//  File:        chop.c
//  Author:      Daniel Reinhold (danielre@users.sf.net)
//  Description: splits one file into a collection of smaller files
//
//  Notes:
//  This program was written such that it would have identical output as from
//  the original chop program included with BeOS R5. However, there are a few
//  minor differences:
//
//  a) using "chop -n" (with no other args) crashes the original version,
//     but not this one.
//
//  b) filenames are enclosed in single quotes here, but are not in the original.
//     It is generally better to enquote filenames for error messages so that
//     problems with the name (e.g extra space chars) can be more easily detected.
//
//  c) this version checks for validity of the input file (including file size)
//     before there is any attempt to open it -- this changes the error output
//     slightly from the original in some situations. It can also prevent some
//     weirdness. For example, the original version will take a command such as:
//
//         chop /dev/ports/serial1
//
//     and attempt to open the device. If serial1 is unused, this will actually
//     block while waiting for data from the serial port. This version will never
//     encounter that because the device will be found to have size 0 which will
//     abort immediately. Since the semantics of chop don't make sense for such
//     devices as the source, this is really the better behavior (provided that
//     anyone ever attempts to use such strange arguments, which is unlikely).
//
// ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~

#include <OS.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>


int  chop_file (int, char *, off_t);
int  do_chop   (char *);
void usage     (void);


// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// globals

#define BLOCKSIZE 64 * 1024        // file data is read in BLOCKSIZE blocks
static char Block[BLOCKSIZE];      // and stored in the global Block array

static off_t KBytesPerChunk = 1400;  // determines size of output files


void
usage()
{
	printf("Usage: chop [-n kbyte_per_chunk] file\n");
	printf("Splits file into smaller files named file00, file01...\n");
	printf("Default split size is 1400k\n");
}



int
main(int argc, char *argv[])
{
	const char* number = NULL;
	if (argc == 2 && strcmp(argv[1], "--help") == 0) {
		usage();
		return 0;
	}
	if (argc == 4 && strcmp(argv[1], "-n") == 0)
		number = argv[2];
	else if (argc != 2 || strcmp(argv[1], "-n") == 0) {
		usage();
		return 1;
	}

	if (number != NULL) {
		char* end;
		errno = 0;
		KBytesPerChunk = strtoll(number, &end, 10);
		if (!isdigit((unsigned char)*number) || *end != '\0' || errno != 0
			|| KBytesPerChunk < 1 || KBytesPerChunk > INT64_MAX / 1024) {
			fprintf(stderr, "Invalid chunk size: %s\n", number);
			return 1;
		}
	}

	int result = do_chop(argv[argc - 1]);
	putchar('\n');
	return result;
}


int
do_chop(char* name)
{
	int fd = open(name, O_RDONLY | O_NONBLOCK);
	if (fd < 0) {
		perror(name);
		return 1;
	}

	struct stat info;
	int result = 1;
	if (fstat(fd, &info) != 0)
		perror(name);
	else if (!S_ISREG(info.st_mode))
		fprintf(stderr, "'%s' is not a regular file\n", name);
	else if (info.st_size < KBytesPerChunk * 1024)
		fprintf(stderr, "'%s': file is already small enough\n", name);
	else
		result = chop_file(fd, name, info.st_size);

	close(fd);
	return result;
}


int
chop_file(int input, char* name, off_t remaining)
{
	const off_t chunkSize = KBytesPerChunk * 1024;
	printf("Chopping up %s into %" B_PRIdOFF " kbyte chunks\n", name,
		KBytesPerChunk);

	for (off_t index = 0; remaining > 0; index++) {
		char part[B_PATH_NAME_LENGTH];
		if (snprintf(part, sizeof(part), "%s%02" B_PRIdOFF, name, index)
			>= (int)sizeof(part)) {
			fprintf(stderr, "Chunk name too long\n");
			return 1;
		}

		int output = open(part, O_WRONLY | O_CREAT | O_EXCL, 0666);
		if (output < 0) {
			perror(part);
			return 1;
		}

		off_t left = remaining < chunkSize ? remaining : chunkSize;
		while (left > 0) {
			size_t size = left < BLOCKSIZE ? (size_t)left : sizeof(Block);
			ssize_t count = read(input, Block, size);
			if (count < 0 && errno == EINTR)
				continue;
			if (count <= 0) {
				if (count == 0)
					errno = EIO;
				perror(name);
				break;
			}

			ssize_t offset = 0;
			while (offset < count) {
				ssize_t written = write(output, Block + offset, count - offset);
				if (written < 0 && errno == EINTR)
					continue;
				if (written <= 0) {
					if (written == 0)
						errno = EIO;
					perror(part);
					break;
				}
				offset += written;
			}
			if (offset != count)
				break;
			left -= count;
			remaining -= count;
		}

		int result = close(output);
		if (result != 0)
			perror(part);
		if (result != 0 || left != 0) {
			unlink(part);
			return 1;
		}
	}
	return 0;
}
