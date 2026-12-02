/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks that mappings of a file show what write() put into it.

	The file is mapped privately (as the runtime loader maps an image) and
	every page is read through the mapping, then the file is rewritten with
	write() in one of these ways, then mapped again and compared with read():
	- "inplace": opened without O_TRUNC, written from the start with a
	  shorter content, then truncated to it (what scp does);
	- "trunc": opened with O_TRUNC and written again;
	- "partial": a few bytes in the middle of a page;
	- "append": appended with O_APPEND (into the last, partial page).

	file_overwrite_map_test [<directory>]
		Runs every way on new files in <directory> (default: the current
		one).
	file_overwrite_map_test <way> <file>
		Rewrites the existing <file> that way (it gets other content).
	file_overwrite_map_test check <file> [<reference>]
		Only compares the mappings of <file> with read(); pages that differ
		are compared with <reference> (the file's earlier content).
*/


#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <OS.h>

#include <syscalls.h>
#include <vm_defs.h>


static const size_t kNewFileSize = 5 * B_PAGE_SIZE + 1234;


static size_t
page_align(size_t size)
{
	return (size + B_PAGE_SIZE - 1) & ~(size_t)(B_PAGE_SIZE - 1);
}


static char*
read_file(int fd, size_t* _size)
{
	struct stat st;
	if (fstat(fd, &st) != 0)
		return NULL;

	char* data = (char*)malloc(st.st_size + 1);
	if (data == NULL || pread(fd, data, st.st_size, 0) != st.st_size) {
		free(data);
		return NULL;
	}

	*_size = st.st_size;
	return data;
}


static void*
map_file(int fd, size_t size, bool runtimeLoader, area_id* _area)
{
	void* address = NULL;
	if (!runtimeLoader) {
		address = mmap(NULL, page_align(size), PROT_READ, MAP_PRIVATE, fd,
			0);
		return address == MAP_FAILED ? NULL : address;
	}

	// as the runtime loader maps a read-only segment
	*_area = _kern_map_file("file overwrite test", &address, B_ANY_ADDRESS,
		page_align(size), B_READ_AREA | B_WRITE_AREA | B_OVERCOMMITTING_AREA,
		REGION_PRIVATE_MAP, false, fd, 0);
	return *_area < 0 ? NULL : address;
}


static void
unmap_file(void* address, size_t size, area_id area)
{
	if (area >= 0)
		delete_area(area);
	else
		munmap(address, page_align(size));
}


/*!	Compares both kinds of mapping of \a path with what read() returns.
	Returns the number of pages that differ, -1 on error.
*/
static int
compare_mappings(const char* path, const char* reference,
	size_t referenceSize)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return -1;
	}

	size_t size;
	char* expected = read_file(fd, &size);
	if (expected == NULL) {
		fprintf(stderr, "%s: could not read\n", path);
		close(fd);
		return -1;
	}

	int failures = 0;
	for (int kind = 0; kind < 2 && size > 0; kind++) {
		area_id area = -1;
		char* address = (char*)map_file(fd, size, kind == 1, &area);
		if (address == NULL) {
			fprintf(stderr, "%s: could not map\n", path);
			failures = -1;
			break;
		}

		for (size_t offset = 0; offset < size; offset += B_PAGE_SIZE) {
			size_t length = size - offset < B_PAGE_SIZE
				? size - offset : B_PAGE_SIZE;
			if (memcmp(address + offset, expected + offset, length) == 0)
				continue;

			size_t first = 0;
			while (address[offset + first] == expected[offset + first])
				first++;
			printf("  %s: page at %#zx differs from read() (first at %#zx)",
				kind == 0 ? "mmap" : "map_file", offset, offset + first);
			if (reference != NULL && offset < referenceSize) {
				size_t referenceLength = referenceSize - offset < length
					? referenceSize - offset : length;
				printf(", %s the old content",
					memcmp(address + offset, reference + offset,
						referenceLength) == 0 ? "has" : "does not have");
			}
			printf("\n");
			failures++;
		}

		unmap_file(address, size, area);
	}

	free(expected);
	close(fd);
	return failures;
}


/*!	Maps \a path and reads every page through the mapping, so that the
	file's pages are in its cache.
*/
static char*
map_and_touch(const char* path, size_t* _size)
{
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		return NULL;
	}

	char* content = read_file(fd, _size);
	if (content == NULL || *_size == 0) {
		fprintf(stderr, "%s: could not read, or empty\n", path);
		free(content);
		close(fd);
		return NULL;
	}

	area_id area = -1;
	char* address = (char*)map_file(fd, *_size, true, &area);
	if (address == NULL) {
		fprintf(stderr, "%s: could not map\n", path);
		free(content);
		close(fd);
		return NULL;
	}
	if (memcmp(address, content, *_size) != 0)
		printf("  (the mapping differed from read() before the rewrite)\n");

	unmap_file(address, *_size, area);
	close(fd);
	return content;
}


static bool
write_all(int fd, const char* data, size_t size)
{
	while (size > 0) {
		ssize_t written = write(fd, data, size);
		if (written <= 0) {
			fprintf(stderr, "write: %s\n", strerror(errno));
			return false;
		}
		data += written;
		size -= written;
	}
	return true;
}


/*!	Rewrites \a path in the given \a way after its pages were read through
	a mapping, and checks the mappings afterwards. Returns 0 when they match,
	1 when not, 2 on error.
*/
static int
rewrite_and_check(const char* way, const char* path)
{
	size_t size;
	char* oldContent = map_and_touch(path, &size);
	if (oldContent == NULL)
		return 2;

	// the new content differs in every byte
	char* newContent = (char*)malloc(size + 3000);
	for (size_t i = 0; i < size + 3000; i++)
		newContent[i] = (i < size ? oldContent[i] : (char)i) ^ 0x5a;

	bool ok;
	if (strcmp(way, "inplace") == 0) {
		size_t newSize = size > 300 ? size - 300 : size;
		int fd = open(path, O_WRONLY);
		ok = fd >= 0 && write_all(fd, newContent, newSize)
			&& ftruncate(fd, newSize) == 0;
		close(fd);
	} else if (strcmp(way, "trunc") == 0) {
		int fd = open(path, O_WRONLY | O_TRUNC);
		ok = fd >= 0 && write_all(fd, newContent, size);
		close(fd);
	} else if (strcmp(way, "partial") == 0) {
		off_t offset = size / 2;
		size_t length = size - offset < 100 ? size - offset : 100;
		int fd = open(path, O_WRONLY);
		ok = fd >= 0 && pwrite(fd, newContent + offset, length, offset)
			== (ssize_t)length;
		close(fd);
	} else if (strcmp(way, "append") == 0) {
		int fd = open(path, O_WRONLY | O_APPEND);
		ok = fd >= 0 && write_all(fd, newContent + size, 3000);
		close(fd);
	} else {
		fprintf(stderr, "unknown way \"%s\"\n", way);
		ok = false;
	}

	int failures = ok ? compare_mappings(path, oldContent, size) : -1;
	free(oldContent);
	free(newContent);

	printf("%s %s: %s\n", way, path, failures == 0 ? "mappings match"
		: failures < 0 ? "error" : "MISMATCH");
	return failures == 0 ? 0 : failures < 0 ? 2 : 1;
}


static int
run_all(const char* directory)
{
	static const char* const kWays[] = {"inplace", "trunc", "partial",
		"append"};

	int result = 0;
	for (size_t i = 0; i < sizeof(kWays) / sizeof(kWays[0]); i++) {
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/file_overwrite_map_test-%s",
			directory, kWays[i]);

		char* content = (char*)malloc(kNewFileSize);
		for (size_t j = 0; j < kNewFileSize; j++)
			content[j] = (char)(j * 7 + j / B_PAGE_SIZE + i);
		int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		bool ok = fd >= 0 && write_all(fd, content, kNewFileSize);
		close(fd);
		free(content);
		if (!ok) {
			fprintf(stderr, "%s: could not create\n", path);
			return 2;
		}

		int status = rewrite_and_check(kWays[i], path);
		if (status > result)
			result = status;
		unlink(path);
	}

	return result;
}


int
main(int argc, char** argv)
{
	if (argc <= 2 && (argc < 2 || argv[1][0] != '-'))
		return run_all(argc == 2 ? argv[1] : ".");

	if ((argc == 3 || argc == 4) && strcmp(argv[1], "check") == 0) {
		size_t referenceSize = 0;
		char* reference = NULL;
		if (argc == 4) {
			int fd = open(argv[3], O_RDONLY);
			if (fd >= 0) {
				reference = read_file(fd, &referenceSize);
				close(fd);
			}
		}
		int failures = compare_mappings(argv[2], reference, referenceSize);
		printf("%s: %s\n", argv[2], failures == 0 ? "mappings match"
			: failures < 0 ? "error" : "MISMATCH");
		return failures == 0 ? 0 : failures < 0 ? 2 : 1;
	}

	if (argc == 3)
		return rewrite_and_check(argv[1], argv[2]);

	fprintf(stderr, "usage: %s [<directory>]\n"
		"       %s inplace|trunc|partial|append <file>\n"
		"       %s check <file> [<reference>]\n", argv[0], argv[0], argv[0]);
	return 2;
}
