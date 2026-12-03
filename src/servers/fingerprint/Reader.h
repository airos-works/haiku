/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef READER_H
#define READER_H


#include <deque>

#include <Locker.h>
#include <Messenger.h>
#include <String.h>

#include "FingerprintDevice.h"


enum job_kind {
	kJobEnroll,
	kJobIdentify,
	kJobDelete,
	kJobErase
};

struct Job {
	job_kind	kind;
	int32		request;
		// the request the job is for: events and the end go to it
	BString		id;
};

// sent to the server
enum {
	kMsgJobEvent		= 'fjEv',
		// "request", "event" (fingerprint_event, or kEventIdentifyResult)
	kMsgJobDone			= 'fjDn',
		// "request", "kind", "status", "id"; "reader" (pointer)
	kMsgReaderStopped	= 'fjRS'
		// "reader" (pointer): its worker has ended
};

static const int32 kEventIdentifyResult = 1000;
	// "status", "id": what Identify() found, before the finger was lifted


/*!	A reader and the thread that runs its jobs, one after another. The
	reader is closed (powered down) when it has had nothing to do for a
	while.
*/
class Reader {
public:
								Reader(FingerprintDevice* device,
									const char* serial,
									const BMessenger& server);
								~Reader();

			status_t			Start();
			void				Stop();
				// ends the worker after the job it runs; Stopped() is sent

			FingerprintDevice*	Device() const { return fDevice; }
			const char*			Serial() const { return fSerial.String(); }
			const char*			Name() const;

			void				Queue(const Job& job);
			void				Cancel(int32 request);
				// drops the request's jobs and cancels the one that runs

private:
	static	status_t			_WorkerEntry(void* data);
			void				_Work();
			status_t			_RunJob(const Job& job, BString& id);

private:
			FingerprintDevice*	fDevice;
			BString				fSerial;
			BMessenger			fServer;

			BLocker				fLock;
			std::deque<Job>		fJobs;
			sem_id				fJobsWaiting;
			thread_id			fThread;
			int32				fCurrentRequest;
			bool				fStopping;
};


#endif	// READER_H
