/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	A name in LD_PRELOAD that cannot be loaded is reported and left out. The
	loader used to keep a NULL image for it and crashed before main().
*/


#include <dlfcn.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kChildStatus = 42;


/*!	Runs this program again with \a preload. A child that crashes is held by
	the debugger, so there is a deadline.
*/
static bool
run(const char* program, const char* preload, bool expectLibrary)
{
	setenv("LD_PRELOAD", preload, 1);
	char* const args[] = { (char*)program,
		(char*)(expectLibrary ? "library" : "no-library"), NULL };
	pid_t child;
	int error = posix_spawn(&child, program, NULL, NULL, args, environ);
	unsetenv("LD_PRELOAD");
	if (error != 0) {
		printf("FAILED: \"%s\": posix_spawn(): %s\n", preload,
			strerror(error));
		return false;
	}

	bigtime_t deadline = system_time() + 10000000;
	int status;
	pid_t result;
	while ((result = waitpid(child, &status, WNOHANG)) == 0
			&& system_time() < deadline) {
		snooze(10000);
	}
	if (result == 0) {
		// (Not waited for: that could take forever, too.)
		kill(child, SIGKILL);
		printf("FAILED: \"%s\": the program did not end\n", preload);
		return false;
	}
	if (result != child || !WIFEXITED(status)
		|| WEXITSTATUS(status) != kChildStatus) {
		printf("FAILED: \"%s\": status %#x\n", preload, status);
		return false;
	}

	printf("ok: \"%s\"\n", preload);
	return true;
}


int
main(int argc, char** argv)
{
	if (argc > 1) {
		// the child: is the library that could be loaded there?
		bool loaded = dlopen("libbsd.so", RTLD_NOLOAD | RTLD_NOW) != NULL;
		return loaded == (strcmp(argv[1], "library") == 0) ? kChildStatus : 1;
	}

	bool ok = run(argv[0], "", false);
	ok &= run(argv[0], "/no/such/library.so", false);
	ok &= run(argv[0], "libbsd.so", true);
	ok &= run(argv[0], "/no/such/library.so libbsd.so", true);
	ok &= run(argv[0], "libbsd.so /no/such/library.so /nor/this.so", true);
	return ok ? 0 : 1;
}
