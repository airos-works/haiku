/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _NOTIFICATION_QUIET_MODE_H
#define _NOTIFICATION_QUIET_MODE_H

#include <Message.h>
#include <MessageRunner.h>
#include <Notifications.h>

#include <memory>
#include <time.h>


const uint32 kQuietDeadline = 'nQdl';


// An absolute deadline survives a service restart. Reserve the old boolean
// for an indefinite pause so an older server cannot turn an hour into forever.
class NotificationQuietMode {
public:
	static int64 ActiveUntil(int64 until, int64 now = time(NULL))
	{
		return until > now ? until : 0;
	}

	static int64 Read(const BMessage& settings, int64 now = time(NULL))
	{
		if (settings.GetBool(kQuietName, false))
			return B_INFINITE_TIMEOUT;
		return ActiveUntil(settings.GetInt64("quiet_until", 0), now);
	}

	void Save(BMessage& settings) const
	{
		int64 until = Until();
		settings.AddBool(kQuietName, until == B_INFINITE_TIMEOUT);
		if (until != 0 && until != B_INFINITE_TIMEOUT)
			settings.AddInt64("quiet_until", until);
	}

	void Set(int64 until, BMessenger target)
	{
		fTimer.reset();
		int64 now = time(NULL);
		fUntil = ActiveUntil(until, now);
		if (fUntil == 0 || fUntil == B_INFINITE_TIMEOUT)
			return;

		// Check wall-clock changes at most a minute apart while paused.
		bigtime_t seconds = fUntil - now;
		if (seconds > 60)
			seconds = 60;
		BMessage deadline(kQuietDeadline);
		fTimer.reset(new BMessageRunner(target, &deadline, seconds * 1000000, 1));
	}

	// A stale timer must never end a new pause. Check the wall clock again
	// and rearm the timer if the deadline is still in the future.
	bool CheckDeadline(BMessenger target)
	{
		if (fUntil == 0 || fUntil == B_INFINITE_TIMEOUT)
			return false;
		Set(fUntil, target);
		return fUntil == 0;
	}

	int64 Until() const { return ActiveUntil(fUntil); }
	bool Active() const { return Until() != 0; }

private:
	int64 fUntil = 0;
	std::unique_ptr<BMessageRunner> fTimer;
};

#endif
