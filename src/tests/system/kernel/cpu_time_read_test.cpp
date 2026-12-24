/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


/*!	A thread changes its CPU times twice in each system call, without a lock,
	while others read them. What they read must be consistent: from one look to
	the next, none of the times goes back, and the thread cannot have run longer
	than the time that has passed.

	That needs processors whose clocks agree, so this is measured first.

	Usage: cpu_time_read_test [seconds [readers]]
*/


#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <OS.h>


static const bigtime_t kTolerance = 5;
static const bigtime_t kUserPhase = 1000;
	// Times that do not belong together are off by about this much.

extern "C" status_t _kern_set_thread_affinity(thread_id thread,
	const void* mask, size_t size);

static volatile bool sStop = false;
static thread_id sWorker = -1;
static clockid_t sWorkerClock;
static int32 sErrors = 0;


static void
error(const char* what, bigtime_t before, bigtime_t now)
{
	if (atomic_add(&sErrors, 1) < 10) {
		printf("  %s: %" B_PRIdBIGTIME " us, then %" B_PRIdBIGTIME " us\n",
			what, before, now);
	}
}


static bool
pin_to_cpu(int cpu)
{
	uint32 mask[32] = {};
	mask[cpu / 32] = 1u << (cpu % 32);
	return _kern_set_thread_affinity(find_thread(NULL), mask, sizeof(mask))
		== B_OK;
}


static volatile bigtime_t sAsked __attribute__((aligned(128)));
static volatile bigtime_t sAnswer __attribute__((aligned(128)));
static volatile bool sStopAnswering;


static void*
answer(void* cpu)
{
	pin_to_cpu((int)(addr_t)cpu);
	bigtime_t last = 0;
	while (!sStopAnswering) {
		bigtime_t asked = sAsked;
		if (asked != last) {
			last = asked;
			sAnswer = system_time();
		}
	}
	return NULL;
}


/*!	Returns by how much the clocks of CPU 0 and another one differ at least: the
	time another CPU answers with must be between those before and after it.
*/
static bigtime_t
clock_difference()
{
	system_info info;
	get_system_info(&info);

	bigtime_t largest = 0;
	for (uint32 cpu = 1; cpu < info.cpu_count; cpu++) {
		pin_to_cpu(0);
		sStopAnswering = false;
		sAsked = 0;
		sAnswer = 0;
		pthread_t thread;
		if (pthread_create(&thread, NULL, &answer, (void*)(addr_t)cpu) != 0)
			break;

		const bigtime_t end = system_time() + 50000;
		for (int i = 0; i < 1000 && system_time() < end; i++) {
			bigtime_t previous = sAnswer;
			bigtime_t before = system_time();
			while (before == sAsked)
				before = system_time();
			sAsked = before;
			while (sAnswer == previous && system_time() < end)
				;
			bigtime_t now = sAnswer;
			bigtime_t after = system_time();
			if (now == previous)
				break;
			largest = max_c(largest, max_c(before - now, now - after));
		}

		sStopAnswering = true;
		pthread_join(thread, NULL);
	}
	return largest;
}


static void*
work(void*)
{
	volatile uint32 value = 0;
	while (!sStop) {
		// system calls (which fail at once), a thread switch, and user time
		port_info info;
		for (int i = 0; i < 2000; i++)
			get_port_info(-1, &info);
		snooze(1);
		// (system_time() is not a system call)
		bigtime_t end = system_time() + kUserPhase;
		while (system_time() < end)
			value++;
	}
	return NULL;
}


struct Reader {
	pthread_t	thread;
	int64		looks;
};


static void*
read_times(void* _reader)
{
	Reader* reader = (Reader*)_reader;

	const bigtime_t startTime = system_time();
	thread_info last;
	get_thread_info(sWorker, &last);
	bigtime_t lastClock = 0;
	const bigtime_t startCPUTime = last.user_time + last.kernel_time;

	while (!sStop) {
		thread_info info;
		if (get_thread_info(sWorker, &info) != B_OK)
			break;
		bigtime_t end = system_time();

		// Time that is in the wrong one of the two would show up as well.
		if (info.user_time + kTolerance < last.user_time)
			error("user time went back", last.user_time, info.user_time);
		if (info.kernel_time + kTolerance < last.kernel_time) {
			error("kernel time went back", last.kernel_time,
				info.kernel_time);
		}
		bigtime_t used = info.user_time + info.kernel_time - startCPUTime;
		if (used > end - startTime + kTolerance)
			error("more than the time that passed", end - startTime, used);
		last = info;

		timespec time;
		if (clock_gettime(sWorkerClock, &time) != 0) {
			if (sStop)
				break;
				// the thread has ended
			error("clock_gettime() failed", 0, 0);
			break;
		}
		bigtime_t clock = time.tv_sec * 1000000LL + time.tv_nsec / 1000;
		if (clock + kTolerance < lastClock)
			error("thread clock went back", lastClock, clock);
		lastClock = clock;

		reader->looks++;
	}

	return NULL;
}


int
main(int argc, char** argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 3;
	int readerCount = argc > 2 ? atoi(argv[2]) : 3;
	if (seconds < 1 || readerCount < 1 || readerCount > 64) {
		fprintf(stderr, "usage: %s [seconds [readers]]\n", argv[0]);
		return 1;
	}

	// in a thread of its own, as that stays pinned
	bigtime_t difference = 0;
	pthread_t measure;
	if (pthread_create(&measure, NULL, [](void* result) -> void* {
			*(bigtime_t*)result = clock_difference();
			return NULL;
		}, &difference) != 0) {
		return 1;
	}
	pthread_join(measure, NULL);
	printf("the processors' clocks differ by at least %" B_PRIdBIGTIME " us\n",
		difference);
	if (difference > kTolerance / 2) {
		printf("SKIPPED: that is too much to tell anything\n");
		return 0;
	}

	pthread_t worker;
	if (pthread_create(&worker, NULL, &work, NULL) != 0)
		return 1;
	sWorker = get_pthread_thread_id(worker);
	if (pthread_getcpuclockid(worker, &sWorkerClock) != 0) {
		printf("FAILED: no clock for the thread\n");
		return 1;
	}

	Reader readers[64] = {};
	for (int i = 0; i < readerCount; i++) {
		if (pthread_create(&readers[i].thread, NULL, &read_times, &readers[i])
				!= 0) {
			return 1;
		}
	}

	sleep(seconds);

	thread_info info;
	status_t status = get_thread_info(sWorker, &info);
	sStop = true;

	int64 looks = 0;
	for (int i = 0; i < readerCount; i++) {
		pthread_join(readers[i].thread, NULL);
		looks += readers[i].looks;
	}
	pthread_join(worker, NULL);

	printf("%" B_PRId64 " looks at a thread with %" B_PRIdBIGTIME " us user and "
		"%" B_PRIdBIGTIME " us kernel time, %" B_PRId32 " errors\n", looks,
		info.user_time, info.kernel_time, sErrors);

	if (status != B_OK || sErrors != 0 || looks == 0 || info.user_time == 0
		|| info.kernel_time == 0) {
		printf("FAILED\n");
		return 1;
	}
	printf("PASSED\n");
	return 0;
}
