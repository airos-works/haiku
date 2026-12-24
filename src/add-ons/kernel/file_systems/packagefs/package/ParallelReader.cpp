/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ParallelReader.h"

#include <algorithm>
#include <new>

#include <DataIO.h>
#include <package/hpkg/PackageFileHeapAccessorBase.h>

#include <smp.h>
#include <util/AutoLock.h>

#include "DebugSupport.h"
#include "IORequest.h"


using BPackageKit::BHPKG::BPrivate::PackageFileHeapAccessorBase;


/*!	One I/O request. The workers take one heap chunk after the other from it,
	all from the first job, so that requests finish in the order they came.
	The members but \c reader, \c request and \c heapOffset are protected by
	ParallelReader::sLock.
*/
struct ParallelReader::Job : DoublyLinkedListLinkImpl<Job> {
	BAbstractBufferedDataReader*	reader;
	IORequest*						request;
	uint64							heapOffset;
	size_t							size;
	size_t							next;
		// what no worker has taken yet starts here
	int32							activeWorkers;
	status_t						status;
};


/*!	Writes a part of the data to its place in the request. Several of them may
	do so at the same time, as the request itself does not change.
*/
struct ParallelReader::RequestOutput : BDataIO {
	RequestOutput(IORequest* request, off_t offset)
		:
		fRequest(request),
		fOffset(offset)
	{
	}

	virtual ssize_t Write(const void* buffer, size_t size)
	{
		status_t error = fRequest->CopyData(buffer, fOffset, size);
		if (error != B_OK)
			RETURN_ERROR(error);

		fOffset += size;
		return size;
	}

private:
	IORequest*	fRequest;
	off_t		fOffset;
};


mutex ParallelReader::sLock;
ConditionVariable ParallelReader::sJobAdded;
ParallelReader::JobList ParallelReader::sJobs;
thread_id ParallelReader::sWorkers[kMaxWorkers];
int32 ParallelReader::sWorkerCount;
size_t ParallelReader::sPendingSize;
bool ParallelReader::sTerminating;


/*static*/ status_t
ParallelReader::Init()
{
	mutex_init(&sLock, "packagefs parallel reader");
	sJobAdded.Init(&sJobs, "packagefs read job");
	new(&sJobs) JobList;
	sTerminating = false;
	sWorkerCount = 0;
	sPendingSize = 0;

	const int32 count = std::min(smp_get_num_cpus(), kMaxWorkers);
	while (sWorkerCount < count) {
		thread_id worker = spawn_kernel_thread(&_WorkerEntry,
			"packagefs reader", B_NORMAL_PRIORITY, NULL);
		if (worker < 0)
			break;
		sWorkers[sWorkerCount++] = worker;
		resume_thread(worker);
	}

	// Without any worker, requests are not taken: see Read().
	return B_OK;
}


/*static*/ void
ParallelReader::Uninit()
{
	MutexLocker locker(sLock);
	sTerminating = true;
	sJobAdded.NotifyAll();
	locker.Unlock();

	for (int32 i = 0; i < sWorkerCount; i++)
		wait_for_thread(sWorkers[i], NULL);
	sWorkerCount = 0;

	mutex_destroy(&sLock);
}


/*!	Has the workers read \a size bytes for \a request and notify it. They
	start at \a heapOffset of the package's heap, which is where the data of
	\a reader start plus the offset of the request.
	Whoever started the request must hold a reference to the vnode until the
	request is finished; that keeps \a reader alive, too.
	\return \c false, if the request is not taken. The caller has to read
		the data itself then. This includes all requests somebody waits for, as
		the caller has nothing better to do, and all requests while the workers
		have enough to do already: many readers together have more CPUs than
		the workers, and whoever needs a page that is being read ahead waits
		for what was asked for before it.
*/
/*static*/ bool
ParallelReader::Read(BAbstractBufferedDataReader* reader, uint64 heapOffset,
	size_t size, io_request* request)
{
	if (sWorkerCount == 0 || size == 0 || !request->HasCallbacks()
		|| !request->Buffer()->IsPhysical()) {
		return false;
	}

	Job* job = new(std::nothrow) Job;
	if (job == NULL)
		return false;

	job->reader = reader;
	job->request = request;
	job->heapOffset = heapOffset;
	job->size = size;
	job->next = 0;
	job->activeWorkers = 0;
	job->status = B_OK;

	MutexLocker locker(sLock);
	if (sPendingSize >= sWorkerCount * kMaxPendingPerWorker) {
		locker.Unlock();
		delete job;
		return false;
	}
	sPendingSize += size;
	sJobs.Add(job);
	sJobAdded.NotifyAll();
	return true;
}


/*static*/ status_t
ParallelReader::_WorkerEntry(void* /*data*/)
{
	_Worker();
	return B_OK;
}


/*static*/ void
ParallelReader::_Worker()
{
	const size_t kChunkSize = PackageFileHeapAccessorBase::kChunkSize;

	MutexLocker locker(sLock);

	while (true) {
		Job* job = sJobs.Head();
		if (job == NULL) {
			if (sTerminating)
				return;

			ConditionVariableEntry entry;
			sJobAdded.Add(&entry);
			locker.Unlock();
			entry.Wait();
			locker.Lock();
			continue;
		}

		// take what is left of the next chunk
		const size_t offset = job->next;
		const size_t inChunkOffset = (job->heapOffset + offset) % kChunkSize;
		const size_t size = std::min(kChunkSize - inChunkOffset,
			job->size - offset);
		job->next += size;
		sPendingSize -= size;
		if (job->next == job->size)
			sJobs.Remove(job);
		job->activeWorkers++;
		locker.Unlock();

		const off_t fileOffset = job->request->Offset() + offset;
		RequestOutput output(job->request, fileOffset);
		status_t error = job->reader->ReadDataToOutput(fileOffset, size,
			&output);

		locker.Lock();
		if (error != B_OK && job->status == B_OK) {
			job->status = error;
			if (job->next < job->size) {
				sPendingSize -= job->size - job->next;
				job->next = job->size;
				sJobs.Remove(job);
			}
		}

		if (--job->activeWorkers == 0 && job->next == job->size) {
			locker.Unlock();
			_Finish(job);
			locker.Lock();
		}
	}
}


/*static*/ void
ParallelReader::_Finish(Job* job)
{
	// The request, the vnode, and the reader may be gone after the
	// notification.
	IORequest* request = job->request;
	const status_t status = job->status;
	if (status == B_OK)
		request->Advance(job->size);
	delete job;

	request->SetStatusAndNotify(status);
}
