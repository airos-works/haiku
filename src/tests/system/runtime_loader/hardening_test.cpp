/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	hardening_test: the protections a program gets from the runtime loader,
	the kernel and libroot (airos-works/summit#458).

	- RELRO: the PT_GNU_RELRO pages of the program and of libroot are
	  read-only once they are relocated, a write there kills the team with
	  SIGSEGV, for both lazy and eager binding. The program is linked
	  with -z relro and -z lazy and runs itself again with LD_BIND_LAZY=1
	  and LD_BIND_NOW=1.
	- Stacks: the main thread's stack and those of a pthread and of a
	  spawn_thread() thread are not executable, and the program and libroot
	  are marked so (PT_GNU_STACK without PF_X).
	- _FORTIFY_SOURCE: calls that fit work, calls that overflow a buffer of
	  a size known at compile time or at run time end the program with
	  SIGABRT (hardening_test_fortify.cpp is built with _FORTIFY_SOURCE=3).

	Every case that should crash runs in a child of its own with the debugger
	disabled. Prints PASS or FAIL per check, exits 0 when all passed.
*/


#ifndef _DEFAULT_SOURCE
#	define _DEFAULT_SOURCE
#endif

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/link_elf.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>
#include <image.h>

#include <memory_private.h>

#include "hardening_test.h"


extern char** environ;

static int sFailures = 0;

static const char* const kRelroTable[] = { "relocated", "read-only" };
	// .data.rel.ro: in the RELRO range of the program


static void
check(bool condition, const char* what)
{
	printf("%s: %s\n", condition ? "PASS" : "FAIL", what);
	fflush(stdout);
	if (!condition)
		sFailures++;
}


struct relro_image {
	const char*	name;
	addr_t		start;
	addr_t		end;
	bool		hasRelro;
	bool		hasStack;
	bool		stackExecutable;
};


struct relro_search {
	addr_t			address;
		// an address in the image wanted; 0: libroot
	relro_image*	image;
	bool			found;
};


static bool
image_contains(struct dl_phdr_info* info, addr_t address)
{
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const Elf_Phdr& header = info->dlpi_phdr[i];
		if (header.p_type != PT_LOAD)
			continue;
		addr_t start = info->dlpi_addr + header.p_vaddr;
		if (address >= start && address < start + header.p_memsz)
			return true;
	}
	return false;
}


static int
find_image(struct dl_phdr_info* info, size_t size, void* _search)
{
	relro_search* search = (relro_search*)_search;
	if (search->address != 0) {
		if (!image_contains(info, search->address))
			return 0;
	} else if (info->dlpi_name == NULL
		|| strstr(info->dlpi_name, "libroot.so") == NULL) {
		return 0;
	}

	relro_image* image = search->image;
	image->name = info->dlpi_name;
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const Elf_Phdr& header = info->dlpi_phdr[i];
		if (header.p_type == PT_RELRO) {
			addr_t start = info->dlpi_addr + header.p_vaddr;
			image->start = start & ~(addr_t)(B_PAGE_SIZE - 1);
			image->end = (start + header.p_memsz)
				& ~(addr_t)(B_PAGE_SIZE - 1);
			image->hasRelro = true;
		} else if (header.p_type == PT_STACK) {
			image->hasStack = true;
			image->stackExecutable = (header.p_flags & PF_EXECUTE) != 0;
		}
	}
	search->found = true;
	return 1;
}


static bool
get_image(addr_t address, relro_image& image)
{
	memset(&image, 0, sizeof(image));
	relro_search search = { address, &image, false };
	dl_iterate_phdr(&find_image, &search);
	return search.found;
}


static bool
is_read_only(addr_t address)
{
	uint32 protection = 0, lock = 0;
	if (get_memory_properties(getpid(), (void*)address, &protection, &lock)
			!= B_OK) {
		return false;
	}
	return (protection & B_READ_AREA) != 0
		&& (protection & B_WRITE_AREA) == 0;
}


static bool
is_executable(const void* address)
{
	uint32 protection = 0, lock = 0;
	if (get_memory_properties(getpid(), address, &protection, &lock)
			!= B_OK) {
		return true;
	}
	area_info info;
	if (get_area_info(area_for((void*)address), &info) != B_OK)
		return true;
	return (protection & B_EXECUTE_AREA) != 0
		|| (info.protection & B_EXECUTE_AREA) != 0;
}


static void
check_relro(const char* label)
{
	char what[256];

	relro_image program;
	bool found = get_image((addr_t)&kRelroTable, program);
	snprintf(what, sizeof(what), "%s: the program has a RELRO range of "
		"whole pages", label);
	check(found && program.hasRelro && program.end > program.start, what);
	if (found && program.hasRelro && program.end > program.start) {
		bool readOnly = true;
		for (addr_t page = program.start; page < program.end;
				page += B_PAGE_SIZE) {
			readOnly &= is_read_only(page);
		}
		snprintf(what, sizeof(what), "%s: the program's RELRO pages "
			"%#" B_PRIxADDR "-%#" B_PRIxADDR " are read-only", label,
			program.start, program.end);
		check(readOnly, what);
	}
	snprintf(what, sizeof(what), "%s: relocated read-only data is right "
		"(%s)", label, kRelroTable[1]);
	check(strcmp(kRelroTable[0], "relocated") == 0, what);

	relro_image libroot;
	found = get_image(0, libroot);
	snprintf(what, sizeof(what), "%s: libroot has a RELRO range", label);
	check(found && libroot.hasRelro && libroot.end > libroot.start, what);
	if (found && libroot.hasRelro && libroot.end > libroot.start) {
		bool readOnly = true;
		for (addr_t page = libroot.start; page < libroot.end;
				page += B_PAGE_SIZE) {
			readOnly &= is_read_only(page);
		}
		snprintf(what, sizeof(what), "%s: libroot's RELRO pages are "
			"read-only", label);
		check(readOnly, what);
	}
}


// #pragma mark - children


enum {
	kChildOK = 0,
	kChildWrote = 3,
	kChildSetupFailed = 5
};


static int
child_write_relro()
{
	relro_image program;
	if (!get_image((addr_t)&kRelroTable, program) || !program.hasRelro
		|| program.end <= program.start) {
		return kChildSetupFailed;
	}

	volatile char* page = (volatile char*)program.start;
	*page = *page;
	return kChildWrote;
}


static int
child_write_libroot_relro()
{
	relro_image libroot;
	if (!get_image(0, libroot) || !libroot.hasRelro
		|| libroot.end <= libroot.start) {
		return kChildSetupFailed;
	}

	volatile char* page = (volatile char*)libroot.start;
	*page = *page;
	return kChildWrote;
}


enum {
	kExpectExit0 = 0,
	kExpectAbort = -1
		// abort(): debugger() returns with the debugger disabled, then
		// SIGABRT or exit(EXIT_FAILURE) end the team
};


static bool
run_child(const char* what, int (*function)(), int expectedSignal)
{
	pid_t child = fork();
	if (child < 0) {
		printf("FAIL: %s: fork: %s\n", what, strerror(errno));
		sFailures++;
		return false;
	}
	if (child == 0) {
		disable_debugger(1);
		_exit(function());
	}

	int status = 0;
	bigtime_t end = system_time() + 20000000;
	while (true) {
		pid_t result = waitpid(child, &status, WNOHANG);
		if (result == child)
			break;
		if ((result < 0 && errno != EINTR) || system_time() > end) {
			kill(child, SIGKILL);
			waitpid(child, &status, 0);
			check(false, what);
			return false;
		}
		snooze(5000);
	}

	char text[256];
	bool passed;
	if (WIFSIGNALED(status)) {
		snprintf(text, sizeof(text), "%s (signal %d)", what,
			WTERMSIG(status));
		passed = WTERMSIG(status) == expectedSignal
			|| (expectedSignal == kExpectAbort && WTERMSIG(status) == SIGABRT);
	} else {
		snprintf(text, sizeof(text), "%s (exit %d)", what,
			WEXITSTATUS(status));
		passed = expectedSignal == kExpectExit0
			? WEXITSTATUS(status) == 0
			: expectedSignal == kExpectAbort
				&& WEXITSTATUS(status) == EXIT_FAILURE;
	}
	check(passed, text);
	return passed;
}


// #pragma mark - stacks


static void*
pthread_stack_check(void*)
{
	int local = 0;
	return (void*)(addr_t)!is_executable(&local);
}


static status_t
haiku_thread_stack_check(void*)
{
	int local = 0;
	return is_executable(&local) ? B_ERROR : B_OK;
}


static void
check_stacks()
{
	int local = 0;
	check(!is_executable(&local), "the main thread's stack is not "
		"executable");

	pthread_t thread;
	void* result = NULL;
	bool ok = pthread_create(&thread, NULL, &pthread_stack_check, NULL) == 0
		&& pthread_join(thread, &result) == 0 && result != NULL;
	check(ok, "a pthread's stack is not executable");

	thread_id haikuThread = spawn_thread(&haiku_thread_stack_check,
		"hardening stack", B_NORMAL_PRIORITY, NULL);
	status_t threadResult = B_ERROR;
	ok = haikuThread >= 0 && resume_thread(haikuThread) == B_OK
		&& wait_for_thread(haikuThread, &threadResult) == B_OK
		&& threadResult == B_OK;
	check(ok, "a spawn_thread() thread's stack is not executable");

	relro_image program, libroot;
	ok = get_image((addr_t)&kRelroTable, program) && program.hasStack
		&& !program.stackExecutable;
	check(ok, "the program is marked: PT_GNU_STACK without PF_X");
	ok = get_image(0, libroot) && libroot.hasStack
		&& !libroot.stackExecutable;
	check(ok, "libroot is marked: PT_GNU_STACK without PF_X");
}


// #pragma mark - FORTIFY


static int sFortifyCase;

static int
child_fortify()
{
	return fortify_overflow(sFortifyCase, 64);
}


static void
check_fortify()
{
	check(fortify_level() >= 2, "hardening_test_fortify.cpp is fortified");
	check(fortify_fits() == 0, "_FORTIFY_SOURCE: calls that fit work");

	static const char* const kCases[] = {
		"memcpy() into a fixed array",
		"strcpy() into a struct member",
		"snprintf() with a size larger than the buffer",
		"memset() of a run time sized allocation",
		"read() past a fixed array",
		"strcat() past a fixed array",
	};
	for (int i = 0; i < (int)(sizeof(kCases) / sizeof(kCases[0])); i++) {
		char what[256];
		snprintf(what, sizeof(what), "_FORTIFY_SOURCE: %s aborts",
			kCases[i]);
		sFortifyCase = i;
		run_child(what, &child_fortify, kExpectAbort);
	}
}


// #pragma mark -


static int
run_with_binding(const char* self, bool lazy)
{
	const char* arguments[] = { self, lazy ? "lazy" : "now", NULL };

	int count = 0;
	while (environ[count] != NULL)
		count++;
	const char** environment = (const char**)malloc(sizeof(char*)
		* (count + 2));
	if (environment == NULL)
		return -1;
	int index = 0;
	for (int i = 0; i < count; i++) {
		if (strncmp(environ[i], "LD_BIND_", 8) != 0)
			environment[index++] = environ[i];
	}
	environment[index++] = lazy ? "LD_BIND_LAZY=1" : "LD_BIND_NOW=1";
	environment[index] = NULL;

	pid_t child;
	int error = posix_spawn(&child, self, NULL, NULL, (char* const*)arguments,
		(char* const*)environment);
	free(environment);
	if (error != 0)
		return -1;

	int status = 0;
	bigtime_t end = system_time() + 30000000;
	while (true) {
		pid_t result = waitpid(child, &status, WNOHANG);
		if (result == child)
			break;
		if ((result < 0 && errno != EINTR) || system_time() > end) {
			kill(child, SIGKILL);
			waitpid(child, &status, 0);
			return -1;
		}
		snooze(5000);
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}


int
main(int argc, char** argv)
{
	if (argc > 1 && strcmp(argv[1], "lazy") == 0) {
		// bound lazily: the RELRO range must be read-only all the same, and
		// the calls through the PLT (all of the above) must work
		check_relro("lazy");
		run_child("lazy: a write to the program's RELRO range faults",
			&child_write_relro, SIGSEGV);
		check(fortify_fits() == 0, "lazy: calls through the PLT work");
		return sFailures == 0 ? 0 : 1;
	}

	if (argc > 1 && strcmp(argv[1], "now") == 0) {
		check_relro("now");
		run_child("now: a write to the program's RELRO range faults",
			&child_write_relro, SIGSEGV);
		return sFailures == 0 ? 0 : 1;
	}

	check_relro("default");
	run_child("a write to the program's RELRO range faults",
		&child_write_relro, SIGSEGV);
	run_child("a write to libroot's RELRO range faults",
		&child_write_libroot_relro, SIGSEGV);

	// fork() keeps the protections
	run_child("after fork(), the RELRO range is still read-only",
		[]() -> int {
			relro_image program;
			if (!get_image((addr_t)&kRelroTable, program)
				|| program.end <= program.start) {
				return kChildSetupFailed;
			}
			return is_read_only(program.start) ? kChildOK : kChildWrote;
		}, kExpectExit0);

	check_stacks();
	check_fortify();

	int eager = run_with_binding(argv[0], false);
	check(eager == 0, "the program bound eagerly (LD_BIND_NOW=1) passed");
	int lazy = run_with_binding(argv[0], true);
	check(lazy == 0, "the program bound lazily (LD_BIND_LAZY=1) passed");

	printf("hardening_test: %s (%d failed)\n",
		sFailures == 0 ? "PASS" : "FAIL", sFailures);
	return sFailures == 0 ? 0 : 1;
}
