/*
 * Copyright 2026, air/OS. Distributed under the MIT License.
 */
#ifndef _MESSAGE_DEBOUNCER_H
#define _MESSAGE_DEBOUNCER_H


#include <new>

#include <Message.h>
#include <MessageRunner.h>
#include <OS.h>


// Own this on the target looper. Reserve one message code per debouncer.
// Schedule() moves the deadline. Call IsDue() on receipt of that code to
// decide whether to do the work, using the current state of the target.
class BMessageDebouncer {
public:
	BMessageDebouncer(BHandler* target, uint32 what)
		:
		fTarget(target),
		fWhat(what),
		fRunner(NULL),
		fGeneration(0),
		fWakeTime(0),
		fDeadline(0)
	{
	}

	~BMessageDebouncer()
	{
		Cancel();
	}

	status_t Schedule(bigtime_t delay)
	{
		bigtime_t now = system_time();
		if (delay <= 0 || delay > B_INFINITE_TIMEOUT - now)
			return B_BAD_VALUE;

		fDeadline = now + delay;
		// A burst of edits usually only moves the deadline forward. Avoid
		// a synchronous round trip to the registrar on every keystroke.
		if (IsPending() && fWakeTime <= fDeadline)
			return B_OK;

		Cancel();
		return _Arm(delay);
	}

	bool IsPending() const
	{
		return fRunner != NULL;
	}

	void Cancel()
	{
		delete fRunner;
		fRunner = NULL;
	}

	bool IsDue(const BMessage* message)
	{
		uint32 generation;
		if (!IsPending() || message->what != fWhat
			|| message->FindUInt32("be:generation", &generation) != B_OK
			|| generation != fGeneration) {
			return false;
		}

		Cancel();
		bigtime_t remaining = fDeadline - system_time();
		// If rearming fails, let the caller do the work immediately.
		return remaining <= 0 || _Arm(remaining) != B_OK;
	}

private:
	status_t _Arm(bigtime_t delay)
	{
		BMessenger target(fTarget);
		if (!target.IsValid())
			return B_BAD_HANDLER;

		BMessage wake(fWhat);
		status_t status = wake.AddUInt32("be:generation", ++fGeneration);
		if (status != B_OK)
			return status;

		fRunner = new(std::nothrow) BMessageRunner(target, wake, delay, 1);
		if (fRunner == NULL)
			return B_NO_MEMORY;

		status = fRunner->InitCheck();
		if (status != B_OK)
			Cancel();
		else
			fWakeTime = fDeadline;
		return status;
	}

	BMessageDebouncer(const BMessageDebouncer&);
	BMessageDebouncer& operator=(const BMessageDebouncer&);

	BHandler*		fTarget;
	uint32			fWhat;
	BMessageRunner*	fRunner;
	uint32			fGeneration;
	bigtime_t		fWakeTime;
	bigtime_t		fDeadline;
};


#endif	// _MESSAGE_DEBOUNCER_H
