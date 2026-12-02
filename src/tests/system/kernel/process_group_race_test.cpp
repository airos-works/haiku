/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	process_group_race_test [setsid | race [seconds] [processes]]: process
	groups and sessions coming and going the way they do when a Terminal
	closes its shell (haiku#265, "reference count is negative" in
	~ProcessGroup()). Without arguments it runs both parts, the race for 30 s
	in 8 processes.

	setsid: a process that has left the process group it leads, while that
	group still has members, must not be able to make a session (POSIX,
	EPERM). Before, it got a second process group with the ID of the first
	one, and lookups by ID found the wrong one of the two.

	race: each process repeats: open a pseudo terminal, fork a child that
	makes a session with it as controlling terminal and its own group in the
	foreground (as Terminal's shell does), gives it a child of its own in
	another process group of that session, and exits; reap it. The child's
	exit signals its foreground group while the parent's wait_for_child()
	drops that group, and the grandchild's group gets an orphaned check while
	the grandchild dies. The kernel panicked when a group that was being
	destroyed was looked up and used again.

	Prints PASS or FAIL; a kernel panic or a hang fails too.
*/


#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <OS.h>


static bool
check_setsid_with_group_left_behind()
{
	pid_t tester = fork();
	if (tester < 0) {
		perror("fork");
		return false;
	}

	if (tester == 0) {
		// lead a process group of our own, with a member that stays in it
		if (setpgid(0, 0) != 0) {
			perror("setpgid(0, 0)");
			_exit(2);
		}
		pid_t member = fork();
		if (member == 0) {
			pause();
			_exit(0);
		}

		// another process group in the session, then move to it
		pid_t other = fork();
		if (other == 0) {
			pause();
			_exit(0);
		}
		if (setpgid(other, other) != 0 || setpgid(0, other) != 0) {
			perror("setpgid");
			kill(member, SIGKILL);
			kill(other, SIGKILL);
			_exit(2);
		}

		pid_t session = setsid();
		int error = errno;

		kill(member, SIGKILL);
		kill(other, SIGKILL);
		waitpid(member, NULL, 0);
		waitpid(other, NULL, 0);

		if (session >= 0) {
			printf("setsid(): made session %d although process group %d "
				"still exists\n", (int)session, (int)getpid());
			_exit(1);
		}
		printf("setsid() with process group %d left behind: %s (expected "
			"EPERM)\n", (int)getpid(), strerror(error));
		_exit(error == EPERM ? 0 : 1);
	}

	int status;
	if (waitpid(tester, &status, 0) < 0) {
		perror("waitpid");
		return false;
	}
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}


static void
session_child(const char* ttyName)
{
	if (setsid() < 0)
		_exit(1);

	// as session leader the first terminal we open becomes our controlling
	// terminal
	int slave = open(ttyName, O_RDWR);
	if (slave < 0)
		_exit(1);
	ioctl(slave, TIOCSCTTY, 0);
	tcsetpgrp(slave, getpgrp());

	// a job in another process group of the session
	pid_t job = fork();
	if (job == 0) {
		setpgid(0, 0);
		for (volatile int i = 0; i < (getpid() % 7) * 500; i++)
			;
		_exit(0);
	}
	if (job > 0)
		setpgid(job, job);

	_exit(0);
}


static void
run_loop(int seconds, int index)
{
	bigtime_t end = system_time() + (bigtime_t)seconds * 1000000;
	int64 rounds = 0;
	while (system_time() < end) {
		int master = posix_openpt(O_RDWR | O_NOCTTY);
		if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) {
			perror("posix_openpt");
			_exit(1);
		}
		char ttyName[64];
		strlcpy(ttyName, ptsname(master), sizeof(ttyName));

		pid_t child = fork();
		if (child == 0) {
			close(master);
			session_child(ttyName);
		}
		if (child < 0) {
			perror("fork");
			_exit(1);
		}

		while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
			;
		close(master);
		rounds++;
	}

	printf("process %d: %" B_PRId64 " sessions\n", index, rounds);
	_exit(0);
}


static bool
run_race(int seconds, int processes)
{
	pid_t children[64];
	for (int i = 0; i < processes; i++) {
		children[i] = fork();
		if (children[i] == 0)
			run_loop(seconds, i);
	}

	bool ok = true;
	for (int i = 0; i < processes; i++) {
		int status;
		if (children[i] < 0 || waitpid(children[i], &status, 0) < 0
			|| !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			ok = false;
		}
	}
	return ok;
}


int
main(int argc, char** argv)
{
	bool doSetsid = argc < 2 || strcmp(argv[1], "setsid") == 0;
	bool doRace = argc < 2 || strcmp(argv[1], "race") == 0;
	int seconds = argc > 2 ? atoi(argv[2]) : 30;
	int processes = argc > 3 ? atoi(argv[3]) : 8;
	if ((!doSetsid && !doRace) || seconds < 1 || processes < 1
		|| processes > 64) {
		fprintf(stderr, "usage: %s [setsid | race [seconds] [processes "
			"(1-64)]]\n", argv[0]);
		return 2;
	}

	// SIGHUP comes with the sessions' ends; it is not what is tested
	signal(SIGHUP, SIG_IGN);

	bool ok = true;
	if (doSetsid)
		ok = check_setsid_with_group_left_behind() && ok;
	if (doRace)
		ok = run_race(seconds, processes) && ok;

	printf("%s\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
