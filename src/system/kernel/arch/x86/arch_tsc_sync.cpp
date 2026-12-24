/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


/*!	Keeps the time stamp counters (TSC) of the CPUs in step. system_time() is
	computed from the counter of whatever CPU it is called on, in the kernel and
	in programs alike. So a difference has to be removed from the counters
	themselves, nobody could take it into account.

	The counters all start at 0 when the CPUs are reset, and normally run in step
	from then on. Therefore they are only shifted here, all by the same amount,
	and never set to a value: setting them all at once only works if no CPU is
	held up right before it. In a virtual machine that happens (the host runs
	something else), and one CPU's clock was behind by milliseconds then.
	IA32_TSC_ADJUST adds to the counter, it does not matter at all when. Without
	it (AMD before Zen 5, some virtual machines) there is still a moment between
	reading and writing the counter.

	Then the boot CPU compares its counter with that of each other CPU: it asks
	for the value, and that must be between those it reads itself before asking
	and after it has got the answer. The quicker the answer, the smaller the
	differences that show. Only a difference that is proven this way is
	corrected. Then they are compared again.

	This runs with interrupts disabled, at boot before there is an IDT, and on
	the way back from sleep. The two CPUs wait for each other without a time
	limit (but see x86_tsc_sync_target()), the other ones for their turn.
*/


#include <arch/x86/timer.h>

#include <x86intrin.h>

#include <cpu.h>
#include <debug.h>
#include <smp.h>

#include <arch/x86/arch_cpu.h>
#include <arch/x86/arch_system_info.h>


enum {
	TSC_SYNC_READ = 1,
	TSC_SYNC_ADJUST,
	TSC_SYNC_DONE
};

struct tsc_sync_result {
	int64	corrected;	// what was added to the counter to correct it
	int64	range;		// how exactly the counters could be compared
	int32	attempts;
	bool	failed;
};

static const int32 kMinRounds = 16;
static const int64 kGoodRange = 20000;
	// in ticks: a few microseconds. When a virtual CPU does not run all the
	// time, it can take a while until an answer is as quick as that.
static const uint64 kMaxRoundTicks = 1 << 27;
	// about 50 ms, when to give up on that
static const int32 kMaxAttempts = 10;
static const int64 kTolerance = 1000;
	// Less than this is no difference: system_time() counts microseconds, and
	// moving a thread takes longer.

static int32 sTarget CACHE_LINE_ALIGN;
	// the CPU whose turn it is, 0 (the first one that asks) for none
static int32 sRequest CACHE_LINE_ALIGN;
	// changes with each request
static int32 sCommand;
static int64 sAdjustment;
static int32 sAnswer CACHE_LINE_ALIGN;
	// the request that has been carried out last
static uint64 sAnswerTSC;

static tsc_sync_result sResults[SMP_MAX_CPUS];


/*!	Reads the counter after everything before, and before everything after it.
*/
static inline uint64
read_tsc()
{
#ifdef __x86_64__
	asm volatile("mfence; lfence" : : : "memory");
	uint64 tsc = __rdtsc();
	asm volatile("lfence" : : : "memory");
#else
	// The CPU may be too old for the fences.
	uint32 eax = 0;
	asm volatile("cpuid" : "+a" (eax) : : "ebx", "ecx", "edx", "memory");
	uint64 tsc = __rdtsc();
	eax = 0;
	asm volatile("cpuid" : "+a" (eax) : : "ebx", "ecx", "edx", "memory");
#endif
	return tsc;
}


static bool
has_tsc_adjust()
{
	// gCPU isn't filled in yet when this is needed first.
	cpuid_info info;
	get_current_cpuid(&info, 0, 0);
	if (info.eax_0.max_eax < 7)
		return false;
	get_current_cpuid(&info, 7, 0);
	return (info.regs.ebx & IA32_FEATURE_TSC_ADJUST) != 0;
}


/*!	Adds \a ticks to the counter of the current CPU. */
static void
adjust_tsc(int64 ticks, bool useAdjust)
{
	if (useAdjust) {
		x86_write_msr(IA32_MSR_TSC_ADJUST,
			x86_read_msr(IA32_MSR_TSC_ADJUST) + ticks);
	} else
		x86_write_msr(IA32_MSR_TSC, __rdtsc() + ticks);
}


void
x86_adjust_tsc(int64 ticks)
{
	adjust_tsc(ticks, has_tsc_adjust());
}


static void
request(int32 command)
{
	sCommand = command;
	const int32 number = atomic_get(&sRequest) + 1;
	atomic_set(&sRequest, number);
	while (atomic_get(&sAnswer) != number)
		cpu_pause();
}


/*!	Compares the counter of \a cpu, which has to be in x86_tsc_sync_target(),
	with that of the current CPU, and corrects it if they are not in step.
	\return Whether they are now, as well as that can be told.
*/
bool
x86_tsc_sync(int32 cpu)
{
	tsc_sync_result& result = sResults[cpu];
	result.corrected = 0;
	result.failed = false;

	atomic_set(&sTarget, cpu);

	// Without IA32_TSC_ADJUST a correction leaves the counter behind by the time
	// that writing it takes: in a virtual machine that is more than the
	// tolerance. So find out how much it is, and add it the next time.
	int64 writeTime = 0;

	for (result.attempts = 1;; result.attempts++) {
		// The difference is between these two.
		int64 low = INT64_MIN;
		int64 high = INT64_MAX;

		const uint64 start = read_tsc();
		for (int32 round = 1;; round++) {
			const uint64 before = read_tsc();
			request(TSC_SYNC_READ);
			const uint64 after = read_tsc();

			low = max_c(low, (int64)(sAnswerTSC - after));
			high = min_c(high, (int64)(sAnswerTSC - before));

			if (round >= kMinRounds && (high - low <= kGoodRange
					|| after - start > kMaxRoundTicks)) {
				break;
			}
		}
		result.range = high - low;

		if (low <= kTolerance && high >= -kTolerance)
			break;
		if (result.attempts == kMaxAttempts) {
			result.failed = true;
			break;
		}

		const int64 difference = low + (high - low) / 2;
		if (result.attempts > 1 && difference > -kGoodRange
			&& difference < kGoodRange) {
			// not if it was held up while writing
			writeTime -= difference;
		}

		sAdjustment = writeTime - difference;
		result.corrected += sAdjustment;
		request(TSC_SYNC_ADJUST);
	}

	atomic_set(&sTarget, 0);
	request(TSC_SYNC_DONE);
	return !result.failed;
}


/*!	The part of the CPU that is compared: does what the other one requests.
	\param wait Wait for one's turn however long it takes. Otherwise return when
		the other CPU has not started within some seconds: it has given up on
		this one.
*/
void
x86_tsc_sync_target(int32 cpu, bool wait)
{
	const bool useAdjust = has_tsc_adjust();
	const uint64 start = __rdtsc();
	while (atomic_get(&sTarget) != cpu) {
		if (!wait && __rdtsc() - start > ((uint64)1 << 35))
			return;
		cpu_pause();
	}

	int32 adjustments = 0;
	int32 last = atomic_get(&sAnswer);
	while (true) {
		int32 number = atomic_get(&sRequest);
		if (number == last) {
			cpu_pause();
			continue;
		}
		last = number;

		const int32 command = sCommand;
		if (command == TSC_SYNC_READ) {
			sAnswerTSC = read_tsc();
		} else if (command == TSC_SYNC_ADJUST) {
			// Write the counter itself when the other way does not seem to
			// work.
			adjust_tsc(sAdjustment, useAdjust && adjustments < 2);
			adjustments++;
		}

		atomic_set(&sAnswer, number);
		if (command == TSC_SYNC_DONE)
			return;
	}
}


/*!	Lets the counters start at 0 when the kernel was entered, and brings them in
	step. Called by all CPUs at the same time at boot.
	\param start The counter of the boot CPU when the kernel was entered. The
		other CPUs don't know it yet.
*/
void
x86_tsc_preboot_init_percpu(int32 cpu, uint64 start)
{
	const int32 cpuCount = smp_get_num_cpus();
	if (cpuCount == 1)
		return;

	static uint64 sStart;
	static int32 sStarted;

	if (cpu != 0) {
		while (atomic_get(&sStarted) == 0)
			cpu_pause();
		x86_adjust_tsc(-(int64)sStart);
		x86_tsc_sync_target(cpu, true);
		return;
	}

	sStart = start;
	atomic_set(&sStarted, 1);
	x86_adjust_tsc(-(int64)start);

	for (int32 i = 1; i < cpuCount; i++)
		x86_tsc_sync(i);
}


/*!	Prints what x86_tsc_sync() found out about \a cpu, unless all was well. */
void
x86_tsc_sync_report(int32 cpu)
{
	const tsc_sync_result& result = sResults[cpu];
	if (result.corrected != 0) {
		dprintf("CPU %" B_PRId32 ": time stamp counter was off, added %"
			B_PRId64 " ticks in %" B_PRId32 " steps\n", cpu, result.corrected,
			result.attempts - 1);
	}
	if (result.failed) {
		dprintf("CPU %" B_PRId32 ": time stamp counter is NOT in step with the "
			"others\n", cpu);
	} else if (result.range > kGoodRange) {
		dprintf("CPU %" B_PRId32 ": time stamp counter may be off by up to %"
			B_PRId64 " ticks\n", cpu, result.range);
	}
}
