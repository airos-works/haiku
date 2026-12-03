/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Reader.h"

#include <string.h>

#include <Autolock.h>
#include <Fingerprint.h>
#include <Message.h>

#include "Trace.h"


static const bigtime_t kIdleTimeout = 15000000;
	// a reader left alone this long is powered down


class JobListener : public FingerprintListener {
public:
	JobListener(const BMessenger& server, int32 request)
		:
		fServer(server),
		fRequest(request)
	{
	}

	virtual void FingerNeeded()
	{
		_Send(B_FINGERPRINT_PLACE_FINGER);
	}

	virtual void FingerState(bool down)
	{
		_Send(down ? B_FINGERPRINT_FINGER_DOWN : B_FINGERPRINT_FINGER_UP);
	}

	virtual void Captured()
	{
		_Send(B_FINGERPRINT_CAPTURED);
	}

	virtual void EnrollProgress(int32 stage, int32 stages)
	{
		BMessage message(kMsgJobEvent);
		message.AddInt32("request", fRequest);
		message.AddInt32("event", B_FINGERPRINT_ENROLL_PROGRESS);
		message.AddInt32("stage", stage);
		message.AddInt32("stages", stages);
		fServer.SendMessage(&message);
	}

	virtual void Retry(int32 reason)
	{
		BMessage message(kMsgJobEvent);
		message.AddInt32("request", fRequest);
		message.AddInt32("event", B_FINGERPRINT_RETRY);
		message.AddInt32("retry", reason);
		fServer.SendMessage(&message);
	}

	virtual void IdentifyResult(status_t status, const char* id)
	{
		BMessage message(kMsgJobEvent);
		message.AddInt32("request", fRequest);
		message.AddInt32("event", kEventIdentifyResult);
		message.AddInt32("status", status);
		if (id != NULL)
			message.AddString("id", id);
		fServer.SendMessage(&message);
	}

private:
	void _Send(int32 event)
	{
		BMessage message(kMsgJobEvent);
		message.AddInt32("request", fRequest);
		message.AddInt32("event", event);
		fServer.SendMessage(&message);
	}

	BMessenger	fServer;
	int32		fRequest;
};


Reader::Reader(FingerprintDevice* device, const char* serial,
	const BMessenger& server)
	:
	fDevice(device),
	fSerial(serial),
	fServer(server),
	fLock("fingerprint reader"),
	fJobsWaiting(-1),
	fThread(-1),
	fCurrentRequest(-1),
	fStopping(false)
{
}


Reader::~Reader()
{
	if (fThread >= 0) {
		Stop();
		status_t result;
		wait_for_thread(fThread, &result);
	}
	if (fJobsWaiting >= 0)
		delete_sem(fJobsWaiting);
	delete fDevice;
}


status_t
Reader::Start()
{
	fJobsWaiting = create_sem(0, "fingerprint jobs");
	if (fJobsWaiting < 0)
		return fJobsWaiting;

	fThread = spawn_thread(&_WorkerEntry, "fingerprint reader",
		B_NORMAL_PRIORITY, this);
	if (fThread < 0)
		return fThread;
	return resume_thread(fThread);
}


void
Reader::Stop()
{
	BAutolock _(fLock);
	fStopping = true;
	fJobs.clear();
	fDevice->Cancel();
	release_sem(fJobsWaiting);
}


const char*
Reader::Name() const
{
	return fDevice->Name();
}


void
Reader::Queue(const Job& job)
{
	BAutolock _(fLock);
	if (fStopping)
		return;
	fJobs.push_back(job);
	release_sem(fJobsWaiting);
}


void
Reader::Cancel(int32 request)
{
	BAutolock _(fLock);
	for (size_t i = fJobs.size(); i-- > 0;) {
		if (fJobs[i].request == request)
			fJobs.erase(fJobs.begin() + i);
	}
	if (fCurrentRequest == request)
		fDevice->Cancel();
}


/*static*/ status_t
Reader::_WorkerEntry(void* data)
{
	((Reader*)data)->_Work();
	return B_OK;
}


void
Reader::_Work()
{
	while (true) {
		bigtime_t timeout = fDevice->IsOpen()
			? kIdleTimeout : B_INFINITE_TIMEOUT;
		status_t status = acquire_sem_etc(fJobsWaiting, 1, B_RELATIVE_TIMEOUT,
			timeout);
		if (status == B_TIMED_OUT) {
			TRACE("idle: closing %s\n", fDevice->Path());
			fDevice->Close();
			continue;
		}
		if (status == B_INTERRUPTED)
			continue;
		if (status != B_OK)
			break;

		Job job;
		{
			BAutolock _(fLock);
			if (fStopping)
				break;
			if (fJobs.empty())
				continue;
			job = fJobs.front();
			fJobs.pop_front();
			fCurrentRequest = job.request;
			fDevice->ClearCancel();
		}

		BString id;
		status = fDevice->Open();
		if (status == B_OK)
			status = _RunJob(job, id);
		else
			ERROR("opening %s: %s\n", fDevice->Path(), strerror(status));

		{
			BAutolock _(fLock);
			fCurrentRequest = -1;
		}

		BMessage done(kMsgJobDone);
		done.AddPointer("reader", this);
		done.AddInt32("request", job.request);
		done.AddInt32("kind", job.kind);
		done.AddInt32("status", status);
		if (!id.IsEmpty())
			done.AddString("id", id);
		fServer.SendMessage(&done);
	}

	if (!fDevice->IsRemoved()) {
		fDevice->ClearCancel();
		fDevice->Close();
	}

	BMessage stopped(kMsgReaderStopped);
	stopped.AddPointer("reader", this);
	fServer.SendMessage(&stopped);
}


status_t
Reader::_RunJob(const Job& job, BString& id)
{
	JobListener listener(fServer, job.request);

	switch (job.kind) {
		case kJobEnroll:
			id = job.id;
			return fDevice->Enroll(job.id.String(), &listener);
		case kJobIdentify:
			return fDevice->Identify(id, &listener);
		case kJobDelete:
			id = job.id;
			return fDevice->Delete(job.id.String());
		case kJobErase:
			return fDevice->EraseAll();
	}
	return B_BAD_VALUE;
}
