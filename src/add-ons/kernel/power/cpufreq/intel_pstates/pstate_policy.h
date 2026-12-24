/*
 * Copyright 2026, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PSTATE_POLICY_H
#define PSTATE_POLICY_H


/*!	Which P-state to ask for on processors without hardware controlled
	P-states (HWP): Sandy Bridge to Broadwell. Nothing but arithmetic, so that
	test/run.sh can check it on the build host against the scheduler's load
	measurement.

	A P-state is the ratio of the core's clock to the bus clock (100 MHz).
*/


// CPUEntry::_RequestPerformanceLevel() of the scheduler, which calls the
// module, turns a load of 0 to 1000 into a distance from its target load.
static const int kPolicyScale = 1000;
static const int kPolicyTargetLoad = 550;


struct pstate_limits {
	int		lowest;
	int		base;		// the highest without turbo
	int		boost;		// the highest with one core busy
};


/*!	The load the scheduler asked for more (\a delta > 0) or less (\a delta
	< 0) with.
*/
static inline int
pstate_policy_load(int delta)
{
	int load;
	if (delta >= 0) {
		load = kPolicyTargetLoad
			+ delta * kPolicyScale / (kPolicyScale - kPolicyTargetLoad);
	} else
		load = kPolicyTargetLoad + delta * kPolicyScale / kPolicyTargetLoad;

	if (load < 0)
		return 0;
	return load < kPolicyScale ? load : kPolicyScale;
}


/*!	The P-state for \a load: a quarter above what the load would need at the
	highest P-state, as Linux has it (schedutil, intel_pstate). Rounded up:
	rounded down, the last few steps were never asked for.
*/
static inline int
pstate_policy_target(const pstate_limits& limits, int load, bool avoidBoost)
{
	int target = (limits.boost * load * 5 / 4 + kPolicyScale - 1)
		/ kPolicyScale;
	int highest = avoidBoost ? limits.base : limits.boost;
	if (target > highest)
		target = highest;
	return target > limits.lowest ? target : limits.lowest;
}


/*!	The processor is busier than the scheduler wants it: for low latency
	straight to the highest P-state, a thread that needs the processor should
	not wait for it to speed up.
*/
static inline int
pstate_policy_raise(const pstate_limits& limits, int current, int delta,
	bool avoidBoost)
{
	int target = avoidBoost
		? pstate_policy_target(limits, pstate_policy_load(delta), true)
		: limits.boost;
	return target > current ? target : current;
}


/*!	The processor is less busy than the scheduler wants it: half of the way
	down to what the load needs. It can also be more than \a current: a load
	below the target is measured at the clock the processor has now, and one
	that sleeps between its bursts still waits for them.
*/
static inline int
pstate_policy_lower(const pstate_limits& limits, int current, int delta,
	bool avoidBoost)
{
	int target = pstate_policy_target(limits, pstate_policy_load(-delta),
		avoidBoost);
	if (target >= current)
		return target;
	return current - (current - target + 1) / 2;
}


#endif	// PSTATE_POLICY_H
