/*
 * Distributed under the terms of the MIT License.
 */

// Run on both writable BFS and live images. Checking stat() alone misses
// an overlay that reports the right bits but grants access unconditionally.
// The directory to use can be given, it is /tmp otherwise.
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fs_attr.h>
#include <TypeConstants.h>

#include <syscalls.h>


#define CHECK(expression) do { if (!(expression)) { \
	fprintf(stderr, "line %d: %s failed\n", __LINE__, #expression); \
	return 1; } } while (0)


static const uid_t kOtherUser = 1000;
static const gid_t kOtherGroup = 1000;


// Attributes have the permissions of their file.
static int
CheckAttributes()
{
	int secret = open("scratch/secret", O_RDONLY);
	CHECK(secret < 0 && errno == EACCES);
	CHECK(fs_open_attr("scratch/secret", "test", B_STRING_TYPE, O_RDONLY) < 0);

	int shared = open("shared", O_RDONLY);
	CHECK(shared >= 0);
	int own = open("scratch/own", O_CREAT | O_EXCL | O_RDWR, 0600);
	CHECK(own >= 0);

	char buffer[8];
	attr_info info;
	CHECK(fs_read_attr(shared, "test", B_STRING_TYPE, 0, buffer, 8) == 6);
	CHECK(fs_write_attr(shared, "test", B_STRING_TYPE, 0, "x", 1) < 0);
	CHECK(fs_fopen_attr(shared, "test", B_STRING_TYPE, O_WRONLY) < 0);
	CHECK(fs_fopen_attr(shared, "test", B_STRING_TYPE, O_RDWR) < 0);
	CHECK(fs_fopen_attr(shared, "new", B_STRING_TYPE,
		O_CREAT | O_WRONLY) < 0);
	CHECK(fs_remove_attr(shared, "test") != 0);
	CHECK(fs_stat_attr(shared, "test", &info) == 0 && info.size == 6);
	CHECK(fs_stat_attr(shared, "new", &info) != 0);

	CHECK(fs_write_attr(own, "own", B_STRING_TYPE, 0, "own", 3) == 3);
	CHECK(_kern_rename_attr(shared, "test", own, "test") != B_OK);
	CHECK(_kern_rename_attr(shared, "test", shared, "new") != B_OK);
	CHECK(_kern_rename_attr(own, "own", shared, "own") != B_OK);
	CHECK(fs_stat_attr(shared, "test", &info) == 0 && info.size == 6);
	CHECK(fs_stat_attr(own, "own", &info) == 0 && info.size == 3);
	CHECK(fs_remove_attr(own, "own") == 0);

	CHECK(close(own) == 0 && close(shared) == 0);
	CHECK(unlink("scratch/own") == 0);
	return 0;
}


static int
CheckOtherUser()
{
	CHECK(setgroups(0, NULL) == 0);
	CHECK(setgid(kOtherGroup) == 0 && setuid(kOtherUser) == 0);
	CHECK(geteuid() == kOtherUser && getegid() == kOtherGroup);
	CHECK(open("database", O_RDONLY) < 0 && errno == EACCES);
	CHECK(open("private/public", O_RDONLY) < 0 && errno == EACCES);
	CHECK(open("private/new", O_CREAT | O_WRONLY, 0600) < 0);
	CHECK(open("private", O_DIRECTORY | O_RDONLY) < 0);
	CHECK(access("database", R_OK) < 0);
	CHECK(chmod("database", 0644) < 0);
	CHECK(unlink("database") < 0);
	CHECK(rename("database", "other") < 0);

	int fd = open("shared", O_RDONLY);
	CHECK(fd >= 0 && close(fd) == 0);
	CHECK(open("shared", O_WRONLY) < 0);
	fd = open("scratch/own", O_CREAT | O_EXCL | O_RDWR, 0600);
	CHECK(fd >= 0);
	struct stat info;
	CHECK(fstat(fd, &info) == 0);
	CHECK(info.st_uid == kOtherUser);
	CHECK(info.st_gid == kOtherGroup);
	CHECK(close(fd) == 0);
	fd = open("scratch/own", O_RDWR);
	CHECK(fd >= 0 && close(fd) == 0);
	CHECK(unlink("scratch/own") == 0);
	return CheckAttributes();
}


static int
WriteAttribute(const char* file)
{
	int fd = open(file, O_RDWR);
	CHECK(fd >= 0);
	CHECK(fs_write_attr(fd, "test", B_STRING_TYPE, 0, "value", 6) == 6);
	CHECK(close(fd) == 0);
	return 0;
}


int
main(int argc, char** argv)
{
	const char* directory = argc > 1 ? argv[1] : "/tmp";
	char path[256];
	snprintf(path, sizeof(path), "%s/overlay-permissions-XXXXXX", directory);
	CHECK(mkdtemp(path) != NULL && chdir(path) == 0);
	umask(0);
	CHECK(chmod(".", 0755) == 0);
	CHECK(mkdir("private", 0700) == 0);
	// BFS inherits the directory's group. The live overlay uses the
	// creator's effective group. Give the test user a directory where
	// both policies should assign the same non-root group.
	CHECK(mkdir("scratch", 0770) == 0);
	CHECK(chown("scratch", (uid_t)-1, kOtherGroup) == 0);
	CHECK(close(creat("private/public", 0644)) == 0);
	CHECK(close(creat("database", 0600)) == 0);
	CHECK(close(creat("shared", 0644)) == 0);
	CHECK(close(creat("scratch/secret", 0600)) == 0);
	CHECK(WriteAttribute("shared") == 0);
	CHECK(WriteAttribute("scratch/secret") == 0);

	pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0)
		_exit(CheckOtherUser());
	int status;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	CHECK(unlink("private/public") == 0 && unlink("database") == 0);
	CHECK(unlink("shared") == 0 && unlink("scratch/secret") == 0);
	CHECK(rmdir("scratch") == 0);
	CHECK(rmdir("private") == 0 && chdir("/") == 0 && rmdir(path) == 0);
	puts("PASS cross-user file, directory and attribute access and creator "
		"ownership");
	return 0;
}
