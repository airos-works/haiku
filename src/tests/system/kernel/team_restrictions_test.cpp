/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	restrict_team() (team_restrictions.h, docs/airos/TEAM-RESTRICTIONS.md):
	forked children restrict themselves and check what they can and cannot
	do any more; the test itself stays unrestricted and gives them a third
	team (a sleeping child) whose port and area they must not reach.
	Prints every check, exits with 0 when all passed.
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <debugger.h>
#include <image.h>
#include <team_restrictions.h>

#include <syscalls.h>


static int sFailures = 0;
static char sBase[B_PATH_NAME_LENGTH];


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


static const char*
path(const char* leaf)
{
	static char buffers[4][B_PATH_NAME_LENGTH];
	static int next = 0;
	char* buffer = buffers[next++ % 4];
	snprintf(buffer, B_PATH_NAME_LENGTH, "%s/%s", sBase, leaf);
	return buffer;
}


static status_t
open_status(const char* file, int mode)
{
	int fd = open(file, mode, 0644);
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


static void
make_file(const char* file)
{
	int fd = open(file, O_CREAT | O_WRONLY | O_TRUNC, 0644);
	if (fd >= 0) {
		write(fd, "secret\n", 7);
		close(fd);
	}
}


struct Fixture {
	team_id		parent;
	port_id		parentPort;
	area_id		parentArea;
	team_id		other;
	port_id		otherPort;
	area_id		otherArea;
};


static team_restricted_path sPaths[3];


static status_t
restrict_files_and_more(uint32 flags, const team_id* teams, uint32 teamCount)
{
	sPaths[0].path = strdup(path("ro"));
	sPaths[0].access = B_TEAM_RESTRICT_PATH_READ;
	sPaths[1].path = strdup(path("rw"));
	sPaths[1].access = B_TEAM_RESTRICT_PATH_READ | B_TEAM_RESTRICT_PATH_WRITE;
	// libroot reads a program before it asks the kernel to start it
	sPaths[2].path = "/bin";
	sPaths[2].access = B_TEAM_RESTRICT_PATH_READ;

	team_restrictions restrictions = {};
	restrictions.flags = flags;
	restrictions.paths = sPaths;
	restrictions.path_count = 3;
	restrictions.teams = teams;
	restrictions.team_count = teamCount;
	return restrict_team(&restrictions);
}


/*!	Everything restricted, nothing listed besides the two directories. */
static int
restricted_child(const Fixture& fixture)
{
	status_t status = restrict_files_and_more(B_TEAM_RESTRICT_ALL, NULL, 0);
	check(status == B_OK, "restrict_team(all)", status);
	if (status != B_OK)
		return sFailures;

	uint32 flags = 0;
	status = get_team_restrictions(B_CURRENT_TEAM, &flags);
	check(status == B_OK && flags == B_TEAM_RESTRICT_ALL,
		"get_team_restrictions() reports all", status);

	// files
	status = open_status(path("ro/file"), O_RDONLY);
	check(status == B_OK, "read a file in a read-only directory", status);
	status = open_status(path("ro/file"), O_RDWR);
	check(status == EACCES, "no writing in a read-only directory", status);
	status = open_status(path("ro/new"), O_CREAT | O_WRONLY);
	check(status == EACCES, "no creating in a read-only directory", status);
	status = open_status(path("secret/key"), O_RDONLY);
	check(status == EACCES, "no reading an unlisted file", status);
	status = open_status(path("rw/../secret/key"), O_RDONLY);
	check(status == EACCES, "no reading it through ..", status);

	status = errno_of(symlink(path("secret/key"), path("rw/link")));
	check(status == B_OK, "a symlink in the writable directory", status);
	status = open_status(path("rw/link"), O_RDONLY);
	check(status == EACCES, "no reading through the symlink", status);

	status = open_status(path("rw/new"), O_CREAT | O_RDWR);
	check(status == B_OK, "create a file in the writable directory", status);
	status = errno_of(mkdir(path("rw/dir"), 0755));
	check(status == B_OK, "make a directory there", status);
	status = errno_of(rename(path("rw/dir"), path("secret/dir")));
	check(status == EACCES, "no moving it out", status);
	status = errno_of(rename(path("secret/key"), path("rw/key")));
	check(status == EACCES, "no moving an unlisted file in", status);
	status = errno_of(link(path("secret/key"), path("rw/hardlink")));
	check(status == EACCES, "no hard link to an unlisted file", status);
	status = errno_of(unlink(path("rw/new")));
	check(status == B_OK, "remove the file", status);
	status = errno_of(unlink(path("secret/key")));
	check(status == EACCES, "no removing an unlisted file", status);

	struct stat st;
	status = errno_of(stat(path("secret/key"), &st));
	check(status == EACCES, "no stat() of an unlisted file", status);
	status = errno_of(stat(sBase, &st));
	check(status == B_OK, "stat() of a directory above a listed one", status);
	DIR* dir = opendir(sBase);
	status = dir == NULL ? errno : B_OK;
	if (dir != NULL)
		closedir(dir);
	check(status == EACCES, "no listing a directory above a listed one",
		status);
	status = errno_of(chdir(path("secret")));
	check(status == EACCES, "no chdir() into an unlisted directory", status);
	status = errno_of(chdir(path("rw")));
	check(status == B_OK, "chdir() into a listed one", status);
	status = open_status("../secret/key", O_RDONLY);
	check(status == EACCES, "no reading relative to it either", status);

	// processes
	pid_t pid = fork();
	if (pid == 0)
		_exit(0);
	status = pid < 0 ? errno : B_OK;
	check(status == EPERM, "no fork()", status);

	const char* args[] = { "/bin/true", NULL };
	thread_id thread = load_image(1, args, (const char**)environ);
	check(thread == B_NOT_ALLOWED, "no load_image()", thread);
	if (thread >= 0)
		kill_thread(thread);
	execv("/bin/true", (char* const*)args);
	check(errno == EPERM, "no exec()", errno);

	// sockets
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	status = fd < 0 ? errno : B_OK;
	if (fd >= 0)
		close(fd);
	check(status == EPERM, "no socket()", status);
	int pair[2];
	status = errno_of(socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
	check(status == B_OK, "socketpair() still works", status);

	// ports
	port_id own = create_port(1, "restricted own");
	status = write_port_etc(own, 'own ', NULL, 0, B_RELATIVE_TIMEOUT, 0);
	check(status == B_OK, "write its own port", status);
	status = write_port_etc(fixture.parentPort, 'chld', NULL, 0,
		B_RELATIVE_TIMEOUT, 0);
	check(status == B_OK, "write its parent's port", status);
	status = write_port_etc(fixture.otherPort, 'chld', NULL, 0,
		B_RELATIVE_TIMEOUT, 0);
	check(status == B_NOT_ALLOWED, "no writing another team's port", status);
	int32 code;
	ssize_t read = read_port_etc(fixture.parentPort, &code, NULL, 0,
		B_RELATIVE_TIMEOUT, 0);
	check(read == B_NOT_ALLOWED, "no reading its parent's port", read);
	status = set_port_owner(own, fixture.other);
	check(status == B_NOT_ALLOWED, "no giving a port to another team", status);

	// BMessenger::SendMessage() with a reply: the reply port goes to the
	// receiver until the reply is read, then comes back
	port_id reply = create_port(1, "lent reply port");
	status = set_port_owner(reply, getppid());
	check(status == B_OK, "lend a port to its parent", status);
	status = write_port(reply, 'rply', NULL, 0);
	check(status == B_OK, "a reply arrives in the lent port", status);
	read = read_port_etc(reply, &code, NULL, 0, B_RELATIVE_TIMEOUT, 0);
	check(read == 0 && code == 'rply', "read the lent port", read);
	status = set_port_owner(reply, getpid());
	check(status == B_OK, "take the lent port back", status);
	delete_port(reply);
	status = delete_port(fixture.otherPort);
	check(status == B_NOT_ALLOWED, "no deleting another team's port", status);
	status = send_data(fixture.other, 'data', NULL, 0);
		// a team's main thread has the team's ID
	check(status == B_NOT_ALLOWED, "no send_data() to another team", status);

	// areas
	void* address = NULL;
	area_id clone = clone_area("clone", &address, B_ANY_ADDRESS,
		B_READ_AREA, fixture.parentArea);
	check(clone >= 0, "clone its parent's area", clone);
	if (clone >= 0)
		delete_area(clone);
	clone = clone_area("clone", &address, B_ANY_ADDRESS, B_READ_AREA,
		fixture.otherArea);
	check(clone == B_NOT_ALLOWED, "no cloning another team's area", clone);

	// debugging, signals
	port_id debugPort = install_team_debugger(fixture.other, own);
	check(debugPort == B_NOT_ALLOWED, "no debugging another team", debugPort);
	status = errno_of(kill(fixture.other, 0));
	check(status == EPERM, "no signal to another team", status);
	status = errno_of(kill(getppid(), 0));
	check(status == EPERM, "no signal to its parent", status);
	status = errno_of(kill(getpid(), 0));
	check(status == B_OK, "a signal to itself", status);
	status = kill_team(fixture.other);
	check(status == B_NOT_ALLOWED, "no kill_team() of another team", status);

	// one way only
	team_restricted_path secretPath = { path("secret"),
		B_TEAM_RESTRICT_PATH_READ };
	team_restrictions wider = {};
	wider.paths = &secretPath;
	wider.path_count = 1;
	status = restrict_team(&wider);
	check(status == B_NOT_ALLOWED, "no widening the paths", status);
	team_id otherTeam = fixture.other;
	team_restrictions moreTeams = {};
	moreTeams.teams = &otherTeam;
	moreTeams.team_count = 1;
	status = restrict_team(&moreTeams);
	check(status == B_NOT_ALLOWED, "no widening the teams", status);

	team_restricted_path rwOnly = { path("rw"), B_TEAM_RESTRICT_PATH_READ };
	team_restrictions narrower = {};
	narrower.paths = &rwOnly;
	narrower.path_count = 1;
	status = restrict_team(&narrower);
	check(status == B_OK, "narrowing the paths", status);
	status = open_status(path("ro/file"), O_RDONLY);
	check(status == EACCES, "the narrowed path is gone", status);
	status = open_status(path("rw/other"), O_CREAT | O_RDWR);
	check(status == EACCES, "read-only now where it could write", status);

	return sFailures;
}


/*!	Only files and ports, with the other team listed, forking allowed: the
	list lets it reach the other team, and a forked grandchild inherits the
	restrictions.
*/
static int
listed_child(const Fixture& fixture)
{
	status_t status = restrict_files_and_more(
		B_TEAM_RESTRICT_FILES | B_TEAM_RESTRICT_PORTS | B_TEAM_RESTRICT_AREAS,
		&fixture.other, 1);
	check(status == B_OK, "restrict_team(files, ports, areas, 1 team)",
		status);
	if (status != B_OK)
		return sFailures;

	status = write_port_etc(fixture.otherPort, 'chld', NULL, 0,
		B_RELATIVE_TIMEOUT, 0);
	check(status == B_OK, "write a listed team's port", status);
	void* address = NULL;
	area_id clone = clone_area("clone", &address, B_ANY_ADDRESS, B_READ_AREA,
		fixture.otherArea);
	check(clone >= 0, "clone a listed team's area", clone);

	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	check(fd >= 0, "socket() without B_TEAM_RESTRICT_SOCKETS",
		fd < 0 ? errno : B_OK);
	if (fd >= 0)
		close(fd);

	fflush(stdout);
	pid_t grandchild = fork();
	if (grandchild == 0) {
		sFailures = 0;
		uint32 flags = 0;
		get_team_restrictions(B_CURRENT_TEAM, &flags);
		check(flags == (B_TEAM_RESTRICT_FILES | B_TEAM_RESTRICT_PORTS
				| B_TEAM_RESTRICT_AREAS),
			"a forked child inherits the restrictions", flags);
		status = open_status(path("secret/key"), O_RDONLY);
		check(status == EACCES, "and cannot read the unlisted file", status);
		status = write_port_etc(fixture.otherPort, 'gchd', NULL, 0,
			B_RELATIVE_TIMEOUT, 0);
		check(status == B_OK, "but writes the listed team's port", status);
		status = write_port_etc(fixture.parentPort, 'gchd', NULL, 0,
			B_RELATIVE_TIMEOUT, 0);
		check(status == B_NOT_ALLOWED,
			"and not its grandparent's (not listed)", status);
		fflush(stdout);
		_exit(sFailures);
	}
	check(grandchild > 0, "fork() without B_TEAM_RESTRICT_FORK",
		grandchild < 0 ? errno : B_OK);
	if (grandchild > 0) {
		int exitStatus = 0;
		waitpid(grandchild, &exitStatus, 0);
		if (!WIFEXITED(exitStatus) || WEXITSTATUS(exitStatus) != 0)
			sFailures++;
	}

	return sFailures;
}


static int
run_child(int (*function)(const Fixture&), const Fixture& fixture,
	const char* name)
{
	printf("%s:\n", name);
	fflush(stdout);
	pid_t child = fork();
	if (child == 0) {
		sFailures = 0;
		int failures = function(fixture);
		fflush(stdout);
		_exit(failures > 125 ? 125 : failures);
	}
	if (child < 0) {
		printf("  FAIL: fork(): %s\n", strerror(errno));
		return 1;
	}

	int status = 0;
	if (waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
		printf("  FAIL: %s did not exit normally\n", name);
		return 1;
	}
	return WEXITSTATUS(status);
}


int
main()
{
	setvbuf(stdout, NULL, _IOLBF, 0);

	uint32 probe;
	if (get_team_restrictions(B_CURRENT_TEAM, &probe) != B_OK) {
		printf("team_restrictions_test: no restrict_team() in this kernel\n");
		return 1;
	}

	snprintf(sBase, sizeof(sBase), "/tmp/team_restrictions_test.%d",
		(int)getpid());
	mkdir(sBase, 0755);
	mkdir(path("ro"), 0755);
	mkdir(path("rw"), 0755);
	mkdir(path("secret"), 0755);
	make_file(path("ro/file"));
	make_file(path("secret/key"));

	Fixture fixture;
	fixture.parent = getpid();
	fixture.parentPort = create_port(16, "team_restrictions_test");
	void* address = NULL;
	fixture.parentArea = create_area("team_restrictions_test", &address,
		B_ANY_ADDRESS, B_PAGE_SIZE, B_NO_LOCK,
		B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);

	// a third team: sleeps until it is killed
	pid_t other = fork();
	if (other == 0) {
		while (true)
			snooze(1000000);
	}
	fixture.other = other;
	fixture.otherPort = create_port(16, "team_restrictions_test other");
	set_port_owner(fixture.otherPort, other);
	address = NULL;
	area_id area = create_area("team_restrictions_test other", &address,
		B_ANY_ADDRESS, B_PAGE_SIZE, B_NO_LOCK,
		B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	fixture.otherArea = _kern_transfer_area(area, &address, B_ANY_ADDRESS,
		other);

	int failures = 0;
	if (other < 0 || fixture.parentPort < 0 || fixture.otherPort < 0
		|| fixture.parentArea < 0 || fixture.otherArea < 0) {
		printf("team_restrictions_test: setup failed\n");
		failures++;
	} else {
		failures += run_child(restricted_child, fixture, "everything restricted");
		failures += run_child(listed_child, fixture, "a listed team, fork");
	}

	uint32 flags = 1;
	get_team_restrictions(B_CURRENT_TEAM, &flags);
	printf("the test itself:\n");
	check(flags == 0, "stays unrestricted", flags);
	failures += sFailures;

	if (other > 0) {
		kill(other, SIGKILL);
		waitpid(other, NULL, 0);
	}
	delete_port(fixture.parentPort);

	char command[B_PATH_NAME_LENGTH + 16];
	snprintf(command, sizeof(command), "rm -rf %s", sBase);
	system(command);

	printf("team_restrictions_test: %s (%d failed)\n",
		failures == 0 ? "PASSED" : "FAILED", failures);
	return failures == 0 ? 0 : 1;
}
