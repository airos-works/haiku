/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _INTERRUPT_AND_WAIT_H
#define _INTERRUPT_AND_WAIT_H

#include <OS.h>


namespace BPrivate {


// Set the worker's stop flag before calling this, and drop any locks it
// needs to exit. A suspend/resume pair interrupts an interruptible wait,
// but can also arrive between the flag check and the wait. In that case
// try again once the worker has had time to enter the system call.
inline status_t
InterruptAndWaitForThread(thread_id thread)
{
	status_t status;
	do {
		suspend_thread(thread);
		resume_thread(thread);
		status = wait_for_thread_etc(thread, B_RELATIVE_TIMEOUT, 50000, NULL);
	} while (status == B_TIMED_OUT || status == B_INTERRUPTED);

	return status;
}


} // namespace BPrivate

#endif	// _INTERRUPT_AND_WAIT_H
