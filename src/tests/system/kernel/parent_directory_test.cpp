/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Looks up ".." in a directory that was already removed, and makes new
	directories until one gets its inode. ".." must lead to the new one's parent
	then, and getcwd() must work there.

	Usage: parent_directory_test [directory [rounds]]
*/


#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>


static const int kNewDirectories = 16;


static bool
make(char* path, const char* format, const char* base, int a, int b)
{
	snprintf(path, PATH_MAX, format, base, a, b);
	return mkdir(path, 0755) == 0;
}


int
main(int argc, char** argv)
{
	const int rounds = argc > 2 ? atoi(argv[2]) : 50;
	char base[PATH_MAX];
	if (chdir(argc > 1 ? argv[1] : ".") != 0
		|| getcwd(base, sizeof(base)) == NULL) {
		perror("directory");
		return 1;
	}
	const size_t length = strlen(base);
	snprintf(base + length, sizeof(base) - length, "/parent_directory_test-%d",
		(int)getpid());
	if (mkdir(base, 0755) != 0) {
		perror(base);
		return 1;
	}

	int reused = 0;
	int wrong = 0;
	for (int round = 0; round < rounds; round++) {
		char oldParent[PATH_MAX];
		char old[PATH_MAX];
		struct stat oldStat;
		struct stat st;
		if (!make(oldParent, "%s/old%d", base, round, 0)
			|| !make(old, "%s/old%d/removed", base, round, 0)
			|| chdir(old) != 0 || stat(".", &oldStat) != 0 || rmdir(old) != 0) {
			perror("old directory");
			return 1;
		}
		stat("..", &st);
			// may fail, or not
		if (chdir(base) != 0) {
			perror(base);
			return 1;
		}

		for (int i = 0; i < kNewDirectories; i++) {
			char parent[PATH_MAX];
			char path[PATH_MAX];
			struct stat parentStat;
			if (!make(parent, "%s/new%d-%d", base, round, i)
				|| !make(path, "%s/new%d-%d/created", base, round, i)
				|| stat(parent, &parentStat) != 0 || chdir(path) != 0
				|| stat(".", &st) != 0) {
				perror("new directory");
				return 1;
			}
			if (st.st_ino == oldStat.st_ino) {
				reused++;
				char current[PATH_MAX];
				if (stat("..", &st) != 0 || st.st_ino != parentStat.st_ino
					|| getcwd(current, sizeof(current)) == NULL
					|| strcmp(current, path) != 0) {
					wrong++;
				}
			}
			if (chdir(base) != 0 || rmdir(path) != 0 || rmdir(parent) != 0) {
				perror(path);
				return 1;
			}
		}
		rmdir(oldParent);
	}

	if (chdir("/") != 0 || rmdir(base) != 0)
		perror(base);

	printf("%d inodes used again in %d rounds, %d of them with a wrong parent\n%s\n",
		reused, rounds, wrong, wrong != 0 ? "FAILED"
			: reused == 0 ? "PASSED, but nothing was tested" : "PASSED");
	return wrong != 0 ? 1 : 0;
}
