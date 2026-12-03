/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/* LD_PRELOAD=segvtrace.so: on a crash, the pc, lr and frame chain as image + offset (no Debugger on arm64) */
#include <image.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <OS.h>

static void
print_address(const char* what, unsigned long address)
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(0, &cookie, &info) == B_OK) {
		unsigned long start = (unsigned long)info.text;
		if (address >= start && address < start + info.text_size) {
			fprintf(stderr, "  %s %#lx: %s + %#lx\n", what, address, info.name, address - start);
			return;
		}
	}
	fprintf(stderr, "  %s %#lx\n", what, address);
}

static void
crash_handler(int sig, siginfo_t* info, void* _context)
{
	ucontext_t* context = (ucontext_t*)_context;
	fprintf(stderr, "segvtrace: signal %d at address %p, thread %d\n", sig, info->si_addr,
		(int)find_thread(NULL));
	print_address("pc", context->uc_mcontext.elr);
	print_address("lr", context->uc_mcontext.lr);
	unsigned long* frame = (unsigned long*)context->uc_mcontext.x[29];
	for (int i = 0; i < 32 && frame != NULL && ((unsigned long)frame & 7) == 0; i++) {
		print_address("frame", frame[1]);
		frame = (unsigned long*)frame[0];
	}
	_exit(128 + sig);
}

__attribute__((constructor)) static void
install(void)
{
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_sigaction = crash_handler;
	action.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &action, NULL);
	sigaction(SIGBUS, &action, NULL);
	sigaction(SIGILL, &action, NULL);
	sigaction(SIGABRT, &action, NULL);
	sigaction(SIGFPE, &action, NULL);
}
