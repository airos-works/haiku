/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Many threads create, rename, remove, open and look up files at once.

	Aims at what the kernel does with vnodes, their references and the entry
	cache. All threads work in the same few directories and largely on the same
	names, where nearly everything may fail; what they find must make sense,
	though: a file has the content of its inode. In addition each thread has
	names of its own there, for which the outcome is known: a file that was
	created is found, with the node ID it had, one that was renamed or removed
	is not (also not in the entry cache).

	With "lose", the volume may be unmounted meanwhile: then an error only ends
	the test, and success is that the system survives. A script can mount and
	unmount the volume while this is running.

	Usage: vnode_race_test [seconds [directory [threads [lose]]]]
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>


static const int kDirectories = 4;
static const int kSharedNames = 64;
static const int kMaxThreads = 64;
static const int kStallLimit = 60;
	// seconds

static char sBase[B_PATH_NAME_LENGTH];
static bool sMayLose = false;
static volatile bool sStop = false;
static int32 sErrors = 0;
static int64 sRounds[kMaxThreads];
static int64 sZeros = 0;
static int64 sStale = 0;


static void
fail(const char* what, const char* path)
{
	const int error = errno;
	if (!sMayLose) {
		fprintf(stderr, "error: %s %s: %s\n", what, path, strerror(error));
		atomic_add(&sErrors, 1);
	}
	sStop = true;
}


static uint32
next_random(uint32& state)
{
	state = state * 1664525 + 1013904223;
	return state >> 8;
}


static void
shared_path(uint32& random, char* path, size_t size)
{
	snprintf(path, size, "%s/%s%" B_PRIu32 "/shared-%" B_PRIu32, sBase,
		next_random(random) % 2 == 0 ? "link" : "d",
		next_random(random) % kDirectories,
		next_random(random) % kSharedNames);
}


/*!	What happens to the shared names depends on the other threads. */
static void
use_shared_name(uint32& random)
{
	char path[B_PATH_NAME_LENGTH];
	char newPath[B_PATH_NAME_LENGTH];
	shared_path(random, path, sizeof(path));
	struct stat st;

	switch (next_random(random) % 8) {
		case 0:
		case 1:
		{
			const int fd = open(path, O_CREAT | O_RDWR, 0644);
			if (fd < 0)
				break;
			// its content is its node ID
			ino_t node = 0;
			if (fstat(fd, &st) != 0) {
				fail("fstat()", path);
				close(fd);
				break;
			}
			if (pread(fd, &node, sizeof(node), 0) == sizeof(node)
				&& node != st.st_ino) {
				// Someone may just be writing it for the first time: the file
				// has its new size before the data. Then it is right soon, or
				// after some seconds when the writer has to wait for memory.
				// If it is not, this is the content of another file.
				const ino_t first = node;
				for (int i = 0; i < 3000 && node != st.st_ino; i++) {
					snooze(10000);
					pread(fd, &node, sizeof(node), 0);
				}
				if (node == st.st_ino)
					atomic_add64(first == 0 ? &sZeros : &sStale, 1);
				else {
					fprintf(stderr, "node %" B_PRIdINO " contains %" B_PRIdINO
						", then %" B_PRIdINO "\n", st.st_ino, first, node);
					errno = B_BAD_DATA;
					fail("content of", path);
				}
			}
			node = st.st_ino;
			pwrite(fd, &node, sizeof(node), 0);
			close(fd);
			break;
		}
		case 2:
			unlink(path);
			break;
		case 3:
			shared_path(random, newPath, sizeof(newPath));
			rename(path, newPath);
			break;
		case 4:
		{
			snprintf(newPath, sizeof(newPath), "%s/d%" B_PRIu32, sBase,
				next_random(random) % kDirectories);
			DIR* directory = opendir(newPath);
			if (directory == NULL)
				break;
			while (dirent* entry = readdir(directory))
				fstatat(dirfd(directory), entry->d_name, &st, 0);
			closedir(directory);
			break;
		}
		default:
			stat(path, &st);
			break;
	}
}


/*!	Nobody else touches these. */
static void
use_own_name(uint32& random, int thread, uint32 round)
{
	char path[B_PATH_NAME_LENGTH];
	char newPath[B_PATH_NAME_LENGTH];
	const int directory = next_random(random) % kDirectories;
	const int newDirectory = next_random(random) % kDirectories;
	snprintf(path, sizeof(path), "%s/link%d/own-%d-%" B_PRIu32, sBase,
		directory, thread, round % 8);
	snprintf(newPath, sizeof(newPath), "%s/d%d/../d%d/new-%d-%" B_PRIu32, sBase,
		directory, newDirectory, thread, round % 8);

	struct stat st;
	if (stat(path, &st) == 0) {
		errno = B_FILE_EXISTS;
		return fail("before creating", path);
	}
	const int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0644);
	if (fd < 0)
		return fail("creating", path);
	if (fstat(fd, &st) != 0) {
		fail("fstat()", path);
		close(fd);
		return;
	}
	const ino_t node = st.st_ino;
	const bool closeLater = next_random(random) % 2 == 0;
	if (!closeLater)
		close(fd);

	if (stat(path, &st) != 0)
		fail("finding the new", path);
	else if (st.st_ino != node) {
		errno = B_BAD_DATA;
		fail("node ID of the new", path);
	}

	if (rename(path, newPath) != 0)
		fail("renaming", path);
	else if (stat(path, &st) == 0) {
		errno = B_FILE_EXISTS;
		fail("after renaming", path);
	} else if (stat(newPath, &st) != 0)
		fail("finding the renamed", newPath);
	else if (st.st_ino != node) {
		errno = B_BAD_DATA;
		fail("node ID of the renamed", newPath);
	}

	if (unlink(newPath) != 0)
		fail("removing", newPath);
	else if (stat(newPath, &st) == 0) {
		errno = B_FILE_EXISTS;
		fail("after removing", newPath);
	}

	if (closeLater)
		close(fd);
}


static void*
worker(void* _index)
{
	const int index = (int)(addr_t)_index;
	uint32 random = 77 * index + 1;
	for (uint32 round = 0; !sStop; round++) {
		if (next_random(random) % 4 == 0)
			use_own_name(random, index, round);
		else
			use_shared_name(random);
		atomic_add64(&sRounds[index], 1);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 10;
	const char* directory = argc > 2 ? argv[2] : ".";
	int threadCount = argc > 3 ? atoi(argv[3]) : 16;
	sMayLose = argc > 4 && strcmp(argv[4], "lose") == 0;
	if (threadCount < 1 || threadCount > kMaxThreads)
		threadCount = kMaxThreads;

	snprintf(sBase, sizeof(sBase), "%s/vnode_race_test.%d", directory,
		(int)getpid());
	if (mkdir(sBase, 0755) != 0) {
		perror(sBase);
		return sMayLose ? 0 : 1;
	}
	for (int i = 0; i < kDirectories; i++) {
		char path[B_PATH_NAME_LENGTH];
		char target[16];
		snprintf(path, sizeof(path), "%s/d%d", sBase, i);
		mkdir(path, 0755);
		snprintf(path, sizeof(path), "%s/link%d", sBase, i);
		snprintf(target, sizeof(target), "d%d", i);
		symlink(target, path);
	}

	pthread_t threads[kMaxThreads];
	for (int i = 0; i < threadCount; i++)
		pthread_create(&threads[i], NULL, worker, (void*)(addr_t)i);

	int64 lastRounds[kMaxThreads] = {};
	int stalled[kMaxThreads] = {};
	for (int second = 0; second < seconds && !sStop; second++) {
		sleep(1);
		for (int i = 0; i < threadCount; i++) {
			const int64 rounds = atomic_get64(&sRounds[i]);
			stalled[i] = rounds == lastRounds[i] ? stalled[i] + 1 : 0;
			lastRounds[i] = rounds;
			if (stalled[i] >= kStallLimit) {
				fprintf(stderr, "FAILED: thread %d hangs\n", i);
				_exit(1);
			}
		}
	}

	sStop = true;
	alarm(kStallLimit);
		// (in case one of them hangs)
	int64 rounds = 0;
	for (int i = 0; i < threadCount; i++) {
		pthread_join(threads[i], NULL);
		rounds += sRounds[i];
	}
	alarm(0);

	char command[B_PATH_NAME_LENGTH + 32];
	snprintf(command, sizeof(command), "rm -rf '%s'%s", sBase,
		sMayLose ? " 2>/dev/null" : "");
	if (system(command) != 0 && !sMayLose) {
		fprintf(stderr, "error: could not remove %s\n", sBase);
		sErrors++;
	}

	printf("%s: %" B_PRId64 " rounds by %d threads, %" B_PRId32 " errors\n",
		sErrors == 0 ? "PASSED" : "FAILED", rounds, threadCount, sErrors);
	printf("read between a file's new size and its data: %" B_PRId64 " times zeros, "
		"%" B_PRId64 " times what the block held before\n", sZeros, sStale);
	return sErrors == 0 ? 0 : 1;
}
