/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Replaces files with rename(), the way programs save their files safely, while
	others open them. rename() replaces a file in one step: the name always
	exists, so nobody may fail to open it, and nobody may get another file
	(airos-works/haiku#614).

	One more file is always open, and goes by another name every now and then:
	looking for it either finds it or does not. Looking for it and giving up
	must not take away the reference of the one that has it open, for which the
	kernel panics soon.

	Usage: rename_replace_test [seconds [directory [threads]]]
		threads: how many replace files, how many open them, and how many look
			for the one that moves
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>


static const int kFiles = 4;
static const int kMaxThreads = 32;
static const bigtime_t kStallLimit = 60 * 1000000LL;

static char sBase[B_PATH_NAME_LENGTH];
static volatile bool sStop = false;
static int32 sErrors = 0;
static int64 sReplaced = 0;
static int64 sOpened = 0;
static int64 sMoved = 0;
static int64 sFound = 0;
static int64 sNotFound = 0;


static void
fail(const char* what, const char* path)
{
	const int error = errno;
	if (atomic_add(&sErrors, 1) < 20)
		fprintf(stderr, "error: %s %s: %s\n", what, path, strerror(error));
}


static bool
write_file(const char* path, int32 number)
{
	const int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0)
		return false;
	const bool ok = write(fd, &number, sizeof(number)) == sizeof(number);
	close(fd);
	return ok;
}


static void*
replace_files(void* _index)
{
	const int index = (int)(addr_t)_index;
	unsigned seed = index;
	char temporary[B_PATH_NAME_LENGTH + 32];
	char path[B_PATH_NAME_LENGTH + 32];
	snprintf(temporary, sizeof(temporary), "%s/temporary-%d", sBase, index);
	while (!sStop) {
		const int32 number = rand_r(&seed) % kFiles;
		snprintf(path, sizeof(path), "%s/file-%" B_PRId32, sBase, number);
		if (!write_file(temporary, number))
			fail("writing", temporary);
		else if (rename(temporary, path) != 0)
			fail("replacing", path);
		else
			atomic_add64(&sReplaced, 1);
	}
	return NULL;
}


static void*
open_files(void* _index)
{
	const int index = (int)(addr_t)_index;
	unsigned seed = index + 1000;
	char path[B_PATH_NAME_LENGTH + 32];
	while (!sStop) {
		const int32 number = rand_r(&seed) % kFiles;
		snprintf(path, sizeof(path), "%s/file-%" B_PRId32, sBase, number);

		struct stat st;
		if (rand_r(&seed) % 4 == 0 && stat(path, &st) != 0)
			fail("stat() of", path);

		if (rand_r(&seed) % 4 == 0) {
			const int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0644);
			if (fd >= 0) {
				errno = B_OK;
				fail("could create the existing", path);
				close(fd);
			} else if (errno != EEXIST)
				fail("trying to create the existing", path);
		}

		const int fd = open(path, O_RDONLY);
		if (fd < 0) {
			fail("opening", path);
			continue;
		}
		int32 content = -1;
		if (read(fd, &content, sizeof(content)) != sizeof(content)
			|| content != number) {
			errno = B_BAD_DATA;
			fail("content of", path);
		}
		close(fd);
		atomic_add64(&sOpened, 1);
	}
	return NULL;
}


static void*
move_file(void*)
{
	char here[B_PATH_NAME_LENGTH + 32];
	char away[B_PATH_NAME_LENGTH + 32];
	snprintf(here, sizeof(here), "%s/moving", sBase);
	snprintf(away, sizeof(away), "%s/away", sBase);

	const int fd = open(here, O_CREAT | O_RDWR, 0644);
	if (fd < 0) {
		fail("creating", here);
		return NULL;
	}
	for (int32 i = 0; !sStop; i++) {
		if (rename(here, away) != 0 || rename(away, here) != 0)
			fail("moving", here);
		// (the file system takes another reference for this)
		if (pwrite(fd, &i, sizeof(i), 0) != sizeof(i))
			fail("writing", here);
		atomic_add64(&sMoved, 1);
	}
	close(fd);
	unlink(here);
	return NULL;
}


static void*
look_for_moving_file(void*)
{
	char path[B_PATH_NAME_LENGTH + 32];
	snprintf(path, sizeof(path), "%s/moving", sBase);
	while (!sStop) {
		struct stat st;
		if (stat(path, &st) == 0)
			atomic_add64(&sFound, 1);
		else if (errno == ENOENT)
			atomic_add64(&sNotFound, 1);
		else
			fail("stat() of", path);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 10;
	const char* directory = argc > 2 ? argv[2] : ".";
	int threadCount = argc > 3 ? atoi(argv[3]) : 4;
	if (threadCount < 1 || threadCount > kMaxThreads)
		threadCount = kMaxThreads;

	snprintf(sBase, sizeof(sBase), "%s/rename_replace_test.%d", directory,
		(int)getpid());
	if (mkdir(sBase, 0755) != 0) {
		perror(sBase);
		return 1;
	}

	char path[B_PATH_NAME_LENGTH + 32];
	for (int32 i = 0; i < kFiles; i++) {
		snprintf(path, sizeof(path), "%s/file-%" B_PRId32, sBase, i);
		if (!write_file(path, i)) {
			perror(path);
			return 1;
		}
	}

	pthread_t threads[3 * kMaxThreads];
	pthread_t mover;
	pthread_create(&mover, NULL, move_file, NULL);
	for (int i = 0; i < threadCount; i++) {
		pthread_create(&threads[3 * i], NULL, replace_files, (void*)(addr_t)i);
		pthread_create(&threads[3 * i + 1], NULL, open_files,
			(void*)(addr_t)i);
		pthread_create(&threads[3 * i + 2], NULL, look_for_moving_file, NULL);
	}

	// ends sooner when it fails, or when nothing gets on anymore
	const bigtime_t end = system_time() + seconds * 1000000LL;
	bigtime_t lastProgress = system_time();
	int64 lastReplaced = 0;
	int64 lastOpened = 0;
	while (system_time() < end && atomic_get(&sErrors) < 20) {
		snooze(100000);
		const int64 replaced = atomic_get64(&sReplaced);
		const int64 opened = atomic_get64(&sOpened);
		if (replaced != lastReplaced && opened != lastOpened) {
			lastReplaced = replaced;
			lastOpened = opened;
			lastProgress = system_time();
		} else if (system_time() - lastProgress > kStallLimit) {
			fprintf(stderr, "FAILED: no progress\n");
			_exit(1);
		}
	}

	sStop = true;
	alarm(60);
		// (in case one of them hangs)
	for (int i = 0; i < 3 * threadCount; i++)
		pthread_join(threads[i], NULL);
	pthread_join(mover, NULL);
	alarm(0);

	for (int32 i = 0; i < kFiles; i++) {
		snprintf(path, sizeof(path), "%s/file-%" B_PRId32, sBase, i);
		unlink(path);
	}
	for (int i = 0; i < threadCount; i++) {
		snprintf(path, sizeof(path), "%s/temporary-%d", sBase, i);
		unlink(path);
	}
	rmdir(sBase);

	printf("%s: %" B_PRId64 " files replaced, %" B_PRId64 " opened, one moved %"
		B_PRId64 " times, found %" B_PRId64 " and not found %" B_PRId64
		" times, %" B_PRId32 " errors\n", sErrors == 0 ? "PASSED" : "FAILED",
		sReplaced, sOpened, sMoved, sFound, sNotFound, sErrors);
	return sErrors == 0 ? 0 : 1;
}
