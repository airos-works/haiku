/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The kernel's hardware watchdog and the restart's safety net built on it
	(see <hardware_watchdog.h>). Nothing here does anything until a platform
	registers a watchdog: on machines without one, a restart is what it was.
*/


#include <hardware_watchdog.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <condition_variable.h>
#include <debug.h>
#include <driver_settings.h>
#include <elf.h>
#include <generic_syscall.h>
#include <hardware_watchdog_defs.h>
#include <kernel.h>
#include <lock.h>
#include <sem.h>
#include <smp.h>
#include <team.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <arch/debug.h>


static const bigtime_t kDefaultRestartTimeout = 60000000;
static const bigtime_t kMinimumRestartTimeout = 10000000;
// the report is written this long before the reset
static const bigtime_t kReportLead = 15000000;
static const char* const kReportPath = "/var/log/restart_watchdog_report";
static const size_t kReportSize = 256 * 1024;
static const size_t kSyslogTailSize = 16 * 1024;
static const int32 kMaxFrames = 24;

static const hardware_watchdog* sWatchdog;
static bigtime_t sRestartTimeout;
	// 0: the safety net is off
static bool sTestHangRestart;

// the restart's safety net: armed until sGuardDeadline; the report thread
// waits for sGuardSem until shortly before it
static spinlock sGuardLock = B_SPINLOCK_INITIALIZER;
static bigtime_t sGuardDeadline;
	// 0: not armed
static bigtime_t sGuardTimeout;
static bool sReportWritten;
static sem_id sGuardSem = -1;
static thread_id sReportThread = -1;


//	#pragma mark - the report


struct report_buffer {
	char*	data;
	size_t	size;
	size_t	length;

	bool IsFull() const
	{
		return length + 1 >= size;
	}

	void Printf(const char* format, ...) __attribute__((format(printf, 2, 3)))
	{
		if (IsFull())
			return;
		va_list args;
		va_start(args, format);
		int written = vsnprintf(data + length, size - length, format, args);
		va_end(args);
		if (written > 0)
			length = min_c(length + written, size - 1);
	}
};


struct stack_frames {
	addr_t	addresses[kMaxFrames];
	int32	count;
};


static bool
collect_frame(void* _frames, addr_t address)
{
	stack_frames* frames = (stack_frames*)_frames;
	frames->addresses[frames->count++] = address;
	return frames->count == kMaxFrames;
}


static const char*
wait_type_name(int type)
{
	switch (type) {
		case THREAD_BLOCK_TYPE_SEMAPHORE:
			return "semaphore";
		case THREAD_BLOCK_TYPE_CONDITION_VARIABLE:
			return "condition variable";
		case THREAD_BLOCK_TYPE_SNOOZE:
			return "snooze";
		case THREAD_BLOCK_TYPE_SIGNAL:
			return "signal";
		case THREAD_BLOCK_TYPE_MUTEX:
			return "mutex";
		case THREAD_BLOCK_TYPE_RW_LOCK:
			return "rw lock";
		case THREAD_BLOCK_TYPE_USER:
			return "user";
		case THREAD_BLOCK_TYPE_OTHER:
			return "other";
		case THREAD_BLOCK_TYPE_OTHER_OBJECT:
			return "other object";
		default:
			return "?";
	}
}


static const char*
thread_state_name(int32 state)
{
	switch (state) {
		case B_THREAD_RUNNING:
			return "running";
		case B_THREAD_READY:
			return "ready";
		case B_THREAD_SUSPENDED:
			return "suspended";
		case B_THREAD_WAITING:
			return "waiting";
		case THREAD_STATE_FREE_ON_RESCHED:
			return "dying";
		default:
			return "?";
	}
}


/*!	One thread: its state, what it waits for, and its kernel stack. What
	the thread structure says is copied with its scheduler lock held, which
	keeps a waiting thread waiting (and its wait object alive); names and
	symbols are looked up after that.
*/
static void
report_thread(report_buffer& report, Thread* thread)
{
	// A lock holder can be the reason the machine is hanging. Capture
	// what we can without waiting, or dereferencing a team after it exits.
	const thread_id id = thread->id;
	team_id team = -1;
	char name[B_OS_NAME_LENGTH] = "<locked>";
	if (thread->TryLock()) {
		strlcpy(name, thread->name, sizeof(name));
		if (thread->team != NULL)
			team = thread->team->id;
		thread->Unlock();
	}

	int32 state;
	int32 priority;
	int waitType = -1;
	const void* waitObject = NULL;
	char waitName[48] = "";
	stack_frames frames;
	frames.count = 0;
	{
		InterruptsLocker interrupts;
		if (!try_acquire_spinlock(&thread->scheduler_lock)) {
			interrupts.Unlock();
			report.Printf("thread %" B_PRId32 " \"%s\", team %" B_PRId32
				", scheduler lock busy\n", id, name, team);
			return;
		}
		SpinLocker locker(thread->scheduler_lock, true);
		state = thread->state;
		priority = thread->priority;
		if (state == B_THREAD_WAITING) {
			waitType = thread->wait.type;
			waitObject = thread->wait.object;
			switch (waitType) {
				case THREAD_BLOCK_TYPE_MUTEX:
					if (((mutex*)waitObject)->name != NULL) {
						strlcpy(waitName, ((mutex*)waitObject)->name,
							sizeof(waitName));
					}
					break;
				case THREAD_BLOCK_TYPE_RW_LOCK:
					if (((rw_lock*)waitObject)->name != NULL) {
						strlcpy(waitName, ((rw_lock*)waitObject)->name,
							sizeof(waitName));
					}
					break;
				case THREAD_BLOCK_TYPE_CONDITION_VARIABLE:
					if (((ConditionVariable*)waitObject)->ObjectType()
							!= NULL) {
						strlcpy(waitName, ((ConditionVariable*)waitObject)
							->ObjectType(), sizeof(waitName));
					}
					break;
				case THREAD_BLOCK_TYPE_OTHER:
					if (waitObject != NULL)
						strlcpy(waitName, (const char*)waitObject,
							sizeof(waitName));
					break;
			}
		}
		if (state == B_THREAD_WAITING || state == B_THREAD_SUSPENDED
			|| thread == thread_get_current_thread()) {
			arch_debug_walk_stack(thread, &collect_frame, &frames);
		}
	}

	report.Printf("thread %" B_PRId32 " \"%s\", team %" B_PRId32 ", %s, "
		"priority %" B_PRId32, id, name, team, thread_state_name(state),
		priority);
	if (thread == thread_get_current_thread())
		report.Printf(" (this report)");
	if (waitType >= 0) {
		report.Printf(": %s", wait_type_name(waitType));
		if (waitType == THREAD_BLOCK_TYPE_SEMAPHORE) {
			sem_info info;
			sem_id sem = (sem_id)(addr_t)waitObject;
			if (get_sem_info(sem, &info) == B_OK)
				report.Printf(" %" B_PRId32 " \"%s\"", sem, info.name);
			else
				report.Printf(" %" B_PRId32, sem);
		} else if (waitType != THREAD_BLOCK_TYPE_SNOOZE
			&& waitType != THREAD_BLOCK_TYPE_SIGNAL
			&& waitType != THREAD_BLOCK_TYPE_OTHER) {
			report.Printf(" %p", waitObject);
		}
		if (waitName[0] != '\0')
			report.Printf(" \"%s\"", waitName);
	}
	report.Printf("\n");

	for (int32 i = 0; i < frames.count && !report.IsFull(); i++) {
		addr_t base;
		char symbol[256];
		char image[B_FILE_NAME_LENGTH];
		if (elf_try_lookup_kernel_address(frames.addresses[i], &base,
				symbol, sizeof(symbol), image, sizeof(image)) == B_OK) {
			report.Printf("    %#" B_PRIxADDR "  <%s> %s + %#" B_PRIxADDR "\n",
				frames.addresses[i], image, symbol,
				frames.addresses[i] - base);
		} else
			report.Printf("    %#" B_PRIxADDR "\n", frames.addresses[i]);
	}
}


static void
write_report(bigtime_t armedFor)
{
	report_buffer report;
	report.data = (char*)malloc(kReportSize);
	report.size = kReportSize;
	report.length = 0;
	if (report.data == NULL) {
		dprintf("restart watchdog: no memory for the report\n");
		return;
	}

	report.Printf("restart watchdog: the restart has not finished; the "
		"machine resets in %" B_PRId64 " s (last armed for %" B_PRId64 " s)\n",
		kReportLead / 1000000, armedFor / 1000000);
	report.Printf("system time %" B_PRId64 " us, real time %" B_PRIu32 "\n\n",
		system_time(), (uint32)real_time_clock());

	// the steps so far, which are in the syslog (the shutdown's "shutdown:"
	// lines, the registrar's phases, what drivers said)
	char* tail = (char*)malloc(kSyslogTailSize + 1);
	if (tail != NULL) {
		size_t length = debug_copy_syslog_tail(tail, kSyslogTailSize);
		tail[length] = '\0';
		report.Printf("--- the end of the syslog buffer:\n%s\n--- threads:\n",
			tail);
		free(tail);
	}
	dprintf("restart watchdog: the restart has not finished in %" B_PRId64
		" s; writing %s\n", (armedFor - kReportLead) / 1000000, kReportPath);

	// Both iterators return referenced objects with the table lock dropped.
	// Bound the work even if new entries keep arriving during the report.
	{
		TeamListIterator iterator;
		for (int32 left = team_max_teams(); left > 0 && !report.IsFull(); left--) {
			Team* team = iterator.Next();
			if (team == NULL)
				break;
			BReference<Team> reference(team, true);
			if (team->TryLock()) {
				report.Printf("team %" B_PRId32 " \"%s\", %d threads\n",
					team->id, team->Args(), team->num_threads);
				team->Unlock();
			} else
				report.Printf("team %" B_PRId32 " (locked)\n", team->id);
		}
	}
	report.Printf("\n");

	// A shutting-down team may already be absent from the team table.
	// Walk the global list of live threads independently of team membership
	// and of how many IDs have been issued or reused.
	{
		ThreadListIterator iterator;
		for (int32 left = thread_max_threads(); left > 0 && !report.IsFull();
				left--) {
			Thread* thread = iterator.Next();
			if (thread == NULL)
				break;
			BReference<Thread> reference(thread, true);
			report_thread(report, thread);
		}
	}

	// The disk may be what hangs: then this blocks, and the reset comes
	// anyway. Through the syslog too, for a console.
	int fd = open(kReportPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		dprintf("restart watchdog: %s: %s\n", kReportPath, strerror(errno));
	} else {
		write(fd, report.data, report.length);
		fsync(fd);
		close(fd);
		dprintf("restart watchdog: report written (%" B_PRIuSIZE " bytes)\n",
			report.length);
	}
	free(report.data);
}


static status_t
report_thread_entry(void*)
{
	while (true) {
		bigtime_t deadline;
		{
			InterruptsSpinLocker locker(sGuardLock);
			deadline = sGuardDeadline;
		}

		bigtime_t until = deadline != 0 && !sReportWritten
			? deadline - kReportLead : B_INFINITE_TIMEOUT;
		status_t status = acquire_sem_etc(sGuardSem, 1,
			until == B_INFINITE_TIMEOUT ? 0 : B_ABSOLUTE_TIMEOUT, until);
		if (status == B_OK || status == B_INTERRUPTED)
			continue;
		if (status != B_TIMED_OUT)
			return status;

		InterruptsSpinLocker locker(sGuardLock);
		if (sGuardDeadline != deadline || deadline == 0 || sReportWritten)
			continue;
		sReportWritten = true;
		bigtime_t armedFor = sGuardTimeout;
		locker.Unlock();

		write_report(armedFor);
	}
}


//	#pragma mark - the watchdog


static bigtime_t
clamp_timeout(bigtime_t timeout)
{
	return min_c(max_c(timeout, 1000000), sWatchdog->max_timeout);
}


status_t
hardware_watchdog_arm(bigtime_t timeout)
{
	if (sWatchdog == NULL)
		return B_NOT_SUPPORTED;
	return sWatchdog->arm(clamp_timeout(timeout));
}


status_t
hardware_watchdog_pet(void)
{
	if (sWatchdog == NULL)
		return B_NOT_SUPPORTED;
	sWatchdog->pet();
	return B_OK;
}


status_t
hardware_watchdog_disarm(void)
{
	if (sWatchdog == NULL)
		return B_NOT_SUPPORTED;
	{
		InterruptsSpinLocker locker(sGuardLock);
		sGuardDeadline = 0;
	}
	sWatchdog->disarm();
	if (sGuardSem >= 0)
		release_sem_etc(sGuardSem, 1, B_DO_NOT_RESCHEDULE);
	return B_OK;
}


void
hardware_watchdog_restart_guard(bool reboot, bigtime_t minimum)
{
	if (sWatchdog == NULL)
		return;

	if (!reboot) {
		// A reset now would bring a machine back that is to stay off.
		if (hardware_watchdog_disarm() == B_OK)
			dprintf("restart watchdog: disarmed for the power off\n");
		return;
	}
	if (sRestartTimeout == 0)
		return;

	bigtime_t timeout = clamp_timeout(max_c(sRestartTimeout,
		minimum + kReportLead));
	if (sWatchdog->arm(timeout) != B_OK)
		return;

	{
		InterruptsSpinLocker locker(sGuardLock);
		sGuardDeadline = system_time() + timeout;
		sGuardTimeout = timeout;
	}
	if (sReportThread < 0 && are_interrupts_enabled()) {
		sGuardSem = create_sem(0, "restart watchdog");
		if (sGuardSem >= 0) {
			sReportThread = spawn_kernel_thread(&report_thread_entry,
				"restart watchdog", B_URGENT_DISPLAY_PRIORITY, NULL);
			if (sReportThread >= 0)
				resume_thread(sReportThread);
		}
	}
	if (sGuardSem >= 0)
		release_sem_etc(sGuardSem, 1, B_DO_NOT_RESCHEDULE);

	dprintf("restart watchdog: armed at %" B_PRId64 " ms, the machine resets "
		"in %" B_PRId64 " s unless the restart finishes first\n",
		system_time() / 1000, timeout / 1000000);
}


bool
hardware_watchdog_test_hang_restart(void)
{
	return sTestHangRestart;
}


//	#pragma mark - interfaces


static status_t
watchdog_syscall(const char* subsystem, uint32 function, void* buffer,
	size_t bufferSize)
{
	if (function == HARDWARE_WATCHDOG_GET_INFO) {
		if (buffer == NULL || bufferSize != sizeof(hardware_watchdog_info)
			|| !IS_USER_ADDRESS(buffer)) {
			return B_BAD_VALUE;
		}
		hardware_watchdog_info info = {};
		strlcpy(info.name, sWatchdog->name, sizeof(info.name));
		info.max_timeout = sWatchdog->max_timeout;
		info.remaining = sWatchdog->remaining();
		info.restart_timeout = sRestartTimeout;
		return user_memcpy(buffer, &info, sizeof(info));
	}

	if (geteuid() != 0)
		return B_NOT_ALLOWED;

	switch (function) {
		case HARDWARE_WATCHDOG_ARM:
		{
			bigtime_t timeout;
			if (buffer == NULL || bufferSize != sizeof(timeout)
				|| !IS_USER_ADDRESS(buffer)
				|| user_memcpy(&timeout, buffer, sizeof(timeout)) != B_OK) {
				return B_BAD_VALUE;
			}
			return hardware_watchdog_arm(timeout);
		}
		case HARDWARE_WATCHDOG_PET:
			return hardware_watchdog_pet();
		case HARDWARE_WATCHDOG_DISARM:
			return hardware_watchdog_disarm();
		case HARDWARE_WATCHDOG_RESTART_GUARD:
			hardware_watchdog_restart_guard(true, 0);
			return B_OK;
		case HARDWARE_WATCHDOG_RESTART_GUARD_PAUSE:
		{
			bool armed;
			{
				InterruptsSpinLocker locker(sGuardLock);
				armed = sGuardDeadline != 0;
			}
			if (armed) {
				hardware_watchdog_disarm();
				dprintf("restart watchdog: paused while the restart waits "
					"for a person\n");
			}
			return B_OK;
		}
		case HARDWARE_WATCHDOG_TEST_HANG_RESTART:
			sTestHangRestart = true;
			dprintf("restart watchdog: the next restart hangs on purpose\n");
			return B_OK;
	}
	return B_BAD_VALUE;
}


static int
dump_watchdog(int argc, char** argv)
{
	if (argc > 2 || (argc == 2 && strcmp(argv[1], "off") != 0
			&& strcmp(argv[1], "pet") != 0)) {
		print_debugger_command_usage(argv[0]);
		return 0;
	}
	if (argc == 2 && strcmp(argv[1], "off") == 0) {
		sGuardDeadline = 0;
		sWatchdog->disarm();
	} else if (argc == 2)
		sWatchdog->pet();

	bigtime_t remaining = sWatchdog->remaining();
	kprintf("%s: max %" B_PRId64 " s, ", sWatchdog->name,
		sWatchdog->max_timeout / 1000000);
	if (remaining < 0)
		kprintf("not armed\n");
	else
		kprintf("resets in %" B_PRId64 " ms\n", remaining / 1000);
	if (sRestartTimeout == 0)
		kprintf("restart safety net: off\n");
	else {
		kprintf("restart safety net: %" B_PRId64 " s, %s\n",
			sRestartTimeout / 1000000, sGuardDeadline != 0 ? "armed" : "idle");
	}
	return 0;
}


void
hardware_watchdog_register(const hardware_watchdog* watchdog)
{
	if (sWatchdog != NULL || watchdog == NULL)
		return;

	void* settings = load_driver_settings("kernel");
	bool enabled = get_driver_boolean_parameter(settings, "restart_watchdog",
		true, true);
	const char* timeout = get_driver_parameter(settings,
		"restart_watchdog_timeout", NULL, NULL);
	bigtime_t restartTimeout = timeout != NULL
		? (bigtime_t)strtoul(timeout, NULL, 10) * 1000000
		: kDefaultRestartTimeout;
	unload_driver_settings(settings);

	sWatchdog = watchdog;
	if (enabled) {
		sRestartTimeout = min_c(max_c(restartTimeout, kMinimumRestartTimeout),
			watchdog->max_timeout);
	}

	register_generic_syscall(HARDWARE_WATCHDOG_SYSCALLS, &watchdog_syscall,
		HARDWARE_WATCHDOG_SYSCALLS_VERSION, 0);
	add_debugger_command_etc("watchdog", &dump_watchdog,
		"Shows the hardware watchdog, pets or disarms it",
		"[ \"pet\" | \"off\" ]\n"
		"Shows the hardware watchdog's state; \"pet\" starts its count\n"
		"again, \"off\" disarms it (a restart's safety net, say, when the\n"
		"debugger is to stay).\n", 0);

	if (sRestartTimeout == 0) {
		dprintf("hardware watchdog: %s; restart safety net off (kernel "
			"settings)\n", watchdog->name);
	} else {
		dprintf("hardware watchdog: %s; a restart that has not finished "
			"after %" B_PRId64 " s ends in a reset\n", watchdog->name,
			sRestartTimeout / 1000000);
	}
}
