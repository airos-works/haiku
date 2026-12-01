/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A shell on the kernel's serial debug port (/dev/misc/debug_serial), for
	lab images: the way to run commands on an Apple Silicon Mac that is a
	guest of m1n1's hypervisor (or has a serial cable) while it has no
	network. The shell runs on a pseudo terminal; this program moves the
	bytes between that and the port, and starts a new shell when one exits.

	Each line the shell prints is its own on the wire, between the kernel's
	messages. To pick a command's output out of the log, wrap it:
		echo @@begin; command; echo @@end $?
*/


#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>


static const char* const kPort = "/dev/misc/debug_serial";

static int sPort = -1;
static volatile int sMaster = -1;


static void*
port_to_shell(void*)
{
	char buffer[256];
	while (true) {
		ssize_t count = read(sPort, buffer, sizeof(buffer));
		if (count <= 0) {
			if (count < 0 && errno != EINTR)
				usleep(100000);
			continue;
		}
		int master = sMaster;
		if (master >= 0)
			write(master, buffer, count);
	}
	return NULL;
}


static pid_t
start_shell(int* _master)
{
	int master = posix_openpt(O_RDWR | O_NOCTTY);
	if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0)
		return -1;
	const char* slaveName = ptsname(master);
	if (slaveName == NULL)
		return -1;

	pid_t child = fork();
	if (child < 0)
		return -1;
	if (child == 0) {
		setsid();
		int slave = open(slaveName, O_RDWR);
		if (slave < 0)
			_exit(1);
		ioctl(slave, TIOCSCTTY, 0);

		// no echo: the other end is a log, not a terminal
		struct termios settings;
		if (tcgetattr(slave, &settings) == 0) {
			settings.c_lflag &= ~(ECHO | ECHOE | ECHOK | ECHONL);
			tcsetattr(slave, TCSANOW, &settings);
		}

		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);
		if (slave > 2)
			close(slave);
		close(master);
		close(sPort);

		setenv("TERM", "dumb", 1);
		setenv("HOME", "/boot/home", 1);
		setenv("PS1", "", 1);
		chdir("/boot/home");
		execl("/bin/sh", "sh", "-l", (char*)NULL);
		_exit(1);
	}

	*_master = master;
	return child;
}


int
main(int argc, char** argv)
{
	sPort = open(kPort, O_RDWR);
	if (sPort < 0) {
		fprintf(stderr, "serial_shell: %s: %s\n", kPort, strerror(errno));
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);

	pthread_t thread;
	if (pthread_create(&thread, NULL, port_to_shell, NULL) != 0)
		return 1;

	while (true) {
		int master;
		pid_t shell = start_shell(&master);
		if (shell < 0) {
			sleep(2);
			continue;
		}
		sMaster = master;
		const char* hello = "\r\n[serial_shell: shell started]\r\n";
		write(sPort, hello, strlen(hello));

		char buffer[1024];
		while (true) {
			ssize_t count = read(master, buffer, sizeof(buffer));
			if (count <= 0)
				break;
			write(sPort, buffer, count);
		}

		sMaster = -1;
		close(master);
		int status;
		waitpid(shell, &status, 0);
		sleep(1);
	}
	return 0;
}
