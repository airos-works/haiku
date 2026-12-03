/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Puts the machine to sleep (suspend to idle) until something wakes it:
	what the Deskbar's "Sleep" does. The power daemon does it (the display
	off, the wired network down); -k asks the kernel directly, for testing.
*/


#include <errno.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <Message.h>
#include <Messenger.h>
#include <OS.h>

#include <PowerDaemon.h>

#if defined(__aarch64__)
#	include <arch/arm64/arch_suspend.h>
#endif


extern "C" status_t _kern_generic_syscall(const char* subsystem,
	uint32 function, void* buffer, size_t bufferSize);


static void
usage(const char* program)
{
	fprintf(stderr, "usage: %s [-q] [-t <seconds> | -u <time>]\n"
		"       %s -k [-t <seconds> | -u <time>] [-f <flags>] [-K <ms>] "
			"[-v]\n"
		"       %s --trace\n"
		"Puts the machine to sleep until something wakes it (the power "
			"button).\n"
		"  -q            only say whether this machine can sleep on request\n"
		"  -t <seconds>  wake up after so many seconds at the latest\n"
		"  -u <time>     wake up at this time at the latest: HH:MM[:SS] "
			"(local,\n"
		"                the next one), +<seconds>, or seconds since 1970\n"
		"  -k            ask the kernel directly (no display off, no network "
			"down)\n"
		"  -f <flags>    the kernel's flags (arch_suspend.h), with -k\n"
		"  -K <ms>       with -k: test the platform's wake interrupt so many "
			"ms in\n"
		"  -v            with -k: print the kernel's trace afterwards\n"
		"  --trace       print the kernel's trace of the last sleep\n",
		program, program, program);
	exit(1);
}


static void
print_trace()
{
#if defined(__aarch64__)
	size_t size = 16384;
	char* trace = (char*)malloc(size);
	if (trace == NULL)
		return;
	status_t status = _kern_generic_syscall(ARM64_SUSPEND_SYSCALLS,
		ARM64_SUSPEND_GET_TRACE, trace, size);
	if (status == B_OK)
		fputs(trace, stdout);
	else
		fprintf(stderr, "no trace: %s\n", strerror(status));
	free(trace);
#else
	fprintf(stderr, "no trace on this architecture\n");
#endif
}


/*!	The seconds from now until \a when: "HH:MM[:SS]" (local time, today or
	tomorrow), "+<seconds>" or a Unix time. 0 if it cannot be read or is not
	in the future. (The sleep's timeout counts on the CPU's timer, which runs
	on in a sleep: there is no alarm of a clock chip to set.)
*/
static uint32
seconds_until(const char* when)
{
	time_t now = time(NULL);
	if (when[0] == '+')
		return strtoul(when + 1, NULL, 10);

	unsigned hour, minute, second = 0;
	if (strchr(when, ':') != NULL) {
		int fields = sscanf(when, "%u:%u:%u", &hour, &minute, &second);
		if (fields < 2 || hour > 23 || minute > 59 || second > 59)
			return 0;
		struct tm local;
		localtime_r(&now, &local);
		local.tm_hour = hour;
		local.tm_min = minute;
		local.tm_sec = second;
		local.tm_isdst = -1;
		time_t at = mktime(&local);
		if (at <= now)
			at += 24 * 60 * 60;
		return (uint32)(at - now);
	}

	char* end;
	unsigned long long at = strtoull(when, &end, 10);
	if (*end != '\0' || (time_t)at <= now)
		return 0;
	return (uint32)((time_t)at - now);
}


static int
sleep_in_kernel(uint32 seconds, uint32 flags, int32 kickMs, bool verbose)
{
#if defined(__aarch64__)
	arm64_suspend_s2idle_args args = {};
	args.flags = flags;
	args.timeout_ms = seconds * 1000;
	if (kickMs >= 0) {
		args.flags |= ARM64_SUSPEND_TEST_PLATFORM_KICK;
		args.test_kick_ms = kickMs;
	}
	status_t status = _kern_generic_syscall(ARM64_SUSPEND_SYSCALLS,
		ARM64_SUSPEND_ENTER_S2IDLE, &args, sizeof(args));
	if (status != B_OK) {
		fprintf(stderr, "cannot sleep: %s\n", strerror(status));
		return 1;
	}
	printf("slept %" B_PRIu64 ".%03" B_PRIu64 " s, woken by %s\n",
		args.slept_us / 1000000, args.slept_us / 1000 % 1000,
		args.wake_reason == ARM64_S2IDLE_WAKE_TIMEOUT
			? "the timeout" : args.wake_source);
	printf("going to sleep %" B_PRIu64 " ms, waking up %" B_PRIu64 " ms; %"
		B_PRIu32 " wake-ups of the boot CPU, %" B_PRIu32 " looks at the wake "
		"sources\n", args.entry_us / 1000, args.exit_us / 1000,
		args.idle_rounds, args.wake_polls);
	if (args.power_samples > 0) {
		printf("power in the sleep: %" B_PRId32 " mW on average, %" B_PRId32
			" to %" B_PRId32 " (%" B_PRIu32 " readings)\n",
			args.power_mw_average, args.power_mw_min, args.power_mw_max,
			args.power_samples);
	}
	if (verbose)
		print_trace();
	return 0;
#else
	fprintf(stderr, "-k: not on this architecture\n");
	return 1;
#endif
}


int
main(int argc, char** argv)
{
	bool query = false;
	bool kernel = false;
	bool verbose = false;
	uint32 seconds = 0;
	uint32 flags = 0;
	int32 kickMs = -1;

	static struct option kLongOptions[] = {
		{ "trace", no_argument, NULL, 'T' },
		{ "until", required_argument, NULL, 'u' },
		{ "help", no_argument, NULL, 'h' },
		{ NULL, 0, NULL, 0 }
	};
	int c;
	while ((c = getopt_long(argc, argv, "qkvt:u:f:K:h", kLongOptions, NULL))
			!= -1) {
		switch (c) {
			case 'q':
				query = true;
				break;
			case 'k':
				kernel = true;
				break;
			case 'v':
				verbose = true;
				break;
			case 't':
				seconds = strtoul(optarg, NULL, 0);
				break;
			case 'u':
				seconds = seconds_until(optarg);
				if (seconds == 0) {
					fprintf(stderr, "%s: not a time to come\n", optarg);
					return 1;
				}
				printf("waking up in %" B_PRIu32 " s at the latest\n",
					seconds);
				break;
			case 'f':
				flags = strtoul(optarg, NULL, 0);
				break;
			case 'K':
				kickMs = strtol(optarg, NULL, 0);
				break;
			case 'T':
				print_trace();
				return 0;
			default:
				usage(argv[0]);
		}
	}
	if (optind != argc)
		usage(argv[0]);

	if (kernel)
		return sleep_in_kernel(seconds, flags, kickMs, verbose);

	BMessenger daemon(POWER_DAEMON_SIGNATURE);
	if (!daemon.IsValid()) {
		fprintf(stderr, "the power daemon is not running\n");
		return 1;
	}

	BMessage reply;
	if (query) {
		BMessage request(BPrivate::POWER_DAEMON_CAN_SLEEP);
		status_t status = daemon.SendMessage(&request, &reply);
		if (status != B_OK) {
			fprintf(stderr, "no answer from the power daemon: %s\n",
				strerror(status));
			return 1;
		}
		bool canSleep = reply.GetBool("can sleep", false);
		printf("this machine %s sleep on request\n",
			canSleep ? "can" : "cannot");
		return canSleep ? 0 : 1;
	}

	BMessage request(BPrivate::POWER_DAEMON_SLEEP);
	if (seconds > 0)
		request.AddInt32("timeout", seconds);
	status_t status = daemon.SendMessage(&request, &reply);
	if (status == B_OK)
		status = reply.GetInt32("status", B_ERROR);
	if (status != B_OK) {
		fprintf(stderr, "cannot sleep: %s\n", strerror(status));
		return 1;
	}

	bigtime_t slept = reply.GetInt64("slept", 0);
	printf("slept %" B_PRId64 ".%03" B_PRId64 " s, woken by %s; going to "
		"sleep %" B_PRId64 " ms, waking up %" B_PRId64 " ms\n",
		slept / 1000000, slept / 1000 % 1000,
		reply.GetString("woken by", "?"), reply.GetInt64("entry", 0) / 1000,
		reply.GetInt64("exit", 0) / 1000);
	int32 power = reply.GetInt32("power", -1);
	if (power >= 0)
		printf("power in the sleep: %" B_PRId32 " mW on average\n", power);
	return 0;
}
