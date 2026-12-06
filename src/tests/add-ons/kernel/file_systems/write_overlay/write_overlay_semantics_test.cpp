/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks that the write overlay (the boot volume of a live session) behaves
	like BFS where programs notice the difference:
	- unlink() of a directory fails with EISDIR, rmdir() of a file with
	  ENOTDIR, and neither removes the entry (#258);
	- rename() over an entry of the other kind fails like on BFS;
	- a Unix socket can be bound, and a FIFO made, in any directory;
	- removing entries (and attributes) while reading a directory does not
	  skip any of the others;
	- a file that is truncated and then written past a hole reads zeros in
	  the hole, through read() and through a mapping, also when the file
	  came from the volume below (#259).

	write_overlay_semantics_test setup <directory>
		Makes <directory>/lower, the files and directories the checks use as
		ones that existed before. On the overlay they have to come from the
		volume below instead: the test rig puts the same layout into the
		image (see make_fixtures()).
	write_overlay_semantics_test run <directory>
		Runs the checks, with new entries in <directory>/new. Each one
		prints PASS or FAIL; the exit status is the number that failed.
		The fixtures are used up: make them again for another run.
	write_overlay_semantics_test unlink|rmdir <path>
	write_overlay_semantics_test rename <from> <to>
		Only does that and prints the result.
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <fs_attr.h>
#include <TypeConstants.h>


static const off_t kHoleFileSize = 3 * 4096 + 500;
static const int kIterEntries = 40;
static const int kIterAttributes = 20;

static int sFailed = 0;
static int sPassed = 0;


static void
check(bool ok, const char* name, const char* format = NULL, ...)
{
	if (ok) {
		printf("PASS %s\n", name);
		sPassed++;
		return;
	}

	printf("FAIL %s", name);
	if (format != NULL) {
		printf(": ");
		va_list args;
		va_start(args, format);
		vprintf(format, args);
		va_end(args);
	}
	printf("\n");
	sFailed++;
}


static const char*
error_name(int error)
{
	switch (error) {
		case 0:
			return "0";
		case EISDIR:
			return "EISDIR";
		case ENOTDIR:
			return "ENOTDIR";
		case ENOTEMPTY:
			return "ENOTEMPTY";
		case EEXIST:
			return "EEXIST";
		case EPERM:
			return "EPERM";
		case EINVAL:
			return "EINVAL";
		case ENOENT:
			return "ENOENT";
	}
	return strerror(error);
}


/*!	Checks that \a result (of a call that returns -1 and sets errno) is the
	error \a expected (0: success), or \a alsoOk if that is not 0.
*/
static void
check_error(int result, int expected, const char* name, int alsoOk = 0)
{
	int error = result < 0 ? errno : 0;
	check(error == expected || (alsoOk != 0 && error == alsoOk), name,
		"got %s, expected %s", error_name(error), error_name(expected));
}


static bool
is_type(const char* path, mode_t type)
{
	struct stat st;
	return lstat(path, &st) == 0 && (st.st_mode & S_IFMT) == type;
}


static uint8
pattern(off_t offset)
{
	return (uint8)(offset % 251 + 1);
}


static int
write_pattern_file(const char* path, off_t size)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;

	uint8* data = (uint8*)malloc(size);
	for (off_t i = 0; i < size; i++)
		data[i] = pattern(i);
	ssize_t written = write(fd, data, size);
	free(data);
	close(fd);
	return written == size ? 0 : -1;
}


static int
make_file(const char* path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return -1;
	write(fd, "x", 1);
	close(fd);
	return 0;
}


static int
count_entries(const char* path)
{
	DIR* dir = opendir(path);
	if (dir == NULL)
		return -1;

	int count = 0;
	while (struct dirent* entry = readdir(dir)) {
		if (strcmp(entry->d_name, ".") != 0
			&& strcmp(entry->d_name, "..") != 0) {
			count++;
		}
	}
	closedir(dir);
	return count;
}


//	#pragma mark - fixtures


/*!	The layout of <directory>/lower. The rig makes the same one in the image
	(file names and sizes are what matter, and the content of the hole
	files: pattern()).
*/
static int
make_fixtures(const char* base)
{
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/lower", base);
	if (mkdir(path, 0755) != 0) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return 1;
	}

	const char* dirs[] = { "emptydir", "fulldir", "iter", "sockdir" };
	for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		snprintf(path, sizeof(path), "%s/lower/%s", base, dirs[i]);
		if (mkdir(path, 0755) != 0)
			return 1;
	}

	snprintf(path, sizeof(path), "%s/lower/fulldir/x", base);
	if (make_file(path) != 0)
		return 1;

	for (int i = 0; i < kIterEntries; i++) {
		snprintf(path, sizeof(path), "%s/lower/iter/e%02d", base, i);
		if (make_file(path) != 0)
			return 1;
	}

	for (int i = 1; i <= 5; i++) {
		snprintf(path, sizeof(path), "%s/lower/hole%d", base, i);
		if (write_pattern_file(path, kHoleFileSize) != 0)
			return 1;
	}

	sync();
	return 0;
}


//	#pragma mark - #258: unlink(), rmdir() and rename() of the wrong kind


static void
test_unlink_directory(const char* base)
{
	char path[PATH_MAX];
	char name[128];

	// new directories, empty and not
	snprintf(path, sizeof(path), "%s/new/emptydir", base);
	mkdir(path, 0755);
	check_error(unlink(path), EISDIR, "unlink new empty directory");
	check(is_type(path, S_IFDIR), "  ... and it is still there");

	snprintf(path, sizeof(path), "%s/new/fulldir", base);
	mkdir(path, 0755);
	snprintf(name, sizeof(name), "%s/new/fulldir/x", base);
	make_file(name);
	check_error(unlink(path), EISDIR, "unlink new directory with a file");
	check(is_type(path, S_IFDIR), "  ... and it is still there");

	// from the volume below
	snprintf(path, sizeof(path), "%s/lower/emptydir", base);
	check_error(unlink(path), EISDIR, "unlink lower empty directory");
	check(is_type(path, S_IFDIR), "  ... and it is still there");

	snprintf(path, sizeof(path), "%s/lower/fulldir", base);
	check_error(unlink(path), EISDIR, "unlink lower directory with a file");
	check(is_type(path, S_IFDIR), "  ... and it is still there");

	// "." and ".." (the VFS passes them on as they are)
	snprintf(path, sizeof(path), "%s/new/emptydir/.", base);
	check_error(unlink(path), EPERM, "unlink dir/.");
	snprintf(path, sizeof(path), "%s/new/emptydir/..", base);
	check_error(unlink(path), EPERM, "unlink dir/..");
	snprintf(path, sizeof(path), "%s/new/emptydir", base);
	check(is_type(path, S_IFDIR), "  ... and dir is still there");

	// rmdir() of a file
	snprintf(path, sizeof(path), "%s/new/fulldir/x", base);
	check_error(rmdir(path), ENOTDIR, "rmdir new file");
	check(is_type(path, S_IFREG), "  ... and it is still there");

	snprintf(path, sizeof(path), "%s/lower/fulldir/x", base);
	check_error(rmdir(path), ENOTDIR, "rmdir lower file");
	check(is_type(path, S_IFREG), "  ... and it is still there");

	// what has to keep working
	snprintf(path, sizeof(path), "%s/new/fulldir", base);
	check_error(rmdir(path), ENOTEMPTY, "rmdir new directory with a file");
	snprintf(path, sizeof(path), "%s/lower/fulldir", base);
	check_error(rmdir(path), ENOTEMPTY, "rmdir lower directory with a file");

	snprintf(path, sizeof(path), "%s/new/fulldir/x", base);
	check_error(unlink(path), 0, "unlink new file");
	snprintf(path, sizeof(path), "%s/lower/fulldir/x", base);
	check_error(unlink(path), 0, "unlink lower file");

	snprintf(path, sizeof(path), "%s/new/emptydir", base);
	check_error(rmdir(path), 0, "rmdir new empty directory");
	check(!is_type(path, S_IFDIR), "  ... and it is gone");
	snprintf(path, sizeof(path), "%s/lower/emptydir", base);
	check_error(rmdir(path), 0, "rmdir lower empty directory");
	check(!is_type(path, S_IFDIR), "  ... and it is gone");
	snprintf(path, sizeof(path), "%s/new/fulldir", base);
	check_error(rmdir(path), 0, "rmdir new directory, now empty");
	snprintf(path, sizeof(path), "%s/lower/fulldir", base);
	check_error(rmdir(path), 0, "rmdir lower directory, now empty");
}


static void
test_rename_kinds(const char* base)
{
	char from[PATH_MAX];
	char to[PATH_MAX];
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/new/rn", base);
	mkdir(path, 0755);

	snprintf(from, sizeof(from), "%s/new/rn/file", base);
	make_file(from);
	snprintf(to, sizeof(to), "%s/new/rn/emptydir", base);
	mkdir(to, 0755);
	check_error(rename(from, to), EISDIR, "rename file over a directory");
	check(is_type(from, S_IFREG) && is_type(to, S_IFDIR),
		"  ... and both are still there");

	snprintf(from, sizeof(from), "%s/new/rn/dir", base);
	mkdir(from, 0755);
	snprintf(to, sizeof(to), "%s/new/rn/file", base);
	check_error(rename(from, to), ENOTDIR, "rename directory over a file");
	check(is_type(from, S_IFDIR) && is_type(to, S_IFREG),
		"  ... and both are still there");

	snprintf(to, sizeof(to), "%s/new/rn/fulldir", base);
	mkdir(to, 0755);
	snprintf(path, sizeof(path), "%s/new/rn/fulldir/x", base);
	make_file(path);
	// POSIX allows either
	check_error(rename(from, to), ENOTEMPTY,
		"rename directory over a directory with a file", EEXIST);
	check(is_type(from, S_IFDIR) && is_type(path, S_IFREG),
		"  ... and both are still there");

	// what has to keep working
	snprintf(to, sizeof(to), "%s/new/rn/emptydir", base);
	check_error(rename(from, to), 0,
		"rename directory over an empty directory");
	check(!is_type(from, S_IFDIR) && is_type(to, S_IFDIR),
		"  ... and it took its place");

	snprintf(from, sizeof(from), "%s/new/rn/file2", base);
	make_file(from);
	snprintf(to, sizeof(to), "%s/new/rn/file", base);
	check_error(rename(from, to), 0, "rename file over a file");
	check(!is_type(from, S_IFREG) && is_type(to, S_IFREG),
		"  ... and it took its place");
}


static void
test_rename_ancestry(const char* base)
{
	char from[PATH_MAX], child[PATH_MAX], to[PATH_MAX];
	snprintf(from, sizeof(from), "%s/new/moving", base);
	snprintf(child, sizeof(child), "%s/new/moving/child", base);
	mkdir(from, 0755);
	mkdir(child, 0755);

	snprintf(to, sizeof(to), "%s/new/moving/child/moving", base);
	check_error(rename(from, to), EINVAL, "move into a descendant");
	check(is_type(child, S_IFDIR), "the original subtree is accessible");

	snprintf(to, sizeof(to), "%s/lower/moved", base);
	check_error(rename(from, to), 0, "move directory to a different parent");
	snprintf(child, sizeof(child), "%s/lower/moved/child/nested", base);
	check_error(rename(to, child), EINVAL, "move beneath a renamed directory");
}


static void
test_unlinked_file(const char* base)
{
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/new/unlinked", base);
	int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
	check(fd >= 0, "create file for open-unlink test");
	if (fd < 0)
		return;

	check(write(fd, "a", 1) == 1 && unlink(path) == 0,
		"unlink modified open file");
	char data[2];
	struct stat st;
	check(write(fd, "b", 1) == 1 && pread(fd, data, 2, 0) == 2
		&& memcmp(data, "ab", 2) == 0 && fstat(fd, &st) == 0
		&& st.st_nlink == 0, "unlinked descriptor retains writable contents");
	close(fd);
}


static void
test_mtime(const char* base)
{
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/new/mtime", base);
	int fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
	check(fd >= 0, "create file for timestamp test");
	if (fd < 0)
		return;

	struct timespec old[2] = { { 100, 999999999 }, { 100, 999999999 } };
	struct timespec now;
	struct stat st;
	check(futimens(fd, old) == 0 && write(fd, "abc", 3) == 3
		&& fstat(fd, &st) == 0 && clock_gettime(CLOCK_REALTIME, &now) == 0
		&& st.st_mtim.tv_sec > old[1].tv_sec
		&& (st.st_mtim.tv_sec < now.tv_sec || (st.st_mtim.tv_sec == now.tv_sec
			&& st.st_mtim.tv_nsec <= now.tv_nsec)), "write sets a current mtime");
	check(futimens(fd, old) == 0 && ftruncate(fd, 1) == 0 && fstat(fd, &st) == 0
		&& st.st_mtim.tv_sec > old[1].tv_sec, "ftruncate updates mtime");
	check(futimens(fd, old) == 0, "restore old timestamp");
	close(fd);
	fd = open(path, O_WRONLY | O_TRUNC);
	check(fd >= 0 && fstat(fd, &st) == 0 && st.st_mtim.tv_sec > old[1].tv_sec,
		"O_TRUNC updates mtime");
	if (fd >= 0)
		close(fd);
}


//	#pragma mark - side note 1: Unix sockets and FIFOs


static void
test_socket_in(const char* directory, const char* label)
{
	char name[128];

	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s/sock",
		directory);
	address.sun_len = sizeof(address);

	int server = socket(AF_UNIX, SOCK_STREAM, 0);
	snprintf(name, sizeof(name), "bind Unix socket in %s directory", label);
	check_error(bind(server, (sockaddr*)&address, sizeof(address)), 0, name);
	check(is_type(address.sun_path, S_IFSOCK), "  ... and it is a socket");
	listen(server, 1);

	int client = socket(AF_UNIX, SOCK_STREAM, 0);
	snprintf(name, sizeof(name), "connect to it");
	check_error(connect(client, (sockaddr*)&address, sizeof(address)), 0,
		name);
	int connection = accept(server, NULL, NULL);
	char byte = 0;
	write(client, "s", 1);
	check(connection >= 0 && read(connection, &byte, 1) == 1 && byte == 's',
		"  ... and send through it");

	if (connection >= 0)
		close(connection);
	close(client);
	close(server);

	check_error(bind(socket(AF_UNIX, SOCK_STREAM, 0), (sockaddr*)&address,
		sizeof(address)), EADDRINUSE, "  ... bind again: EADDRINUSE");
	check_error(unlink(address.sun_path), 0, "  ... unlink it");

	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/fifo", directory);
	snprintf(name, sizeof(name), "mkfifo in %s directory", label);
	check_error(mkfifo(path, 0644), 0, name);
	check(is_type(path, S_IFIFO), "  ... and it is a FIFO");
	int reader = open(path, O_RDONLY | O_NONBLOCK);
	int writer = open(path, O_WRONLY | O_NONBLOCK);
	byte = 0;
	check(reader >= 0 && writer >= 0 && write(writer, "f", 1) == 1
		&& read(reader, &byte, 1) == 1 && byte == 'f',
		"  ... and pass data through it");
	if (reader >= 0)
		close(reader);
	if (writer >= 0)
		close(writer);
	check_error(mkfifo(path, 0644), EEXIST, "  ... mkfifo again: EEXIST");
	check_error(unlink(path), 0, "  ... unlink it");
}


static void
test_special_nodes(const char* base)
{
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/new/sockdir", base);
	mkdir(path, 0755);
	test_socket_in(path, "new");

	snprintf(path, sizeof(path), "%s/lower/sockdir", base);
	test_socket_in(path, "lower");
}


//	#pragma mark - side note 2: removing entries while reading a directory


static void
test_remove_while_reading(const char* path, const char* label)
{
	char name[128];
	char entryPath[PATH_MAX + 64];

	DIR* dir = opendir(path);
	int seen = 0;
	int removed = 0;
	while (struct dirent* entry = dir != NULL ? readdir(dir) : NULL) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		seen++;
		snprintf(entryPath, sizeof(entryPath), "%s/%s", path, entry->d_name);
		if (unlink(entryPath) == 0)
			removed++;
	}
	if (dir != NULL)
		closedir(dir);

	snprintf(name, sizeof(name),
		"remove entries while reading %s directory", label);
	check(seen == kIterEntries && removed == kIterEntries, name,
		"%d of %d seen, %d removed", seen, kIterEntries, removed);
	int left = count_entries(path);
	check(left == 0, "  ... and none is left", "%d left", left);
}


static void
test_remove_attributes_while_reading(const char* base)
{
	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/new/attrs", base);
	int fd = open(path, O_RDWR | O_CREAT, 0644);
	for (int i = 0; i < kIterAttributes; i++) {
		char attribute[32];
		snprintf(attribute, sizeof(attribute), "test:a%02d", i);
		fs_write_attr(fd, attribute, B_INT32_TYPE, 0, &i, sizeof(i));
	}

	DIR* dir = fs_fopen_attr_dir(fd);
	int seen = 0;
	int removed = 0;
	while (struct dirent* entry = dir != NULL ? fs_read_attr_dir(dir) : NULL) {
		if (strncmp(entry->d_name, "test:", 5) != 0)
			continue;
		seen++;
		if (fs_remove_attr(fd, entry->d_name) == 0)
			removed++;
	}
	if (dir != NULL)
		fs_close_attr_dir(dir);

	check(seen == kIterAttributes && removed == kIterAttributes,
		"remove attributes while reading them", "%d of %d seen, %d removed",
		seen, kIterAttributes, removed);

	int left = 0;
	dir = fs_fopen_attr_dir(fd);
	while (struct dirent* entry = dir != NULL ? fs_read_attr_dir(dir) : NULL) {
		if (strncmp(entry->d_name, "test:", 5) == 0)
			left++;
	}
	if (dir != NULL)
		fs_close_attr_dir(dir);
	check(left == 0, "  ... and none is left", "%d left", left);
	close(fd);
}


static void
test_directory_reading(const char* base)
{
	char path[PATH_MAX];
	char entryPath[PATH_MAX + 64];

	snprintf(path, sizeof(path), "%s/new/iter", base);
	mkdir(path, 0755);
	for (int i = 0; i < kIterEntries; i++) {
		snprintf(entryPath, sizeof(entryPath), "%s/e%02d", path, i);
		make_file(entryPath);
	}
	int count = count_entries(path);
	check(count == kIterEntries, "read new directory", "%d entries", count);
	test_remove_while_reading(path, "new");

	snprintf(path, sizeof(path), "%s/lower/iter", base);
	count = count_entries(path);
	check(count == kIterEntries, "read lower directory", "%d entries", count);
	test_remove_while_reading(path, "lower");

	test_remove_attributes_while_reading(base);
}


//	#pragma mark - #259: holes after truncation


/*!	Checks \a path's content: [0, keep) is pattern(), [keep, size) is zero
	except for \a markers (offset, byte) pairs; through read() and through a
	shared mapping.
*/
static void
check_hole_file(const char* path, const char* label, off_t size, off_t keep,
	const off_t* markerOffsets, const char* markers)
{
	char name[160];
	int fd = open(path, O_RDONLY);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) != 0 || st.st_size != size) {
		snprintf(name, sizeof(name), "%s: size", label);
		check(false, name, "size %lld, expected %lld",
			fd < 0 ? -1LL : (long long)st.st_size, (long long)size);
		if (fd >= 0)
			close(fd);
		return;
	}

	uint8* expected = (uint8*)calloc(1, size);
	for (off_t i = 0; i < keep; i++)
		expected[i] = pattern(i);
	for (int i = 0; markers != NULL && markers[i] != '\0'; i++)
		expected[markerOffsets[i]] = markers[i];

	uint8* data = (uint8*)malloc(size);
	ssize_t bytesRead = pread(fd, data, size, 0);
	off_t firstBad = -1;
	for (off_t i = 0; bytesRead == size && i < size; i++) {
		if (data[i] != expected[i]) {
			firstBad = i;
			break;
		}
	}
	snprintf(name, sizeof(name), "%s: read()", label);
	check(bytesRead == size && firstBad < 0, name,
		"byte %lld is %#x, expected %#x", (long long)firstBad,
		firstBad >= 0 ? data[firstBad] : 0,
		firstBad >= 0 ? expected[firstBad] : 0);

	void* mapped = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	firstBad = -1;
	for (off_t i = 0; mapped != MAP_FAILED && i < size; i++) {
		if (((uint8*)mapped)[i] != expected[i]) {
			firstBad = i;
			break;
		}
	}
	snprintf(name, sizeof(name), "%s: mmap()", label);
	check(mapped != MAP_FAILED && firstBad < 0, name,
		"byte %lld is %#x, expected %#x", (long long)firstBad,
		firstBad >= 0 ? ((uint8*)mapped)[firstBad] : 0,
		firstBad >= 0 ? expected[firstBad] : 0);
	if (mapped != MAP_FAILED)
		munmap(mapped, size);

	free(data);
	free(expected);
	close(fd);
}


static void
touch_mapped(int fd, off_t size)
{
	// gets the file's pages into its cache
	void* mapped = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	if (mapped == MAP_FAILED)
		return;
	volatile uint8 sum = 0;
	for (off_t i = 0; i < size; i += 4096)
		sum += ((uint8*)mapped)[i];
	munmap(mapped, size);
}


static void
test_holes(const char* base, const char* which)
{
	char path[PATH_MAX];
	char label[64];
	bool lower = strcmp(which, "lower") == 0;

	// 1: truncated to 0, then 1 byte at 8000 (the issue's case)
	snprintf(path, sizeof(path), "%s/%s/hole1", base, which);
	if (!lower)
		write_pattern_file(path, kHoleFileSize);
	snprintf(label, sizeof(label), "%s hole1 ftruncate(0), write at 8000",
		which);
	int fd = open(path, O_RDWR);
	touch_mapped(fd, kHoleFileSize);
	ftruncate(fd, 0);
	pwrite(fd, "Z", 1, 8000);
	close(fd);
	off_t at8000[] = { 8000 };
	check_hole_file(path, label, 8001, 0, at8000, "Z");

	// 2: opened with O_TRUNC, then 1 byte at 8000
	snprintf(path, sizeof(path), "%s/%s/hole2", base, which);
	if (!lower)
		write_pattern_file(path, kHoleFileSize);
	snprintf(label, sizeof(label), "%s hole2 O_TRUNC, write at 8000", which);
	fd = open(path, O_RDWR | O_TRUNC);
	pwrite(fd, "Z", 1, 8000);
	close(fd);
	check_hole_file(path, label, 8001, 0, at8000, "Z");

	// 3: truncate() by path before any open, then extended
	snprintf(path, sizeof(path), "%s/%s/hole3", base, which);
	if (!lower)
		write_pattern_file(path, kHoleFileSize);
	snprintf(label, sizeof(label), "%s hole3 truncate(100), truncate(12000)",
		which);
	truncate(path, 100);
	truncate(path, 12000);
	check_hole_file(path, label, 12000, 100, NULL, NULL);

	// 4: cached pages, ftruncate(100), then 1 byte at 6000
	snprintf(path, sizeof(path), "%s/%s/hole4", base, which);
	if (!lower)
		write_pattern_file(path, kHoleFileSize);
	snprintf(label, sizeof(label), "%s hole4 ftruncate(100), write at 6000",
		which);
	fd = open(path, O_RDWR);
	touch_mapped(fd, kHoleFileSize);
	ftruncate(fd, 100);
	pwrite(fd, "Z", 1, 6000);
	close(fd);
	off_t at6000[] = { 6000 };
	check_hole_file(path, label, 6001, 100, at6000, "Z");

	// 5: written inside, cut through that, then extended
	snprintf(path, sizeof(path), "%s/%s/hole5", base, which);
	if (!lower)
		write_pattern_file(path, kHoleFileSize);
	snprintf(label, sizeof(label), "%s hole5 write at 50, ftruncate(51), "
		"ftruncate(12788)", which);
	fd = open(path, O_RDWR);
	pwrite(fd, "AB", 2, 50);
	ftruncate(fd, 51);
	ftruncate(fd, kHoleFileSize);
	close(fd);
	off_t at50[] = { 50 };
	check_hole_file(path, label, kHoleFileSize, 50, at50, "A");
}


//	#pragma mark -


int
main(int argc, char** argv)
{
	if (argc >= 3 && (strcmp(argv[1], "unlink") == 0
			|| strcmp(argv[1], "rmdir") == 0 || strcmp(argv[1], "rename") == 0)) {
		int result;
		if (strcmp(argv[1], "unlink") == 0)
			result = unlink(argv[2]);
		else if (strcmp(argv[1], "rmdir") == 0)
			result = rmdir(argv[2]);
		else
			result = argc == 4 ? rename(argv[2], argv[3]) : -1;
		printf("%s %s: %s\n", argv[1], argv[2],
			result == 0 ? "0" : error_name(errno));
		return result == 0 ? 0 : 1;
	}

	if (argc != 3 || (strcmp(argv[1], "setup") != 0
			&& strcmp(argv[1], "run") != 0)) {
		fprintf(stderr, "usage: %s setup|run <directory>\n"
			"       %s unlink|rmdir <path>\n"
			"       %s rename <from> <to>\n", argv[0], argv[0], argv[0]);
		return 1;
	}

	const char* base = argv[2];
	if (strcmp(argv[1], "setup") == 0)
		return make_fixtures(base);

	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/lower/iter", base);
	if (!is_type(path, S_IFDIR)) {
		fprintf(stderr, "%s: no fixtures (run \"setup\" first)\n", path);
		return 1;
	}
	snprintf(path, sizeof(path), "%s/new", base);
	if (mkdir(path, 0755) != 0) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return 1;
	}

	test_unlink_directory(base);
	test_rename_kinds(base);
	test_rename_ancestry(base);
	test_unlinked_file(base);
	test_mtime(base);
	test_special_nodes(base);
	test_directory_reading(base);
	test_holes(base, "new");
	test_holes(base, "lower");

	printf("%d passed, %d failed\n", sPassed, sFailed);
	return sFailed;
}
