/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Writes attributes in pieces, at different positions, so that they outgrow
	the inode and get a file of their own on the way, and compares them with
	what was written.

	Usage: bfs_attribute_write_test [directory on a BFS volume [rounds]]
*/


#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <TypeConstants.h>
#include <fs_attr.h>


static const size_t kMaxSize = 128 * 1024;

static uint8 sModel[kMaxSize];
static uint8 sBuffer[kMaxSize];
static size_t sSize;
static int sFile;
static int sErrors;


static bool
write_piece(int attribute, size_t offset, size_t length)
{
	for (size_t i = 0; i < length; i++)
		sBuffer[i] = 1 + rand() % 255;

	ssize_t written = pwrite(attribute, sBuffer, length, offset);
	if (written != (ssize_t)length) {
		printf("  writing %zu bytes at %zu: %zd, %s\n", length, offset, written,
			strerror(errno));
		sErrors++;
		return false;
	}

	if (offset > sSize)
		memset(sModel + sSize, 0, offset - sSize);
	memcpy(sModel + offset, sBuffer, length);
	if (offset + length > sSize)
		sSize = offset + length;
	return true;
}


static bool
check(const char* name, const char* what, size_t offset, size_t length)
{
	attr_info info;
	if (fs_stat_attr(sFile, name, &info) != 0) {
		printf("  %s: no attribute after writing %zu bytes at %zu\n", what,
			length, offset);
		sErrors++;
		return false;
	}

	memset(sBuffer, 0xff, sSize);
	ssize_t bytesRead = fs_read_attr(sFile, name, B_RAW_TYPE, 0, sBuffer,
		kMaxSize);
	size_t same = 0;
	while (same < sSize && sBuffer[same] == sModel[same])
		same++;
	if (info.size != (off_t)sSize || bytesRead != (ssize_t)sSize
		|| same < sSize) {
		printf("  %s: after writing %zu bytes at %zu, the size is %lld and "
			"%zd were read instead of %zu, wrong from %zu on\n", what, length,
			offset, (long long)info.size, bytesRead, sSize, same);
		sErrors++;
		return false;
	}
	return true;
}


/*!	Writes pieces, each of which starts at the end of the attribute, or
	behind it if \a gap is set.
*/
static void
run(const char* what, size_t firstOffset, size_t pieceSize, size_t gap,
	int pieces, bool others)
{
	static int sCount = 0;
	char name[64];
	snprintf(name, sizeof(name), "test:%d", sCount++);
	sSize = 0;

	int attribute = fs_fopen_attr(sFile, name, B_RAW_TYPE,
		O_RDWR | O_CREAT | O_TRUNC);
	if (attribute < 0) {
		printf("  %s: %s\n", what, strerror(errno));
		sErrors++;
		return;
	}

	for (int i = 0; i < pieces; i++) {
		size_t offset = i == 0 ? firstOffset : sSize + gap;
		if (offset + pieceSize > kMaxSize)
			break;
		if (!write_piece(attribute, offset, pieceSize)
			|| !check(name, what, offset, pieceSize)) {
			break;
		}
		if (others && i == 0) {
			// something behind it in the inode
			int32 value = 0x12345678;
			fs_write_attr(sFile, "test:other", B_INT32_TYPE, 0, &value,
				sizeof(value));
			if (!check(name, "with another attribute", offset, pieceSize))
				break;
		}
	}
	close(attribute);

	if (others) {
		int32 value = 0;
		if (fs_read_attr(sFile, "test:other", B_INT32_TYPE, 0, &value,
				sizeof(value)) != (ssize_t)sizeof(value)
			|| value != 0x12345678) {
			printf("  %s: the other attribute is damaged\n", what);
			sErrors++;
		}
		fs_remove_attr(sFile, "test:other");
	}
	fs_remove_attr(sFile, name);
}


static void
expect(const char* name, const char* what, const char* contents, size_t size)
{
	sSize = size;
	memcpy(sModel, contents, size);
	check(name, what, size, 0);
}


/*!	Opens an attribute of \a size bytes with O_TRUNC, and writes one byte at 1. */
static void
test_truncate(size_t size)
{
	const char* name = "test:truncate";
	char what[64];

	for (int create = 0; create < 2; create++) {
		snprintf(what, sizeof(what), "O_TRUNC of %zu bytes%s", size,
			create ? ", with O_CREAT" : "");

		memset(sBuffer, 'x', size);
		if (fs_write_attr(sFile, name, B_RAW_TYPE, 0, sBuffer, size)
				!= (ssize_t)size) {
			printf("  %s: write: %s\n", what, strerror(errno));
			sErrors++;
			return;
		}

		int attribute = create
			? fs_fopen_attr(sFile, name, B_RAW_TYPE,
				O_RDWR | O_CREAT | O_TRUNC)
			: fs_fopen_attr(sFile, name, B_RAW_TYPE, O_RDWR | O_TRUNC);
		if (attribute < 0) {
			printf("  %s: open: %s\n", what, strerror(errno));
			sErrors++;
			return;
		}

		expect(name, what, "", 0);
		if (pwrite(attribute, "y", 1, 1) != 1) {
			printf("  %s: write at 1: %s\n", what, strerror(errno));
			sErrors++;
		}
		expect(name, what, "\0y", 2);
		close(attribute);
		fs_remove_attr(sFile, name);
	}

	// fs_write_attr() replaces the attribute, also with nothing
	memset(sBuffer, 'x', size);
	fs_write_attr(sFile, name, B_RAW_TYPE, 0, sBuffer, size);
	fs_write_attr(sFile, name, B_RAW_TYPE, 0, "abc", 3);
	expect(name, "fs_write_attr() of 3 bytes", "abc", 3);
	fs_write_attr(sFile, name, B_RAW_TYPE, 1, "z", 1);
	expect(name, "fs_write_attr() of 1 byte at 1", "azc", 3);
	if (fs_write_attr(sFile, name, B_RAW_TYPE, 0, "", 0) != 0) {
		printf("  fs_write_attr() of nothing: %s\n", strerror(errno));
		sErrors++;
	}
	expect(name, "fs_write_attr() of nothing", "", 0);
	fs_remove_attr(sFile, name);
}


// Two independent opens keep the same attribute across removal, even if a
// new attribute by that name has been created and removed in the meantime.
static void
test_unlink(size_t size)
{
	const char* name = "test:unlink";
	memset(sModel, 'x', size);
	if (fs_write_attr(sFile, name, B_RAW_TYPE, 0, sModel, size) != (ssize_t)size) {
		sErrors++;
		return;
	}

	int reader = fs_fopen_attr(sFile, name, B_RAW_TYPE, O_RDONLY);
	int writer = fs_fopen_attr(sFile, name, B_RAW_TYPE, O_RDWR);
	struct stat st;
	attr_info info;
	if (reader < 0 || writer < 0 || fs_remove_attr(sFile, name) != 0
		|| fs_stat_attr(sFile, name, &info) == 0
		|| fstat(reader, &st) != 0 || st.st_size != (off_t)size
		|| pread(reader, sBuffer, size, 0) != (ssize_t)size
		|| memcmp(sBuffer, sModel, size) != 0) {
		printf("  cannot read removed attribute of %zu bytes\n", size);
		sErrors++;
	} else {
		for (int i = 0; i < 2; i++) {
			if (fs_write_attr(sFile, name, B_RAW_TYPE, 0, "new", 3) != 3
				|| pwrite(writer, "y", 1, size - 1) != 1
				|| pwrite(writer, "z", 1, size + 8192) != 1) {
				printf("  cannot write removed attribute of %zu bytes\n", size);
				sErrors++;
				break;
			}
			expect(name, "recreated attribute", "new", 3);
			fs_remove_attr(sFile, name);
		}
		close(writer);
		writer = -1;
		memset(sModel, 'x', size);
		sModel[size - 1] = 'y';
		memset(sModel + size, 0, 8192);
		sModel[size + 8192] = 'z';
		size += 8193;
		if (fstat(reader, &st) != 0 || st.st_size != (off_t)size
			|| pread(reader, sBuffer, size, 0) != (ssize_t)size
			|| memcmp(sBuffer, sModel, size) != 0
			|| fs_stat_attr(sFile, name, &info) == 0) {
			printf("  open attributes lost shared data after removal\n");
			sErrors++;
		}
	}
	if (reader >= 0)
		close(reader);
	if (writer >= 0)
		close(writer);
}


int
main(int argc, char** argv)
{
	const char* directory = argc > 1 ? argv[1] : ".";
	const int rounds = argc > 2 ? atoi(argv[2]) : 20;

	char path[PATH_MAX];
	snprintf(path, sizeof(path), "%s/bfs_attribute_write_test-%d", directory,
		(int)getpid());
	sFile = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
	if (sFile < 0) {
		perror(path);
		return 1;
	}

	run("appended by 100", 0, 100, 0, 100, false);
	run("appended by 100, with others", 0, 100, 0, 100, true);
	run("appended by 5000", 0, 5000, 0, 20, false);
	run("first write at 50", 50, 100, 0, 2, true);
	run("first write at 3000", 3000, 100, 0, 2, false);
	run("first write at 20000", 20000, 3000, 0, 2, false);
	run("small, then a gap of 5000", 0, 100, 5000, 5, false);
	run("small, then a gap of 13000", 0, 100, 13000, 5, true);

	test_truncate(30);
	test_truncate(700);
	test_truncate(20000);
	test_unlink(30);
	test_unlink(20000);

	for (int i = 0; i < rounds; i++) {
		size_t piece = 1 + rand() % 6000;
		size_t gap = rand() % 9000;
		char what[64];
		snprintf(what, sizeof(what), "pieces of %zu, gaps of %zu", piece, gap);
		run(what, rand() % 3 == 0 ? rand() % 9000 : 0, piece, gap, 10,
			rand() % 2 == 0);
	}

	close(sFile);
	unlink(path);

	if (sErrors != 0)
		printf("%d errors\nFAILED\n", sErrors);
	else
		printf("PASSED\n");
	return sErrors != 0 ? 1 : 0;
}
