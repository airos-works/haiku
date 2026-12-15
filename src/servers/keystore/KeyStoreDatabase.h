/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _KEY_STORE_DATABASE_H
#define _KEY_STORE_DATABASE_H

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>


namespace KeyStoreDatabase {


static inline int
OpenDirectory(int parent, const char* name, mode_t mode)
{
	if (mkdirat(parent, name, mode) != 0 && errno != EEXIST)
		return -1;

	return openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}


// Check the opened object before changing anything. Reuse the same descriptor
// for I/O so a concurrent rename cannot substitute another database.
static inline bool
MakePrivate(int fd, mode_t mode)
{
	struct stat info;
	if (fstat(fd, &info) != 0)
		return false;
	if (info.st_uid != geteuid() || (mode == 0600
			&& (!S_ISREG(info.st_mode) || info.st_nlink != 1))) {
		errno = EPERM;
		return false;
	}

	if ((info.st_mode & 07777) == mode)
		return true;
	if (fchmod(fd, mode) != 0 || fstat(fd, &info) != 0)
		return false;
	if ((info.st_mode & 07777) != mode) {
		errno = EACCES;
		return false;
	}
	return true;
}


static inline int
Open(const char* settingsPath)
{
	int settings = open(settingsPath, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (settings < 0)
		return -1;

	int system = OpenDirectory(settings, "system", 0755);
	close(settings);
	if (system < 0)
		return -1;

	int directory = OpenDirectory(system, "keystore", 0700);
	close(system);
	if (directory < 0)
		return -1;
	if (!MakePrivate(directory, 0700)) {
		close(directory);
		return -1;
	}

	int database = openat(directory, "keystore_database",
		O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
	close(directory);
	if (database < 0)
		return -1;
	if (!MakePrivate(database, 0600)) {
		close(database);
		return -1;
	}

	return database;
}


} // namespace KeyStoreDatabase

#endif // _KEY_STORE_DATABASE_H
