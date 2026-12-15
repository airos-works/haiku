/*
 * Distributed under the terms of the MIT License.
 */
#include "../../../servers/keystore/KeyStoreDatabase.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define CHECK(expression) do { if (!(expression)) { \
	fprintf(stderr, "line %d: %s failed\n", __LINE__, #expression); \
	return 1; } } while (0)


static bool
HasMode(const char* path, mode_t mode)
{
	struct stat info;
	return lstat(path, &info) == 0 && (info.st_mode & 07777) == mode;
}


int
main()
{
	char path[] = "/tmp/keystore-test-XXXXXX";
	CHECK(mkdtemp(path) != NULL && chdir(path) == 0);
	umask(0);
	const char* directory = "system/keystore";
	const char* database = "system/keystore/keystore_database";

	int fd = KeyStoreDatabase::Open(".");
	CHECK(fd >= 0);
	CHECK(HasMode(directory, 0700) && HasMode(database, 0600));
	CHECK(write(fd, "test", 4) == 4 && close(fd) == 0);

	// Upgrade in place without discarding any existing key data.
	CHECK(chmod(directory, 0755) == 0 && chmod(database, 0644) == 0);
	fd = KeyStoreDatabase::Open(".");
	CHECK(fd >= 0);
	CHECK(HasMode(directory, 0700) && HasMode(database, 0600));
	char data[4];
	CHECK(read(fd, data, sizeof(data)) == 4 && memcmp(data, "test", 4) == 0);
	CHECK(close(fd) == 0);

	// Refuse to change an unrelated file or directory through a link.
	CHECK(rename(database, "other") == 0 && chmod("other", 0644) == 0);
	CHECK(symlink("../../other", database) == 0);
	CHECK(KeyStoreDatabase::Open(".") < 0 && HasMode("other", 0644));
	CHECK(unlink(database) == 0 && unlink("other") == 0);
	CHECK(rmdir(directory) == 0 && mkdir("other", 0755) == 0);
	CHECK(symlink("../other", directory) == 0);
	CHECK(KeyStoreDatabase::Open(".") < 0 && HasMode("other", 0755));
	CHECK(unlink(directory) == 0 && rmdir("other") == 0);

	CHECK(rmdir("system") == 0 && chdir("/tmp") == 0 && rmdir(path) == 0);
	printf("PASS keystore permissions, upgrade and link rejection\n");
	return 0;
}
