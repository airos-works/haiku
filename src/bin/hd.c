// ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~
//
//  Copyright (c) 2001-2003, Haiku
//
//  This software is part of the Haiku distribution and is covered
//  by the MIT License.
//
//
//  File:        hd.c
//  Author:      Daniel Reinhold (danielre@users.sf.net)
//  Description: hex dump utility
//
// ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~ ~

#include <OS.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>


void  display   (uint64, uint8 *, size_t);
void  dump_file (FILE *);
char *hexbytes  (uint8 *, size_t);
char *printable (uint8 *, size_t);
void  usage     (void);


static int BytesBetweenSpace = 1;


void
usage ()
{
	printf ("Usage:\thd [-n N] [file]\n");
	printf("\t-n expects a number between 1 and 16 and specifies\n");
    printf("\tthe number of bytes between spaces.\n");
    printf("\n\tIf no file is specified, input is read from stdin\n");
}


int
main(int argc, char *argv[])
{
	int index = 1;
	if (argc > 1 && strcmp(argv[1], "--help") == 0) {
		usage();
		return 0;
	}
	if (argc > 1 && strcmp(argv[1], "-n") == 0) {
		char* end;
		long group = argc > 2 ? strtol(argv[2], &end, 10) : 0;
		if (group < 1 || group > 16 || *end != '\0') {
			fprintf(stderr, "-n expects a number between 1 and 16\n");
			return 1;
		}
		BytesBetweenSpace = group;
		index += 2;
	}
	if (argc > index + 1) {
		usage();
		return 1;
	}

	FILE* input = stdin;
	if (index < argc) {
		input = fopen(argv[index], "rb");
		if (input == NULL) {
			perror(argv[index]);
			return 1;
		}
	}

	dump_file(input);
	int failed = ferror(input);
	if (failed)
		perror(index < argc ? argv[index] : "stdin");
	if (input != stdin)
		fclose(input);
	putchar('\n');
	return failed || fflush(stdout) != 0 || ferror(stdout) ? 1 : 0;
}


void
dump_file(FILE *fp)
{
	size_t got;
	uint64 offset = 0;
	uint8  data[16];
	
	while ((got = fread(data, 1, 16, fp)) == 16) {
		display(offset, data, got);
		offset += 16;
	}
	
	if (got > 0) {
		display(offset, data, got);
	}
}


void
display(uint64 offset, uint8 *data, size_t size)
{
	printf("%08" B_PRIx64 " ", offset);
	printf("  %s ", hexbytes(data, size));
	printf("%16s ", printable(data, size));
	
	putchar('\n');
}


char *
hexbytes(uint8 *s, size_t size)
{
	static char buf[64];
	char *p = buf;
	uint8 c;
	size_t i;
	int   n = 0;
	
	for (i = 0; i < 16; ++i) {
		if (i < size) {
			c = s[i];
			*p++ = "0123456789abcdef"[c / 16];
			*p++ = "0123456789abcdef"[c % 16];
		} else {
			*p++ = ' ';
			*p++ = ' ';
		}
		
		if (++n == BytesBetweenSpace) {
			*p++ = ' ';
			n = 0;
		}
		
		if ((i == 7) && (BytesBetweenSpace == 1))
			*p++ = ' ';
	}
	*p++ = ' ';
	*p = 0;
	
	return buf;
}


char *
printable (uint8 *s, size_t size)
{
	static char buf[17];
	for (size_t i = 0; i < 16; i++)
		buf[i] = i < size ? (isgraph(s[i]) ? s[i] : '.') : ' ';
	buf[16] = 0;
	return buf;
}
