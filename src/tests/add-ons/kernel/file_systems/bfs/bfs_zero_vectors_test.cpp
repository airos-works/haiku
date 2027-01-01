/*
 * Distributed under the terms of the MIT License.
 */


/*! Exercise the file cache's physical zero vectors with and without NVMe
	Write Zeroes. Run in a writable directory on the test volume. Fill the
	file first so that skipping the zero write cannot pass on a fresh disk.
*/


#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


static bool
check_gap(int fd, size_t prefix, size_t gap)
{
	static unsigned char block[128 * 1024];
	const size_t end = prefix + gap;
	const size_t size = end + 1;
	memset(block, 0xa5, sizeof(block));
	for (size_t pos = 0; pos < size; pos += sizeof(block)) {
		if (pwrite(fd, block, sizeof(block), pos) != (ssize_t)sizeof(block))
			return false;
	}
	if (fsync(fd) != 0 || ftruncate(fd, prefix) != 0
		|| pwrite(fd, "x", 1, end) != 1 || fsync(fd) != 0) {
		return false;
	}

	for (size_t pos = 0; pos < size; pos += sizeof(block)) {
		size_t count = size - pos;
		if (count > sizeof(block))
			count = sizeof(block);
		if (pread(fd, block, count, pos) != (ssize_t)count)
			return false;
		for (size_t i = 0; i < count; i++) {
			unsigned char expected = pos + i < prefix ? 0xa5
				: pos + i == end ? 'x' : 0;
			if (block[i] != expected) {
				fprintf(stderr, "Unexpected byte at %zu (prefix %zu, gap %zu)\n",
					pos + i, prefix, gap);
				return false;
			}
		}
	}
	return true;
}


int
main()
{
	char path[] = "bfs-zero-vectors-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0)
		return 1;
	close(fd);
	fd = open(path, O_RDWR | O_NOCACHE);
	unlink(path);
	if (fd < 0) {
		perror("open");
		return 1;
	}
	bool ok = check_gap(fd, 4096, 8 * 1024 * 1024)
		&& check_gap(fd, 512, 128 * 1024 + 512)
		&& check_gap(fd, 37, 256 * 1024 + 111)
		&& check_gap(fd, 4095, 2);
	close(fd);
	printf("File gaps and neighboring data: %s\n", ok ? "passed" : "failed");
	return ok ? 0 : 1;
}
