/*
 * Copyright 2027, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


// Run in an empty directory on an indexed volume with 1 KiB blocks. Run
// again with "check" after unmounting and remounting the volume (#707).

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>


int
main(int argc, char** argv)
{
	const int kCount = 4000;
	const bool create = argc == 1;
	if (argc > 2 || (!create && strcmp(argv[1], "check") != 0)) {
		fprintf(stderr, "usage: %s [check]\n", argv[0]);
		return 1;
	}

	for (int i = 0; i < kCount; i++) {
		char name[64];
		snprintf(name, sizeof(name), "%060d", i);
		int fd = open(name, create ? O_CREAT | O_EXCL | O_WRONLY : O_RDONLY, 0644);
		if (fd < 0) {
			fprintf(stderr, "open %d: %s\n", i, strerror(errno));
			return 1;
		}
		int value = -1;
		if (create ? write(fd, &i, sizeof(i)) != sizeof(i)
			: read(fd, &value, sizeof(value)) != sizeof(value) || value != i) {
			fprintf(stderr, "wrong contents at %d\n", i);
			return 1;
		}
		close(fd);
	}

	DIR* dir = opendir(".");
	if (dir == NULL)
		return 1;
	int count = 0;
	while (dirent* entry = readdir(dir)) {
		if (entry->d_name[0] != '.')
			count++;
	}
	closedir(dir);
	printf("%d names, expected %d\n", count, kCount);
	return count == kCount ? 0 : 1;
}
