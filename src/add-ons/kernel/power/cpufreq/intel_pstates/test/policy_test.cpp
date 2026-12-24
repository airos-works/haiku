/*
 * Copyright 2026, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Host test of pstate_policy.h: runs a thread on one simulated processor
	with the kernel's own load measurement (load_tracking.h) and the request
	the scheduler derives from it, and looks at the P-states asked for. It
	assumes that the processor runs at the ratio asked for.
*/


#include <stdio.h>
#include <stdlib.h>

#include "load_tracking.h"
#include "pstate_policy.h"


static const bigtime_t kMinimalInterval = 50000;
	// as in intel_pstates.cpp

static int sFailures;


static void
check(bool ok, const char* what)
{
	printf("  %s: %s\n", ok ? "ok" : "FAILED", what);
	if (!ok)
		sFailures++;
}


struct Processor {
	pstate_limits	limits;
	bool			avoidBoost;
	bool			old;		// what the driver did before
	int				pState;
	bigtime_t		changed;
	int				writes;

	int32			load;
	bigtime_t		measureTime;
	bigtime_t		measureActive;

	Processor(const pstate_limits& _limits, bool _avoidBoost, bool _old)
		:
		limits(_limits),
		avoidBoost(_avoidBoost),
		old(_old),
		pState(_limits.lowest),
		changed(-1000000),
		writes(0),
		load(0),
		measureTime(1),
		measureActive(0)
	{
	}

	void Set(bigtime_t now, int to)
	{
		to = max_c(min_c(to, limits.boost), limits.lowest);
		if (to == pState)
			return;
		pState = to;
		changed = now;
		writes++;
	}

	// CPUEntry::_RequestPerformanceLevel()
	void Reschedule(bigtime_t now)
	{
		compute_load(measureTime, measureActive, load, now);

		if (load < 550) {
			int delta = (550 - load) * 550 / 1000;
			if (old) {
				if (now - changed < kMinimalInterval)
					return;
				Set(now, pState - (pState - limits.lowest) * delta / 1000);
				return;
			}
			int to = pstate_policy_lower(limits, pState, delta, avoidBoost);
			if (to >= pState || now - changed >= kMinimalInterval)
				Set(now, to);
		} else {
			int delta = (load - 550) * (1000 - 550) / 1000;
			if (old) {
				if (now - changed < kMinimalInterval)
					return;
				int to = pState + (limits.boost - pState) * delta / 1000;
				if (avoidBoost && to < (limits.base + limits.boost) / 2)
					to = min_c(to, limits.base);
				Set(now, to);
				return;
			}
			if (delta > 0)
				Set(now, pstate_policy_raise(limits, pState, delta, avoidBoost));
		}
	}
};


/*!	A job of \a work us (at the highest P-state) every \a period us, or a
	thread that never waits (\a work 0), for \a duration us. Quanta of 4 ms,
	steps of 0.1 ms. Returns when \a reach was first asked for, or -1.
*/
static bigtime_t
run(Processor& cpu, bigtime_t start, bigtime_t duration, bigtime_t work,
	bigtime_t period, int reach, double* _slowest = NULL)
{
	bigtime_t reached = -1;
	double left = 0;
	bigtime_t jobStart = 0;
	bigtime_t lastSwitch = start;
	double slowest = 0;

	for (bigtime_t t = start; t < start + duration; t += 100) {
		if (work > 0 && (t - start) % period == 0) {
			if (left <= 0) {
				cpu.Reschedule(t);
				lastSwitch = t;
				jobStart = t;
			}
			left += work;
		}
		if (cpu.pState >= reach && reached < 0)
			reached = t - start;
		if (work == 0 || left > 0) {
			cpu.measureActive += 100;
			left -= 100. * cpu.pState / cpu.limits.boost;
			if (work > 0 && left <= 0) {
				cpu.Reschedule(t + 100);
				if (t > start + duration / 2 && t + 100 - jobStart > slowest)
					slowest = t + 100 - jobStart;
			} else if (t - lastSwitch >= 4000) {
				cpu.Reschedule(t);
				lastSwitch = t;
			}
		}
	}

	if (_slowest != NULL)
		*_slowest = slowest;
	return reached;
}


static void
test(const char* name, int lowest, int base, int boost)
{
	pstate_limits limits = { lowest, base, boost };
	printf("%s: %d / %d / %d\n", name, lowest, base, boost);

	// what the scheduler asks with comes back as the load, but for rounding
	bool same = true;
	for (int load = 0; load <= 1000; load++) {
		int delta = load < 550
			? -((550 - load) * 550 / 1000) : (load - 550) * 450 / 1000;
		if (abs(pstate_policy_load(delta) - load) > 3)
			same = false;
	}
	check(same, "the load is recovered from the request");

	bool inRange = true, down = true;
	for (int current = lowest - 1; current <= boost; current++) {
		for (int delta = 1; delta <= 1000; delta++) {
			for (int avoid = 0; avoid < 2; avoid++) {
				int raised = pstate_policy_raise(limits, current, delta, avoid);
				int lowered = pstate_policy_lower(limits, current, delta, avoid);
				if (raised < current || raised < lowest || raised > boost
					|| lowered < lowest || lowered > boost)
					inRange = false;
				if (delta == 1000 && current > lowest && lowered >= current)
					down = false;
			}
		}
	}
	check(inRange, "every request is within the limits");
	check(down, "a processor without load gets slower with every step");

	Processor before(limits, false, true);
	bigtime_t reached = run(before, 1000, 2000000, 0, 0, boost);
	printf("  before: a busy thread got %d of %d, last step after %d ms\n",
		before.pState, boost, (int)(before.changed / 1000));

	Processor now(limits, false, false);
	reached = run(now, 1000, 2000000, 0, 0, boost);
	printf("  now:    %d of %d after %d us\n", now.pState, boost, (int)reached);
	check(now.pState == boost && reached >= 0 && reached <= 10000,
		"a busy thread gets the highest P-state within 10 ms");
	check(now.writes == 1, "and it stays there");

	Processor saving(limits, true, false);
	reached = run(saving, 1000, 2000000, 0, 0, base);
	check(saving.pState == base && reached >= 0 && reached <= 20000,
		"saving power: the highest without turbo within 20 ms");

	// the thread ends; something small still runs every 10 ms
	run(now, 2001000, 1000000, 100, 10000, boost);
	check(now.pState == lowest, "back at the lowest a second later");

	// a 3 ms job every frame
	double slowBefore, slowNow;
	Processor frameBefore(limits, false, true);
	run(frameBefore, 1000, 5000000, 3000, 16700, boost, &slowBefore);
	Processor frame(limits, false, false);
	run(frame, 1000, 5000000, 3000, 16700, boost, &slowNow);
	printf("  3 ms job every 16.7 ms: at most %.1f ms before (at %d), %.1f ms "
		"now (at %d)\n", slowBefore / 1000, frameBefore.pState,
		slowNow / 1000, frame.pState);
	check(slowNow <= slowBefore, "a periodic job is not slower");
	check(frame.writes <= 5000000 / 25000 + 20,
		"no more than two changes in 50 ms");
}


int
main()
{
	test("Xeon E5-2670 (Sandy Bridge)", 12, 26, 33);
	test("Core i5-2520M (Sandy Bridge)", 8, 25, 32);
	test("Core i7-3770 (Ivy Bridge)", 16, 34, 39);
	test("Core i5-4590 (Haswell)", 8, 33, 37);
	test("Core i7-5500U (Broadwell)", 5, 24, 30);
	test("Xeon E5-2650 v4 (Broadwell)", 12, 22, 29);
	test("without turbo", 16, 31, 31);

	printf("%s\n", sFailures == 0 ? "passed" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
