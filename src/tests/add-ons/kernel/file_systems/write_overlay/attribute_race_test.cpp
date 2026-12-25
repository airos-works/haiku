/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Checks the attributes of two files, first one operation after the other, then
	with several threads that create, write, read, rename, remove and list the
	same attributes of the same files.

	attribute_race_test [-t <milliseconds>] <file> <other file>
		Both have to exist. The attributes they have are renamed and back, and
		must be the same at the end: on an overlay, they should come from the
		medium. Attributes with names that begin with "race:" are removed.

	The exit status is 0 if everything was as expected.
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>

#include <fs_attr.h>
#include <OS.h>
#include <TypeConstants.h>

#include <syscalls.h>


struct Attribute {
	type_code	type;
	std::string	data;

	bool operator==(const Attribute& other) const
		{ return type == other.type && data == other.data; }
};
typedef std::map<std::string, Attribute> AttributeMap;

static const int kThreads = 6;
static const int kNames = 5;
static const size_t kRaceSize = 3000;

static const char* sPaths[2];
static AttributeMap sOriginal[2];
static bool sSameFile;
static bigtime_t sEnd;
static int32 sFailed = 0;
static int32 sFailedBefore = 0;
	// when the threads start
static int32 sOperations = 0;


static void
fail(const char* format, ...)
{
	if (atomic_add(&sFailed, 1) >= sFailedBefore + 20)
		return;

	char text[512];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	printf("FAIL: %s\n", text);
}


static bool
is_race(const char* name)
{
	return strncmp(name, "race:", 5) == 0;
}


static bool
read_attribute(int fd, const char* name, Attribute& attribute)
{
	attr_info info;
	if (fs_stat_attr(fd, name, &info) != 0)
		return false;

	attribute.type = info.type;
	attribute.data.assign(info.size, '\0');
	return fs_read_attr(fd, name, info.type, 0, &attribute.data[0], info.size)
		== info.size;
}


static AttributeMap
read_attributes(int fd)
{
	AttributeMap map;
	DIR* dir = fs_fopen_attr_dir(fd);
	if (dir == NULL) {
		fail("open the attributes: %s", strerror(errno));
		return map;
	}
	while (dirent* entry = fs_read_attr_dir(dir)) {
		if (map.count(entry->d_name) != 0)
			fail("%s is listed twice", entry->d_name);
		if (!read_attribute(fd, entry->d_name, map[entry->d_name]))
			fail("%s is listed, but: %s", entry->d_name, strerror(errno));
	}
	fs_close_attr_dir(dir);
	return map;
}


static void
expect(int fd, const char* name, const char* data, size_t size, const char* what)
{
	Attribute attribute;
	if (!read_attribute(fd, name, attribute))
		fail("%s: %s: %s", what, name, strerror(errno));
	else if (attribute.data != std::string(data, size)) {
		fail("%s: %s has %zu other bytes", what, name,
			attribute.data.size());
	}
}


static void
expect_none(int fd, const char* name, const char* what)
{
	attr_info info;
	if (fs_stat_attr(fd, name, &info) == 0)
		fail("%s: %s is still there", what, name);
}


static status_t
rename_attribute(int from, const char* fromName, int to, const char* toName)
{
	return _kern_rename_attr(from, fromName, to, toName);
}


static int
open_file(const char* path)
{
	int fd = open(path, O_RDWR);
	if (fd < 0) {
		// only the attributes can be changed, without a write overlay
		fd = open(path, O_RDONLY);
	}
	return fd;
}


/*!	Renames the attributes the files came with, and back.
	\return Whether attributes can be renamed at all.
*/
static bool
test_rename_original(const int* fds)
{
	bool supported = true;
	for (int i = 0; i < 2 && supported; i++) {
		int count = 0;
		for (AttributeMap::iterator it = sOriginal[i].begin();
				it != sOriginal[i].end(); it++, count++) {
			const char* name = it->first.c_str();
			const std::string& data = it->second.data;
			const char* newName = "race:renamed";

			// every other one is open meanwhile
			int open = -1;
			if (count % 2 == 1)
				open = fs_fopen_attr(fds[i], name, it->second.type, O_RDONLY);

			// every third one goes to the other file
			const int to = count % 3 == 2 ? fds[1 - i] : fds[i];
			status_t status = rename_attribute(fds[i], name, to, newName);
			if (status == B_UNSUPPORTED || status == B_NOT_SUPPORTED) {
				supported = false;
				if (open >= 0)
					close(open);
				break;
			}
			if (status != B_OK) {
				fail("rename %s: %s", name, strerror(status));
				if (open >= 0)
					close(open);
				continue;
			}

			expect(to, newName, data.data(), data.size(), "renamed original");
			expect_none(fds[i], name, "renamed original");
			if (open >= 0) {
				std::string buffer(data.size(), '\0');
				ssize_t bytes = read(open, &buffer[0], buffer.size());
				if (bytes != (ssize_t)data.size() || buffer != data) {
					fail("read %s, open while it was renamed: %zd, %s", name,
						bytes, strerror(errno));
				}
				close(open);
			}

			status = rename_attribute(to, newName, fds[i], name);
			if (status != B_OK)
				fail("rename %s back: %s", name, strerror(status));
			expect(fds[i], name, data.data(), data.size(), "renamed back");
		}
	}
	return supported;
}


static void
test_rename(const int* fds)
{
	fs_write_attr(fds[0], "race:a", B_STRING_TYPE, 0, "first", 5);

	int open = fs_fopen_attr(fds[0], "race:a", B_STRING_TYPE, O_RDWR);
	status_t status = rename_attribute(fds[0], "race:a", fds[0], "race:b");
	if (status != B_OK)
		fail("rename: %s", strerror(status));
	expect_none(fds[0], "race:a", "rename");
	expect(fds[0], "race:b", "first", 5, "rename");

	// in the same file, it is still the same attribute
	if (pwrite(open, "F", 1, 0) != 1)
		fail("write to a renamed one: %s", strerror(errno));
	expect(fds[0], "race:b", "First", 5, "rename, then write");
	close(open);

	status = rename_attribute(fds[0], "race:none", fds[0], "race:c");
	if (status != B_ENTRY_NOT_FOUND)
		fail("rename one that does not exist: %s", strerror(status));

	status = rename_attribute(fds[0], "race:b", fds[0], "race:b");
	if (status != B_OK)
		fail("rename to the same name: %s", strerror(status));
	expect(fds[0], "race:b", "First", 5, "rename to the same name");

	if (sSameFile) {
		fs_remove_attr(fds[0], "race:b");
		return;
	}

	// over an existing one it either fails or replaces that one
	fs_write_attr(fds[1], "race:b", B_STRING_TYPE, 0, "other", 5);
	status = rename_attribute(fds[0], "race:b", fds[1], "race:b");
	if (status == B_OK) {
		expect(fds[1], "race:b", "First", 5, "rename over another");
		expect_none(fds[0], "race:b", "rename over another");
	} else {
		expect(fds[1], "race:b", "other", 5, "failed rename");
		expect(fds[0], "race:b", "First", 5, "failed rename");
	}

	fs_remove_attr(fds[0], "race:b");
	fs_remove_attr(fds[1], "race:b");
}


static void
test_removed(const int* fds)
{
	fs_write_attr(fds[0], "race:a", B_STRING_TYPE, 0, "first", 5);
	int open = fs_fopen_attr(fds[0], "race:a", B_STRING_TYPE, O_RDWR);
	if (open < 0) {
		fail("open an attribute: %s", strerror(errno));
		return;
	}
	if (fs_remove_attr(fds[0], "race:a") != 0)
		fail("remove: %s", strerror(errno));
	expect_none(fds[0], "race:a", "remove");

	// must not reach the new one of that name
	fs_write_attr(fds[0], "race:a", B_STRING_TYPE, 0, "second", 6);
	char buffer[2000];
	memset(buffer, 'x', sizeof(buffer));
	pwrite(open, buffer, sizeof(buffer), 0);
	pread(open, buffer, sizeof(buffer), 0);
	struct stat st;
	fstat(open, &st);
	close(open);
	expect(fds[0], "race:a", "second", 6, "a new one instead of a removed one");
	fs_remove_attr(fds[0], "race:a");
}


static void
test_list_and_remove(const int* fds)
{
	const int kCount = 40;
	char name[32];
	for (int i = 0; i < kCount; i++) {
		snprintf(name, sizeof(name), "race:%d", i);
		fs_write_attr(fds[0], name, B_INT32_TYPE, 0, &i, sizeof(i));
	}

	int count = 0;
	DIR* dir = fs_fopen_attr_dir(fds[0]);
	while (dirent* entry = fs_read_attr_dir(dir)) {
		if (!is_race(entry->d_name))
			continue;
		count++;
		if (fs_remove_attr(fds[0], entry->d_name) != 0)
			fail("remove %s: %s", entry->d_name, strerror(errno));
	}
	if (count != kCount)
		fail("listed %d of %d while they were removed", count, kCount);

	fs_rewind_attr_dir(dir);
	while (dirent* entry = fs_read_attr_dir(dir)) {
		if (is_race(entry->d_name))
			fail("%s is still there", entry->d_name);
	}
	fs_close_attr_dir(dir);
}


static void*
race_thread(void* cookie)
{
	unsigned int seed = (addr_t)cookie + 1;
	int fds[2];
	void* mapped[2];
	for (int i = 0; i < 2; i++) {
		fds[i] = open_file(sPaths[i]);
		mapped[i] = mmap(NULL, kRaceSize, PROT_READ, MAP_SHARED, fds[i], 0);
	}
	char* buffer = (char*)malloc(kRaceSize);

	while (system_time() < sEnd && sFailed < sFailedBefore + 20) {
		atomic_add(&sOperations, 1);
		const int which = rand_r(&seed) % 2;
		const int fd = fds[which];
		char name[32];
		char otherName[32];
		snprintf(name, sizeof(name), "race:%d", rand_r(&seed) % kNames);
		snprintf(otherName, sizeof(otherName), "race:%d",
			rand_r(&seed) % kNames);

		switch (rand_r(&seed) % 8) {
			case 0:
			case 1:
			{
				// all of an attribute is always the same byte
				int attr = fs_fopen_attr(fd, name, B_RAW_TYPE,
					O_CREAT | O_WRONLY | (rand_r(&seed) % 2 ? O_TRUNC : 0));
				if (attr < 0)
					break;
				memset(buffer, 'a' + rand_r(&seed) % 26, kRaceSize);
				ssize_t bytes = pwrite(attr, buffer, kRaceSize, 0);
				if (bytes != (ssize_t)kRaceSize) {
					fail("write %s: %zd, %s", name, bytes,
						strerror(errno));
				}
				close(attr);
				break;
			}

			case 2:
			case 3:
			{
				int attr = fs_fopen_attr(fd, name, B_RAW_TYPE, O_RDONLY);
				if (attr < 0)
					break;
				if (rand_r(&seed) % 4 == 0)
					snooze(200);
				ssize_t bytes = pread(attr, buffer, kRaceSize, 0);
				if (bytes != 0 && bytes != (ssize_t)kRaceSize) {
					fail("read %s: %zd, %s", name, bytes, strerror(errno));
				}
				for (ssize_t i = 1; i < bytes; i++) {
					if (buffer[i] != buffer[0]) {
						fail("%s has %#x at %zd, and %#x at 0", name,
							buffer[i], i, buffer[0]);
						break;
					}
				}
				close(attr);
				break;
			}

			case 4:
				fs_remove_attr(fd, name);
				break;

			case 5:
				rename_attribute(fd, name, fds[rand_r(&seed) % 2], otherName);
				break;

			case 6:
			{
				// the others are there once, whatever happens to ours
				std::map<std::string, int> seen;
				DIR* dir = fs_fopen_attr_dir(fd);
				if (dir == NULL) {
					fail("open the attributes: %s", strerror(errno));
					break;
				}
				while (dirent* entry = fs_read_attr_dir(dir)) {
					if (!is_race(entry->d_name))
						seen[entry->d_name]++;
				}
				fs_close_attr_dir(dir);
				AttributeMap& original = sOriginal[which];
				for (AttributeMap::iterator it = original.begin();
						it != original.end(); it++) {
					if (seen[it->first] != 1) {
						fail("%s was listed %d times", it->first.c_str(),
							seen[it->first]);
					}
				}
				break;
			}

			case 7:
			{
				// a buffer that has to be read from the file first
				if (mapped[which] == MAP_FAILED)
					break;
				posix_madvise(mapped[which], kRaceSize, POSIX_MADV_DONTNEED);
				char own[32];
				snprintf(own, sizeof(own), "race:own%d", (int)(addr_t)cookie);
				ssize_t bytes = fs_write_attr(fd, own, B_RAW_TYPE, 0,
					mapped[which], kRaceSize);
				if (bytes != (ssize_t)kRaceSize) {
					fail("write from a mapping: %zd, %s", bytes,
						strerror(errno));
				} else if (fs_read_attr(fd, own, B_RAW_TYPE, 0, buffer,
							kRaceSize) != (ssize_t)kRaceSize
						|| memcmp(buffer, mapped[which], kRaceSize) != 0) {
					fail("%s is not what was written", own);
				}
				break;
			}
		}
	}

	free(buffer);
	for (int i = 0; i < 2; i++) {
		if (mapped[i] != MAP_FAILED)
			munmap(mapped[i], kRaceSize);
		close(fds[i]);
	}
	return NULL;
}


int
main(int argc, char** argv)
{
	bigtime_t duration = 5000;
	int option;
	while ((option = getopt(argc, argv, "t:")) != -1) {
		if (option != 't')
			return 2;
		duration = atoi(optarg);
	}
	if (argc - optind != 2) {
		fprintf(stderr, "usage: %s [-t <milliseconds>] <file> <other file>\n",
			argv[0]);
		return 2;
	}

	int fds[2];
	size_t count = 0;
	for (int i = 0; i < 2; i++) {
		sPaths[i] = argv[optind + i];
		fds[i] = open_file(sPaths[i]);
		if (fds[i] < 0) {
			fprintf(stderr, "%s: %s\n", sPaths[i], strerror(errno));
			return 2;
		}
		struct stat st;
		if (fstat(fds[i], &st) != 0 || st.st_size < (off_t)kRaceSize) {
			fprintf(stderr, "%s: needs %zu bytes\n", sPaths[i], kRaceSize);
			return 2;
		}
		sOriginal[i] = read_attributes(fds[i]);
		count += sOriginal[i].size();
	}
	sSameFile = strcmp(sPaths[0], sPaths[1]) == 0;
	printf("%zu attributes\n", count);

	const bool canRename = test_rename_original(fds);
	if (canRename)
		test_rename(fds);
	else
		printf("attributes cannot be renamed here\n");
	test_removed(fds);
	test_list_and_remove(fds);
	printf("one after the other: %" B_PRId32 " failed\n", sFailed);
	fflush(stdout);

	sFailedBefore = sFailed;
	sEnd = system_time() + duration * 1000;
	std::vector<pthread_t> threads(kThreads);
	for (int i = 0; i < kThreads; i++)
		pthread_create(&threads[i], NULL, race_thread, (void*)(addr_t)i);
	for (int i = 0; i < kThreads; i++)
		pthread_join(threads[i], NULL);

	for (int i = 0; i < 2; i++) {
		AttributeMap now = read_attributes(fds[i]);
		for (AttributeMap::iterator it = now.begin(); it != now.end();) {
			AttributeMap::iterator next = it;
			next++;
			if (is_race(it->first.c_str())) {
				fs_remove_attr(fds[i], it->first.c_str());
				now.erase(it);
			}
			it = next;
		}
		if (now != sOriginal[i])
			fail("%s does not have its attributes any more", sPaths[i]);
		close(fds[i]);
	}

	printf("%" B_PRId32 " operations: %s\n", sOperations,
		sFailed == 0 ? "PASS" : "FAILED");
	return sFailed == 0 ? 0 : 1;
}
