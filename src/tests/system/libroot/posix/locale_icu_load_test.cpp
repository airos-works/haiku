/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	libroot loads ICU when a program first needs it, which can be long after
	setlocale(): in localtime(), with other threads running. This checks that

	- it doesn't deadlock with a library that is being loaded at that time and
	  whose initialization uses localtime(), too,
	- a program still gets the dlerror() of its own dlopen(),
	- a localtime() that couldn't load ICU, because there was no file descriptor
	  left, doesn't leave the program without time zones forever,
	- a child process that is the first to need ICU gets it.

	Each part runs in a process of its own. The library is a copy of this
	program.
*/


#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <locale.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <OS.h>


#define LIBRARY_VARIABLE "LOCALE_ICU_LOAD_TEST_LIBRARY"

static const int kDeadline = 20;
	// seconds
static char sLibrary[256];


/*!	Whether localtime() knows that Tokyo is nine hours ahead. */
static bool
time_zone_works()
{
	time_t time = 1000000000;
	struct tm tm;
	return localtime_r(&time, &tm) != NULL && tm.tm_hour == 10
		&& tm.tm_min == 46;
}


/*!	In the program this does nothing. In its copy it runs with the runtime
	loader's lock held.
*/
static void __attribute__((constructor))
initialize_library()
{
	if (getenv(LIBRARY_VARIABLE) == NULL)
		return;
	snooze(500000);
	if (!time_zone_works())
		_exit(2);
}


static bool
copy_program(const char* program)
{
	snprintf(sLibrary, sizeof(sLibrary), "/tmp/locale_icu_load_test-%d.so",
		(int)getpid());
	int in = open(program, O_RDONLY);
	int out = open(sLibrary, O_WRONLY | O_CREAT | O_EXCL, 0755);
	if (in < 0 || out < 0)
		return false;
	char buffer[4096];
	ssize_t bytes;
	while ((bytes = read(in, buffer, sizeof(buffer))) > 0) {
		if (write(out, buffer, bytes) != bytes)
			return false;
	}
	close(in);
	close(out);
	return bytes == 0;
}


static void*
load_library(void*)
{
	return dlopen(sLibrary, RTLD_NOW);
}


static bool
test_library_initialization()
{
	setenv(LIBRARY_VARIABLE, "1", 1);
	pthread_t thread;
	if (pthread_create(&thread, NULL, &load_library, NULL) != 0)
		return false;
	snooze(200000);
	if (!time_zone_works())
		return false;
	void* handle = NULL;
	pthread_join(thread, &handle);
	return handle != NULL;
}


static bool
test_dlerror()
{
	if (dlopen("/no/such/library.so", RTLD_NOW) != NULL)
		return false;
	return time_zone_works() && dlerror() != NULL;
}


static bool
test_no_descriptors()
{
	static int fds[65536];
	int count = 0;
	while (count < 65536 && (fds[count] = dup(0)) >= 0)
		count++;
	bool worked = time_zone_works();
	for (int i = 0; i < count; i++)
		close(fds[i]);
	if (worked)
		printf("(ICU was loaded without a file descriptor)\n");
	// it isn't tried again at once
	snooze(1200000);
	return time_zone_works();
}


static bool
test_fork()
{
	pid_t child = fork();
	if (child == 0) {
		alarm(kDeadline);
		_exit(time_zone_works() ? 0 : 1);
	}
	int status;
	return child > 0 && waitpid(child, &status, 0) == child
		&& WIFEXITED(status) && WEXITSTATUS(status) == 0 && time_zone_works();
}


int
main(int argc, char** argv)
{
	static const struct {
		const char*	name;
		bool		(*function)();
	} kTests[] = {
		{ "library initialization", &test_library_initialization },
		{ "dlerror()", &test_dlerror },
		{ "no file descriptors", &test_no_descriptors },
		{ "fork()", &test_fork }
	};

	if (!copy_program(argv[0])) {
		fprintf(stderr, "could not copy \"%s\": %s\n", argv[0],
			strerror(errno));
		return 1;
	}
	setenv("TZ", "Asia/Tokyo", 1);

	int failures = 0;
	for (size_t i = 0; i < sizeof(kTests) / sizeof(kTests[0]); i++) {
		fflush(stdout);
		pid_t child = fork();
		if (child < 0)
			return 1;
		if (child == 0) {
			disable_debugger(1);
			alarm(kDeadline);
			if (setlocale(LC_ALL, "en_US.UTF-8") == NULL)
				_exit(1);
			bool result = kTests[i].function();
			fflush(stdout);
			_exit(result ? 0 : 1);
		}

		int status;
		while (waitpid(child, &status, 0) < 0 && errno == EINTR)
			;
		bool passed = WIFEXITED(status) && WEXITSTATUS(status) == 0;
		printf("%s: %s\n", kTests[i].name, passed ? "ok"
			: WIFSIGNALED(status) && WTERMSIG(status) == SIGALRM
				? "FAILED (it hung)" : "FAILED");
		if (!passed)
			failures++;
	}

	unlink(sLibrary);
	return failures == 0 ? 0 : 1;
}
