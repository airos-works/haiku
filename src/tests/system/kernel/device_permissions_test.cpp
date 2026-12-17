/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Device node permissions (docs/airos/DEVICE-PERMISSIONS.md): devfs nodes
	belong to root, disks, memory and other raw hardware are for root only,
	and devfs checks open(), access(), opendir(), mkdir(), chmod() and
	chown() against them. Run as root: a forked child switches to an
	unprivileged user and checks what it can and cannot open. Prints every
	check, exits with 0 when all passed.
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const uid_t kUser = 1999;
static const gid_t kGroup = 1999;

static int sFailures = 0;


static void
check(bool ok, const char* what, status_t result)
{
	printf("  %s: %s", ok ? "ok  " : "FAIL", what);
	if (!ok)
		printf(" (got %s)", strerror(result));
	printf("\n");
	if (!ok)
		sFailures++;
}


static status_t
open_status(const char* file, int mode)
{
	int fd = open(file, mode);
	if (fd < 0)
		return errno;
	close(fd);
	return B_OK;
}


static status_t
errno_of(int result)
{
	return result < 0 ? errno : B_OK;
}


static bool
denied(status_t status)
{
	return status == EACCES || status == EPERM;
}


/*!	Finds a character device below \a directory (depth first), so that the
	test does not depend on which disk or sound driver the machine has.
	Looking the directories up as the unprivileged user also makes drivers
	publish their nodes from that user's team.
*/
static bool
find_device(const char* directory, char* found, size_t size, int depth = 0)
{
	if (depth > 8)
		return false;

	DIR* dir = opendir(directory);
	if (dir == NULL)
		return false;

	bool result = false;
	while (dirent* entry = readdir(dir)) {
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;

		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		struct stat st;
		if (lstat(path, &st) != 0)
			continue;

		if (S_ISDIR(st.st_mode)) {
			if (find_device(path, found, size, depth + 1)) {
				result = true;
				break;
			}
		} else if (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode)) {
			strlcpy(found, path, size);
			result = true;
			break;
		}
	}
	closedir(dir);
	return result;
}


static void
check_mode(const char* path, mode_t expected)
{
	char what[B_PATH_NAME_LENGTH + 64];
	struct stat st;
	status_t status = errno_of(stat(path, &st));
	snprintf(what, sizeof(what), "%s is owned by root with mode %03o", path,
		(unsigned)expected);
	check(status == B_OK && st.st_uid == 0 && (st.st_mode & 0777) == expected,
		what, status == B_OK ? B_BAD_VALUE : status);
	if (status == B_OK && ((st.st_mode & 0777) != expected || st.st_uid != 0)) {
		printf("        (mode %03o, owner %d)\n", (unsigned)(st.st_mode & 0777),
			(int)st.st_uid);
	}
}


static void
check_root_only(const char* path)
{
	char what[B_PATH_NAME_LENGTH + 64];

	status_t status = open_status(path, O_RDONLY);
	snprintf(what, sizeof(what), "cannot open %s for reading", path);
	check(denied(status), what, status);

	status = open_status(path, O_RDWR);
	snprintf(what, sizeof(what), "cannot open %s for writing", path);
	check(denied(status), what, status);

	status = errno_of(access(path, R_OK));
	snprintf(what, sizeof(what), "access(%s, R_OK) is refused", path);
	check(status == EACCES, what, status);

	status = errno_of(chmod(path, 0666));
	snprintf(what, sizeof(what), "cannot chmod %s", path);
	check(denied(status), what, status);

	status = errno_of(chown(path, kUser, kGroup));
	snprintf(what, sizeof(what), "cannot chown %s", path);
	check(denied(status), what, status);
}


static int
unprivileged_child()
{
	if (setgid(kGroup) != 0 || setuid(kUser) != 0) {
		printf("  FAIL: cannot become user %d: %s\n", (int)kUser,
			strerror(errno));
		return 1;
	}
	check(getuid() == kUser && geteuid() == kUser,
		"the child runs as an unprivileged user", B_BAD_VALUE);

	check_root_only("/dev/misc/mem");
	check_root_only("/dev/misc/poke");

	char device[B_PATH_NAME_LENGTH];
	if (find_device("/dev/disk", device, sizeof(device))) {
		check_root_only(device);
		check_mode(device, 0600);
	} else
		printf("  skip: no disk device\n");

	if (find_device("/dev/audio", device, sizeof(device)))
		check_root_only(device);
	else
		printf("  skip: no audio device\n");

	if (find_device("/dev/input", device, sizeof(device)))
		check_root_only(device);
	else
		printf("  skip: no input device\n");

	status_t status = open_status("/dev/null", O_RDWR);
	check(status == B_OK, "can open /dev/null for reading and writing",
		status);
	status = errno_of(access("/dev/null", R_OK | W_OK));
	check(status == B_OK, "access(/dev/null, R_OK | W_OK) is allowed", status);

	int fd = open("/dev/urandom", O_RDONLY);
	char buffer[16];
	status = fd < 0 ? errno : B_OK;
	if (fd >= 0) {
		if (read(fd, buffer, sizeof(buffer)) != (ssize_t)sizeof(buffer))
			status = errno;
		close(fd);
	}
	check(status == B_OK, "can read /dev/urandom", status);

	status = errno_of(mkdir("/dev/device_permissions_test", 0755));
	check(denied(status), "cannot make a directory in /dev", status);

	status = errno_of(chmod("/dev/null", 0600));
	check(denied(status), "cannot chmod /dev/null", status);

	// A pseudo terminal still works: grantpt() gives the terminal to the
	// unprivileged user, who did not own it
	fd = posix_openpt(O_RDWR | O_NOCTTY);
	status = fd < 0 ? errno : B_OK;
	check(status == B_OK, "can open a pseudo terminal", status);
	if (fd >= 0) {
		status = errno_of(grantpt(fd));
		check(status == B_OK, "grantpt() works", status);
		status = errno_of(unlockpt(fd));
		const char* name = ptsname(fd);
		struct stat st;
		status = name != NULL ? errno_of(stat(name, &st)) : B_ERROR;
		check(status == B_OK && st.st_uid == kUser,
			"the terminal belongs to the user", status);
		status = name != NULL ? open_status(name, O_RDWR | O_NOCTTY)
			: B_ERROR;
		check(status == B_OK, "can open its terminal side", status);
		close(fd);
	}

	return sFailures;
}


int
main()
{
	if (geteuid() != 0) {
		printf("device_permissions_test: must run as root\n");
		return 1;
	}

	printf("device_permissions_test\n");

	check_mode("/dev/misc/mem", 0600);
	check_mode("/dev/misc/poke", 0600);
	check_mode("/dev/null", 0666);
	check_mode("/dev/zero", 0666);

	status_t status = open_status("/dev/misc/mem", O_RDONLY);
	check(status == B_OK, "root can open /dev/misc/mem", status);

	status = errno_of(chmod("/dev/misc/poke", 0600));
	check(status == B_OK, "root can chmod /dev/misc/poke", status);

	fflush(stdout);
	pid_t child = fork();
	if (child < 0) {
		printf("  FAIL: fork: %s\n", strerror(errno));
		return 1;
	}
	if (child == 0)
		exit(unprivileged_child());

	int childStatus = 0;
	waitpid(child, &childStatus, 0);
	int childFailures = WIFEXITED(childStatus) ? WEXITSTATUS(childStatus) : 1;
	sFailures += childFailures;

	// the nodes that the child caused to be published are still root's
	char device[B_PATH_NAME_LENGTH];
	if (find_device("/dev/disk", device, sizeof(device)))
		check_mode(device, 0600);

	printf("device_permissions_test: %s (%d failed)\n",
		sFailures == 0 ? "PASSED" : "FAILED", sFailures);
	return sFailures == 0 ? 0 : 1;
}
