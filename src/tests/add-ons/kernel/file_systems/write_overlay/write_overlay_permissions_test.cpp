/*
 * Distributed under the terms of the MIT License.
 */

// Run on the live boot volume. A mode check with stat() alone won't catch
// an overlay that reports the right bits but grants access unconditionally.
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>


#define CHECK(expression) do { if (!(expression)) { \
	fprintf(stderr, "line %d: %s failed\n", __LINE__, #expression); \
	return 1; } } while (0)


static int
CheckOtherUser()
{
	CHECK(setgroups(0, NULL) == 0 && setgid(1000) == 0 && setuid(1000) == 0);
	CHECK(geteuid() == 1000 && getegid() == 1000);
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
	CHECK(fstat(fd, &info) == 0 && info.st_uid == 1000 && info.st_gid == 1000);
	CHECK(close(fd) == 0);
	fd = open("scratch/own", O_RDWR);
	CHECK(fd >= 0 && close(fd) == 0);
	CHECK(unlink("scratch/own") == 0);
	return 0;
}


int
main()
{
	char path[] = "/tmp/overlay-permissions-XXXXXX";
	CHECK(mkdtemp(path) != NULL && chdir(path) == 0);
	umask(0);
	CHECK(chmod(".", 0755) == 0);
	CHECK(mkdir("private", 0700) == 0 && mkdir("scratch", 0777) == 0);
	CHECK(close(creat("private/public", 0644)) == 0);
	CHECK(close(creat("database", 0600)) == 0);
	CHECK(close(creat("shared", 0644)) == 0);

	pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0)
		_exit(CheckOtherUser());
	int status;
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	CHECK(unlink("private/public") == 0 && unlink("database") == 0);
	CHECK(unlink("shared") == 0 && rmdir("scratch") == 0);
	CHECK(rmdir("private") == 0 && chdir("/tmp") == 0 && rmdir(path) == 0);
	puts("PASS cross-user file and directory access and creator ownership");
	return 0;
}
