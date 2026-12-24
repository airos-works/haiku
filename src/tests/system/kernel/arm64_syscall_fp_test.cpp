/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


/*!	What a system call may do to the FP/SIMD registers on arm64: v8 to v15 keep
	their lower halves, as in any function call, FPCR and FPSR do not change,
	and nothing of the kernel's is left in the others. An interrupt in the
	middle of a program must keep all of them, and a signal handler that runs
	at the end of a system call, or fork(), must not lose any either.

	The functions are called by address, so that the dynamic linker does not come
	in between.

	Usage: arm64_syscall_fp_test [seconds]
*/


#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


#ifdef __aarch64__


struct Registers {
	uint64	v[32][2];
	uint64	fpsr;
	uint64	fpcr;
};

static const uint64 kFPCR = 3UL << 22;
	// round toward zero
static const uint64 kFPSR = 1UL << 27;
	// saturation has occurred

static int sErrors = 0;
static volatile sig_atomic_t sSignals = 0;


#define LOAD_REGISTERS \
	"ldp	q0, q1, [%0, #0]\n"		"ldp	q2, q3, [%0, #32]\n" \
	"ldp	q4, q5, [%0, #64]\n"	"ldp	q6, q7, [%0, #96]\n" \
	"ldp	q8, q9, [%0, #128]\n"	"ldp	q10, q11, [%0, #160]\n" \
	"ldp	q12, q13, [%0, #192]\n"	"ldp	q14, q15, [%0, #224]\n" \
	"ldp	q16, q17, [%0, #256]\n"	"ldp	q18, q19, [%0, #288]\n" \
	"ldp	q20, q21, [%0, #320]\n"	"ldp	q22, q23, [%0, #352]\n" \
	"ldp	q24, q25, [%0, #384]\n"	"ldp	q26, q27, [%0, #416]\n" \
	"ldp	q28, q29, [%0, #448]\n"	"ldp	q30, q31, [%0, #480]\n" \
	"ldr	x9, [%0, #512]\n"		"msr	fpsr, x9\n" \
	"ldr	x9, [%0, #520]\n"		"msr	fpcr, x9\n"

#define STORE_REGISTERS \
	"stp	q0, q1, [%1, #0]\n"		"stp	q2, q3, [%1, #32]\n" \
	"stp	q4, q5, [%1, #64]\n"	"stp	q6, q7, [%1, #96]\n" \
	"stp	q8, q9, [%1, #128]\n"	"stp	q10, q11, [%1, #160]\n" \
	"stp	q12, q13, [%1, #192]\n"	"stp	q14, q15, [%1, #224]\n" \
	"stp	q16, q17, [%1, #256]\n"	"stp	q18, q19, [%1, #288]\n" \
	"stp	q20, q21, [%1, #320]\n"	"stp	q22, q23, [%1, #352]\n" \
	"stp	q24, q25, [%1, #384]\n"	"stp	q26, q27, [%1, #416]\n" \
	"stp	q28, q29, [%1, #448]\n"	"stp	q30, q31, [%1, #480]\n" \
	"mrs	x9, fpsr\n"				"str	x9, [%1, #512]\n" \
	"mrs	x9, fpcr\n"				"str	x9, [%1, #520]\n" \
	"msr	fpcr, xzr\n"

#define CLOBBERS \
	"memory", "cc", "x0", "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", \
	"x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18", \
	"x30", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", \
	"v11", "v12", "v13", "v14", "v15", "v16", "v17", "v18", "v19", "v20", \
	"v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30", "v31"


extern "C" int _kern_is_computer_on();


static void
fill(Registers& registers)
{
	for (int i = 0; i < 32; i++) {
		registers.v[i][0] = 0x1111000000000000UL * (i % 15 + 1) + i;
		registers.v[i][1] = 0xaaaa000000000000UL + i * 0x10001UL;
	}
	registers.fpsr = kFPSR;
	registers.fpcr = kFPCR;
}


static void
fail(const char* where, const char* what, int index, uint64 is, uint64 expected)
{
	if (sErrors++ < 20) {
		printf("  %s: %s%d is %#" B_PRIx64 ", not %#" B_PRIx64 "\n", where,
			what, index, is, expected);
	}
}


/*!	Checks the registers after a function that did a system call. The function
	may have used v0 to v7 and v16 to v31 itself, so what these may contain is
	only checked for the raw call, by the caller.
*/
static void
check_call(const char* where, const Registers& before, const Registers& after)
{
	for (int i = 8; i < 16; i++) {
		if (after.v[i][0] != before.v[i][0])
			fail(where, "d", i, after.v[i][0], before.v[i][0]);
	}
	if (after.fpcr != before.fpcr)
		fail(where, "FPCR", 0, after.fpcr, before.fpcr);
	if (after.fpsr != before.fpsr)
		fail(where, "FPSR", 0, after.fpsr, before.fpsr);
}


static void
test_system_calls()
{
	Registers before;
	Registers after;
	fill(before);

	const Registers* in = &before;
	Registers* out = &after;
	for (int i = 0; i < 10000; i++) {
		memset(&after, 0x55, sizeof(after));
		asm volatile(LOAD_REGISTERS
			"blr	%2\n"
			STORE_REGISTERS
			: "+r" (in), "+r" (out) : "r" (&_kern_is_computer_on) : CLOBBERS);
		check_call("system call", before, after);

		// The stub consists of the svc only: what it leaves in the other
		// registers comes from the kernel. Either they are unchanged or 0.
		for (int k = 0; k < 32; k++) {
			for (int half = k >= 8 && k < 16 ? 1 : 0; half < 2; half++) {
				uint64 value = after.v[k][half];
				if (value != 0 && value != before.v[k][half])
					fail("left by the kernel", "v", k, value, 0);
			}
		}
	}
}


static void
clobber_registers()
{
	Registers other;
	memset(&other, 0xee, sizeof(other));
	other.fpsr = 0;
	other.fpcr = 0;
	const Registers* in = &other;
	asm volatile(LOAD_REGISTERS : "+r" (in) : : CLOBBERS);
}


static void
signal_handler(int)
{
	sSignals = sSignals + 1;
	clobber_registers();
}


/*!	The handler runs before kill() returns. It destroys all registers, what
	was in them has to come back from the signal frame.
*/
static void
test_signal_at_system_call()
{
	Registers before;
	Registers after;
	fill(before);

	const Registers* in = &before;
	Registers* out = &after;
	pid_t self = getpid();
	for (int i = 0; i < 1000; i++) {
		int signals = sSignals;
		asm volatile(LOAD_REGISTERS
			"mov	w0, %w2\n"
			"mov	w1, %w3\n"
			"blr	%4\n"
			STORE_REGISTERS
			: "+r" (in), "+r" (out) : "r" (self), "r" (SIGUSR1), "r" (&kill)
			: CLOBBERS);
		check_call("signal at a system call", before, after);
		if (sSignals != signals + 1)
			fail("signal at a system call", "signals ", i, sSignals, signals);
	}
}


static void
test_fork()
{
	Registers before;
	Registers after;
	fill(before);

	const Registers* in = &before;
	Registers* out = &after;
	for (int i = 0; i < 20; i++) {
		long child;
		asm volatile(LOAD_REGISTERS
			"blr	%3\n"
			"mov	%2, x0\n"
			STORE_REGISTERS
			: "+r" (in), "+r" (out), "=&r" (child) : "r" (&fork) : CLOBBERS);
		check_call((int)child == 0 ? "fork, child" : "fork, parent", before,
			after);
		if ((int)child == 0) {
			fflush(stdout);
			_exit(sErrors == 0 ? 0 : 1);
		}
		int status;
		if ((int)child < 0 || waitpid((int)child, &status, 0) != (int)child
			|| status != 0) {
			fail("fork", "child ", i, child, 0);
			return;
		}
	}
}


/*!	A loop without any call: interrupts, thread switches and signals of a timer
	come at any point of it, and must change nothing.
*/
static void
test_interrupts(bigtime_t duration)
{
	Registers before;
	Registers after;
	fill(before);
	int signals = sSignals;

	struct itimerval timer = {{0, 1000}, {0, 1000}};
	signal(SIGALRM, &signal_handler);
	setitimer(ITIMER_REAL, &timer, NULL);

	const Registers* in = &before;
	Registers* out = &after;
	bigtime_t end = system_time() + duration;
	while (system_time() < end) {
		asm volatile(LOAD_REGISTERS
			"mov	x10, #20000\n"
			"1: subs x10, x10, #1\n"
			"b.ne	1b\n"
			STORE_REGISTERS
			: "+r" (in), "+r" (out) : : CLOBBERS);
		check_call("interrupts", before, after);
		for (int i = 0; i < 32; i++) {
			for (int half = 0; half < 2; half++) {
				if (after.v[i][half] != before.v[i][half]) {
					fail("interrupts", "v", i, after.v[i][half],
						before.v[i][half]);
				}
			}
		}
	}

	memset(&timer, 0, sizeof(timer));
	setitimer(ITIMER_REAL, &timer, NULL);
	printf("interrupts: %d signals\n", (int)sSignals - signals);
	if (sSignals == signals)
		fail("interrupts", "signals ", 0, 0, 1);
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 2;
	signal(SIGUSR1, &signal_handler);

	test_system_calls();
	printf("system calls: %d errors so far\n", sErrors);
	test_signal_at_system_call();
	printf("signals at system calls: %d errors so far\n", sErrors);
	fflush(stdout);
	test_fork();
	printf("fork: %d errors so far\n", sErrors);
	test_interrupts(seconds * 1000000LL);

	printf(sErrors == 0 ? "PASSED\n" : "FAILED\n");
	return sErrors == 0 ? 0 : 1;
}


#else	// !__aarch64__


int
main()
{
	printf("only for arm64, nothing to check here\nPASSED\n");
	return 0;
}


#endif
