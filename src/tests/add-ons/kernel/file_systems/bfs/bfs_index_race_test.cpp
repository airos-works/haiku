/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The indices have to agree with the files, also when a file is removed while
	another thread closes it (airos-works/haiku#449).

	A file's new size and modification time go into the indices when it is
	closed. When it was removed at the same moment, they were added for a file
	that no longer existed, and stayed there: a query then found whatever file
	got the same inode later.

	The test mounts a BFS image of its own. In it, some threads close the files
	they have written while others remove them, and more threads write, close
	and extend a few files that are kept. Then empty files with an old
	modification time take the places of the removed ones, and queries for the
	size and the time must find the kept files, and nothing else.

	bfs_index_race_test [-r ROUNDS] [DIRECTORY]
		DIRECTORY with 70 MB of free space
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <OS.h>
#include <fs_query.h>
#include <fs_volume.h>


static const off_t kImageSize = 64LL * 1024 * 1024;
static const int32 kPairs = 4;
static const int32 kKeptFiles = 16;
static const int32 kKeptThreads = 4;
static const int32 kMaxSize = 3000;
static const int32 kDeadline = 300;
	// seconds


struct pair {
	char				path[B_PATH_NAME_LENGTH];
	int					fd;
	pthread_barrier_t	start;
	pthread_barrier_t	end;
	pthread_t			closer;
	pthread_t			remover;
};


static int32 sRounds = 2000;
static int32 sErrors = 0;
static char sMountPoint[B_PATH_NAME_LENGTH];
static char sBuffer[kMaxSize];


static void
fail(const char* what, const char* path)
{
	if (atomic_add(&sErrors, 1) < 10)
		fprintf(stderr, "%s %s: %s\n", what, path, strerror(errno));
}


static void
wait_a_bit(uint32 random)
{
	// up to some 10 us: who comes first has to change
	for (volatile uint32 i = random % 8192; i > 0; i--)
		;
}


static void*
close_files(void* _pair)
{
	pair* self = (pair*)_pair;
	uint32 random = (uint32)(addr_t)self;

	for (int32 i = 0; i < sRounds; i++) {
		self->fd = open(self->path, O_CREAT | O_EXCL | O_RDWR, 0644);
		if (self->fd < 0)
			fail("creating", self->path);
		else if (write(self->fd, sBuffer, 1 + i % kMaxSize) < 0)
			fail("writing", self->path);

		pthread_barrier_wait(&self->start);
		random = random * 1664525 + 1013904223;
		wait_a_bit(random >> 8);
		if (self->fd >= 0)
			close(self->fd);
		pthread_barrier_wait(&self->end);
	}
	return NULL;
}


static void*
remove_files(void* _pair)
{
	pair* self = (pair*)_pair;
	uint32 random = (uint32)(addr_t)self + 1;

	for (int32 i = 0; i < sRounds; i++) {
		pthread_barrier_wait(&self->start);
		random = random * 1664525 + 1013904223;
		wait_a_bit(random >> 8);
		if (unlink(self->path) != 0)
			fail("removing", self->path);
		pthread_barrier_wait(&self->end);
	}
	return NULL;
}


static void
kept_path(int32 index, char* path, size_t size)
{
	snprintf(path, size, "%.950s/kept%" B_PRId32, sMountPoint, index);
}


static void*
write_kept_files(void* _index)
{
	uint32 random = (uint32)(addr_t)_index + 1;
	char path[B_PATH_NAME_LENGTH];

	for (int32 i = 0; i < sRounds; i++) {
		random = random * 1664525 + 1013904223;
		kept_path((random >> 8) % kKeptFiles, path, sizeof(path));
		const bool truncate = (random >> 16) % 8 == 0;

		int fd = open(path, O_CREAT | O_WRONLY | (truncate ? O_TRUNC : 0),
			0644);
		if (fd < 0) {
			fail("opening", path);
			continue;
		}
		// (nothing is written if someone else truncates it at this moment)
		if (pwrite(fd, sBuffer, 1, (random >> 12) % kMaxSize) < 0)
			fail("writing", path);
		close(fd);
	}
	return NULL;
}


/*!	Checks that \a predicate finds every kept file once, and nothing else. */
static void
check_query(dev_t device, const char* predicate, const ino_t* kept)
{
	DIR* query = fs_open_query(device, predicate, 0);
	if (query == NULL) {
		fail("query", predicate);
		return;
	}

	int32 found[kKeptFiles] = {};
	int32 others = 0;
	while (dirent* entry = fs_read_query(query)) {
		int32 i = 0;
		while (i < kKeptFiles && kept[i] != entry->d_ino)
			i++;
		if (i < kKeptFiles)
			found[i]++;
		else if (others++ == 0) {
			fprintf(stderr, "%s finds %s, which does not match\n", predicate,
				entry->d_name);
		}
	}
	fs_close_query(query);

	int32 missing = 0;
	int32 several = 0;
	for (int32 i = 0; i < kKeptFiles; i++) {
		if (found[i] == 0)
			missing++;
		else if (found[i] > 1)
			several++;
	}

	printf("%s: %" B_PRId32 " files that do not match, %" B_PRId32 " of %"
		B_PRId32 " missing, %" B_PRId32 " found more than once\n", predicate,
		others, missing, kKeptFiles, several);
	if (others != 0 || missing != 0 || several != 0)
		sErrors++;
}


static void
run_test(dev_t device)
{
	char path[B_PATH_NAME_LENGTH];

	// the files that stay
	ino_t kept[kKeptFiles];
	for (int32 i = 0; i < kKeptFiles; i++) {
		kept_path(i, path, sizeof(path));
		int fd = open(path, O_CREAT | O_RDWR, 0644);
		struct stat stat;
		if (fd < 0 || fstat(fd, &stat) != 0)
			fail("creating", path);
		else
			kept[i] = stat.st_ino;
		close(fd);
	}

	static pair pairs[kPairs];
	pthread_t keptThreads[kKeptThreads];
	for (int32 i = 0; i < kPairs; i++) {
		snprintf(pairs[i].path, sizeof(pairs[i].path), "%.950s/pair%" B_PRId32,
			sMountPoint, i);
		pthread_barrier_init(&pairs[i].start, NULL, 2);
		pthread_barrier_init(&pairs[i].end, NULL, 2);
		pthread_create(&pairs[i].closer, NULL, &close_files, &pairs[i]);
		pthread_create(&pairs[i].remover, NULL, &remove_files, &pairs[i]);
	}
	for (int32 i = 0; i < kKeptThreads; i++) {
		pthread_create(&keptThreads[i], NULL, &write_kept_files,
			(void*)(addr_t)i);
	}
	for (int32 i = 0; i < kPairs; i++) {
		pthread_join(pairs[i].closer, NULL);
		pthread_join(pairs[i].remover, NULL);
	}
	for (int32 i = 0; i < kKeptThreads; i++)
		pthread_join(keptThreads[i], NULL);

	// Now fill the places of the removed files. Their blocks can be used again
	// when the log does not have them anymore.
	sync();
	const int32 emptyFiles = min_c(sRounds, 3000);
	for (int32 i = 0; i < emptyFiles; i++) {
		snprintf(path, sizeof(path), "%.950s/empty%" B_PRId32, sMountPoint, i);
		int fd = open(path, O_CREAT | O_RDONLY, 0644);
		const struct timeval times[2] = {};
		if (fd < 0 || utimes(path, times) != 0)
			fail("creating", path);
		close(fd);
	}

	check_query(device, "size>0", kept);
	check_query(device, "last_modified>1", kept);
		// (the clock may have started at 0 when the system did)

	// the kept files must be there with the size they have
	for (int32 i = 0; i < kKeptFiles; i++) {
		kept_path(i, path, sizeof(path));
		struct stat stat;
		if (::stat(path, &stat) != 0) {
			fail("stat", path);
			continue;
		}

		char predicate[64];
		snprintf(predicate, sizeof(predicate), "size==%" B_PRIdOFF,
			stat.st_size);
		DIR* query = fs_open_query(device, predicate, 0);
		bool found = false;
		while (dirent* entry = query != NULL ? fs_read_query(query) : NULL) {
			if (entry->d_ino == stat.st_ino)
				found = true;
		}
		if (query != NULL)
			fs_close_query(query);
		if (!found) {
			errno = B_ENTRY_NOT_FOUND;
			fail(predicate, path);
		}
	}
}


int
main(int argc, char** argv)
{
	int option;
	while ((option = getopt(argc, argv, "r:")) != -1) {
		if (option != 'r' || (sRounds = atoi(optarg)) < 1) {
			fprintf(stderr, "usage: %s [-r ROUNDS] [DIRECTORY]\n", argv[0]);
			return 2;
		}
	}
	alarm(kDeadline);
		// (in case something hangs)

	char base[B_PATH_NAME_LENGTH];
	char directory[B_PATH_NAME_LENGTH];
	char image[B_PATH_NAME_LENGTH];
	char command[2 * B_PATH_NAME_LENGTH];
	if (realpath(optind < argc ? argv[optind] : ".", base) == NULL) {
		perror("directory");
		return 2;
	}
	snprintf(directory, sizeof(directory), "%.900s/index_race_test.%d", base,
		(int)getpid());
	snprintf(image, sizeof(image), "%.950s/image", directory);
	snprintf(sMountPoint, sizeof(sMountPoint), "%.950s/mounted", directory);
	mkdir(directory, 0755);
	mkdir(sMountPoint, 0755);

	int fd = open(image, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	if (fd < 0 || ftruncate(fd, kImageSize) != 0) {
		fprintf(stderr, "creating %s: %s\n", image, strerror(errno));
		return 1;
	}
	close(fd);

	snprintf(command, sizeof(command),
		"mkfs -t bfs -q \"%s\" index_race_test > /dev/null", image);
	if (system(command) != 0) {
		fprintf(stderr, "could not initialize the image\n");
		return 1;
	}

	dev_t device = fs_mount_volume(sMountPoint, image, "bfs", 0, NULL);
	if (device < 0) {
		fprintf(stderr, "mounting the image: %s\n", strerror(device));
		return 1;
	}

	run_test(device);

	status_t status = fs_unmount_volume(sMountPoint, 0);
	for (int tries = 0; status == B_BUSY && tries < 100; tries++) {
		// (others look at a new volume, too, like the launch_daemon)
		snooze(100000);
		status = fs_unmount_volume(sMountPoint, 0);
	}
	if (status != B_OK) {
		errno = status;
		fail("unmounting", sMountPoint);
	}

	snprintf(command, sizeof(command), "rm -rf \"%s\"", directory);
	system(command);

	printf("%s\n", sErrors == 0 ? "passed" : "FAILED");
	return sErrors == 0 ? 0 : 1;
}
