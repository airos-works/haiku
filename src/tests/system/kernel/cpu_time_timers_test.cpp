/*
 * Copyright 2026, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	cpu_time_timers_test: timers on CPU time go on when the threads they
	measure have been waiting in between, and when they are set for a thread
	or team that is running on another processor.

	- ITIMER_VIRTUAL and ITIMER_PROF of a process that works and sleeps in
	  turn, once and periodically;
	- a timer on the CPU time of a thread that works and sleeps in turn;
	- a timer on the CPU time of the process, where two threads work;
	- a timer set for the CPU time of another thread that keeps running;
	- two timers on the CPU time of a process with several threads;
	- none of them fires early, and none when it has been disarmed;
	- processes that end while several short periodic timers of theirs fire.

	usage: cpu_time_timers_test
*/


#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <OS.h>


static int sFailures;
static volatile sig_atomic_t sSignals;
static volatile bool sStop;


static void
check(bool ok, const char* format, long value)
{
	printf("%s: ", ok ? "ok" : "FAIL");
	printf(format, value);
	printf("\n");
	if (!ok)
		sFailures++;
}


static void
count_signal(int)
{
	sSignals = sSignals + 1;
}


static long
clock_ms(clockid_t clock)
{
	timespec now;
	clock_gettime(clock, &now);
	return now.tv_sec * 1000 + now.tv_nsec / 1000000;
}


/*!	Works and sleeps in turn, 5 ms each, until \a cpuTime ms of \a clock have
	been used, \a signals signals have come (if not 0), or 20 s have passed.
	Returns the CPU time used.
*/
static long
work_and_sleep(clockid_t clock, long cpuTime, int signals)
{
	const long start = clock_ms(clock);
	const bigtime_t deadline = system_time() + 20000000;
	long used = 0;
	while (used < cpuTime && (signals == 0 || sSignals < signals)
		&& system_time() < deadline) {
		const long slice = clock_ms(CLOCK_THREAD_CPUTIME_ID);
		volatile unsigned x = 0;
		while (clock_ms(CLOCK_THREAD_CPUTIME_ID) - slice < 5) {
			for (int i = 0; i < 20000; i++)
				x = x + 1;
		}
		snooze(5000);
		used = clock_ms(clock) - start;
	}
	return used;
}


static void*
busy_thread(void*)
{
	volatile unsigned x = 0;
	while (!sStop)
		x = x + 1;
	return NULL;
}


static void
test_itimer(int which, const char* name)
{
	printf("%s\n", name);

	itimerval value;
	memset(&value, 0, sizeof(value));
	value.it_value.tv_usec = 100000;
	sSignals = 0;
	setitimer(which, &value, NULL);
	long used = work_and_sleep(CLOCK_PROCESS_CPUTIME_ID, 1000, 1);
	check(sSignals == 1, "  fires once (%ld times)", sSignals);
	check(used >= 95 && used < 400,
		"  for 100 ms, after %ld ms of CPU time", used);
	work_and_sleep(CLOCK_PROCESS_CPUTIME_ID, 200, 0);
	check(sSignals == 1, "  and not again (%ld times)", sSignals);

	value.it_interval.tv_usec = 50000;
	value.it_value.tv_usec = 50000;
	sSignals = 0;
	setitimer(which, &value, NULL);
	used = work_and_sleep(CLOCK_PROCESS_CPUTIME_ID, 1500, 6);
	check(sSignals >= 6, "  every 50 ms: fires at least 6 times (%ld)",
		sSignals);
	check(used >= 290 && used < 900, "  within %ld ms of CPU time", used);

	memset(&value, 0, sizeof(value));
	setitimer(which, &value, NULL);
	sSignals = 0;
	work_and_sleep(CLOCK_PROCESS_CPUTIME_ID, 200, 0);
	check(sSignals == 0, "  disarmed it is silent (%ld times)", sSignals);
}


static bool
set_timer(timer_t timer, long milliseconds)
{
	itimerspec value;
	memset(&value, 0, sizeof(value));
	value.it_value.tv_nsec = milliseconds * 1000000;
	return timer_settime(timer, 0, &value, NULL) == 0;
}


static bool
create_timer(clockid_t clock, timer_t* timer)
{
	sigevent event;
	memset(&event, 0, sizeof(event));
	event.sigev_notify = SIGEV_SIGNAL;
	event.sigev_signo = SIGUSR1;
	if (timer_create(clock, &event, timer) == 0)
		return true;

	printf("FAIL:   timer_create(): %s\n", strerror(errno));
	sFailures++;
	return false;
}


static void
test_thread_timer()
{
	printf("CLOCK_THREAD_CPUTIME_ID, the thread waits in between\n");
	timer_t timer;
	if (!create_timer(CLOCK_THREAD_CPUTIME_ID, &timer))
		return;

	sSignals = 0;
	set_timer(timer, 100);
	long used = work_and_sleep(CLOCK_THREAD_CPUTIME_ID, 1000, 1);
	check(sSignals == 1, "  fires once (%ld times)", sSignals);
	check(used >= 95 && used < 400,
		"  for 100 ms, after %ld ms of CPU time", used);
	timer_delete(timer);
}


static void
test_process_timer()
{
	printf("CLOCK_PROCESS_CPUTIME_ID, another thread works too\n");
	timer_t timer;
	if (!create_timer(CLOCK_PROCESS_CPUTIME_ID, &timer))
		return;

	sStop = false;
	pthread_t thread;
	pthread_create(&thread, NULL, &busy_thread, NULL);

	sSignals = 0;
	set_timer(timer, 200);
	long used = work_and_sleep(CLOCK_PROCESS_CPUTIME_ID, 3000, 1);
	sStop = true;
	pthread_join(thread, NULL);
	check(sSignals == 1, "  fires once (%ld times)", sSignals);
	check(used >= 190 && used < 1000,
		"  for 200 ms, after %ld ms of CPU time", used);
	timer_delete(timer);
}


/*!	A timer on the CPU time of the thread that creates it, which then works
	on; the main thread arms it.
*/
static timer_t sOtherTimer;
static volatile bool sOtherReady;


static void*
other_thread(void*)
{
	if (!create_timer(CLOCK_THREAD_CPUTIME_ID, &sOtherTimer))
		return NULL;
	sOtherReady = true;
	return busy_thread(NULL);
}


static void
test_other_thread()
{
	printf("CPU time of another thread that keeps running\n");
	sStop = false;
	sOtherReady = false;
	pthread_t thread;
	pthread_create(&thread, NULL, &other_thread, NULL);
	snooze(100000);

	clockid_t clock;
	if (!sOtherReady || pthread_getcpuclockid(thread, &clock) != 0) {
		printf("FAIL:   no timer or no clock\n");
		sFailures++;
	} else {
		for (int round = 0; round < 3; round++) {
			sSignals = 0;
			const long start = clock_ms(clock);
			set_timer(sOtherTimer, 50);
			// snooze() returns when the signal comes
			for (int i = 0; i < 500 && sSignals == 0; i++)
				snooze(10000);
			const long used = clock_ms(clock) - start;
			check(sSignals == 1, "  fires once (%ld times)", sSignals);
			check(used >= 45 && used < 1000,
				"  for 50 ms, after %ld ms of its CPU time", used);
		}
	}

	sStop = true;
	pthread_join(thread, NULL);
}


/*!	Several timers of one process whose threads switch all the time. (With two
	of them the kernel went around in circles, interrupts disabled, at the
	first switch while another thread of the process was running.)
*/
static void
test_two_process_timers()
{
	printf("two timers on the CPU time of the process, three threads\n");
	timer_t timers[2];
	if (!create_timer(CLOCK_PROCESS_CPUTIME_ID, &timers[0])
		|| !create_timer(CLOCK_PROCESS_CPUTIME_ID, &timers[1])) {
		return;
	}

	sStop = false;
	pthread_t threads[2];
	for (int i = 0; i < 2; i++)
		pthread_create(&threads[i], NULL, &busy_thread, NULL);

	sSignals = 0;
	set_timer(timers[0], 150);
	set_timer(timers[1], 300);
	long used = work_and_sleep(CLOCK_PROCESS_CPUTIME_ID, 3000, 2);
	sStop = true;
	for (int i = 0; i < 2; i++)
		pthread_join(threads[i], NULL);
	check(sSignals == 2, "  both fire (%ld)", sSignals);
	check(used >= 290 && used < 1000,
		"  for 300 ms, after %ld ms of CPU time", used);
	timer_delete(timers[0]);
	timer_delete(timers[1]);
}


static void*
work_for(void* data)
{
	const bigtime_t end = system_time() + (addr_t)data;
	while (system_time() < end)
		;
	return NULL;
}


/*!	A process with five periodic timers on CPU time and four threads, that ends
	while they fire.
*/
static void
short_lived_process(unsigned seed)
{
	itimerval value;
	memset(&value, 0, sizeof(value));
	value.it_value.tv_usec = 1000 + seed % 3000;
	value.it_interval.tv_usec = 500;
	setitimer(ITIMER_PROF, &value, NULL);
	setitimer(ITIMER_VIRTUAL, &value, NULL);

	for (int i = 0; i < 3; i++) {
		timer_t timer;
		if (!create_timer(i == 0
				? CLOCK_THREAD_CPUTIME_ID : CLOCK_PROCESS_CPUTIME_ID, &timer)) {
			_exit(1);
		}
		itimerspec spec;
		memset(&spec, 0, sizeof(spec));
		spec.it_value.tv_nsec = 700000 * (i + 1);
		spec.it_interval.tv_nsec = 300000;
		timer_settime(timer, 0, &spec, NULL);
	}

	pthread_t threads[4];
	for (int i = 0; i < 4; i++) {
		pthread_create(&threads[i], NULL, &work_for,
			(void*)(addr_t)(1000 + (seed >> i) % 8000));
	}
	work_for((void*)(addr_t)(seed % 6000));
	if (seed % 2 == 0) {
		for (int i = 0; i < 4; i++)
			pthread_join(threads[i], NULL);
	}
	_exit(0);
}


/*!	Used to stop the machine within a minute: a processor that cancelled a
	timer could wait for the next one's hook as well, which waited for it; and
	the signal of a timer could be queued twice.
*/
static void
test_short_lived_processes()
{
	printf("processes that end while their timers fire, 5 s\n");
	static const int kProcesses = 8;
	pid_t processes[kProcesses] = {};
	const bigtime_t end = system_time() + 5000000;
	long count = 0;
	long failed = 0;
	while (system_time() < end) {
		for (int i = 0; i < kProcesses; i++) {
			processes[i] = fork();
			if (processes[i] == 0)
				short_lived_process(rand() + i);
		}
		for (int i = 0; i < kProcesses; i++) {
			if (processes[i] < 0)
				continue;
			if (rand() % 5 == 0)
				kill(processes[i], SIGKILL);

			// (snooze() returns early when a signal comes)
			const bigtime_t deadline = system_time() + 20000000;
			int status = 0;
			pid_t result;
			while ((result = waitpid(processes[i], &status, WNOHANG)) == 0
				&& system_time() < deadline) {
				snooze(200);
			}
			if (result != processes[i] || (WIFEXITED(status)
					&& WEXITSTATUS(status) != 0)
				|| (WIFSIGNALED(status) && WTERMSIG(status) != SIGKILL)) {
				failed++;
			}
			count++;
		}
	}
	check(count > 0 && failed == 0, "  all ended as they should (%ld not)",
		failed);
	printf("  %ld processes\n", count);
}


int
main()
{
	alarm(120);

	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = &count_signal;
	sigaction(SIGVTALRM, &action, NULL);
	sigaction(SIGPROF, &action, NULL);
	sigaction(SIGUSR1, &action, NULL);

	test_itimer(ITIMER_VIRTUAL, "ITIMER_VIRTUAL");
	test_itimer(ITIMER_PROF, "ITIMER_PROF");
	test_thread_timer();
	test_process_timer();
	test_other_thread();
	test_two_process_timers();
	test_short_lived_processes();

	printf("%s\n", sFailures == 0 ? "passed" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
