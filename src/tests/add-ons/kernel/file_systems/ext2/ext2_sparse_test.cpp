/*
 * Copyright 2027, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


// Compile on the host and run with "sparse create". Use debugfs on a
// 1 KiB block image to "write sparse /sparse". For ext4 also run
// "fallocate /sparse 0 2" to test an unwritten extent. On Haiku, run
// with the path of that file, then again with "check" after remounting.

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>


static const int kGroups = 530;


static int
check(int fd, bool written)
{
	for (int i = 0; i < kGroups; i++) {
		char expected[4096] = {};
		memset(expected + 3072, i % 249 + 1, 1024);
		if (written)
			memset(expected + 1040, 'A' + i % 26, 900);

		char data[4096];
		if (pread(fd, data, sizeof(data), i * 4096) != sizeof(data)
			|| memcmp(data, expected, sizeof(data)) != 0) {
			fprintf(stderr, "wrong data in group %d\n", i);
			return 1;
		}
	}
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc == 3 && strcmp(argv[2], "create") == 0) {
		int fd = open(argv[1], O_CREAT | O_EXCL | O_WRONLY, 0644);
		if (fd < 0) {
			perror("open");
			return 1;
		}
		for (int i = 0; i < kGroups; i++) {
			char data[1024];
			memset(data, i % 249 + 1, sizeof(data));
			if (pwrite(fd, data, sizeof(data), i * 4096 + 3072)
				!= sizeof(data)) {
				perror("pwrite");
				return 1;
			}
		}
		return close(fd) == 0 ? 0 : 1;
	}

	if (argc < 2 || argc > 3
		|| (argc == 3 && strcmp(argv[2], "check") != 0)) {
		fprintf(stderr, "usage: %s path [create|check]\n", argv[0]);
		return 1;
	}

	int fd = open(argv[1], argc == 2 ? O_RDWR : O_RDONLY);
	if (fd < 0) {
		perror("open");
		return 1;
	}

	if (argc == 2) {
		// Read first to populate the file map. Insert out of order into
		// existing indirect blocks and a multi-level extent tree.
		if (check(fd, false) != 0)
			return 1;
		for (int j = 0; j < kGroups; j++) {
			int i = j * 137 % kGroups;
			char buffer[900];
			memset(buffer, 'A' + i % 26, sizeof(buffer));
			if (pwrite(fd, buffer, sizeof(buffer), i * 4096 + 1040)
				!= sizeof(buffer)) {
				perror("pwrite");
				return 1;
			}
		}
		if (fsync(fd) != 0) {
			perror("fsync");
			return 1;
		}
	}

	int result = check(fd, true);
	close(fd);
	if (result == 0)
		printf("%d groups verified\n", kGroups);
	return result;
}
