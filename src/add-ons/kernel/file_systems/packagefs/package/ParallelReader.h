/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PARALLEL_READER_H
#define PARALLEL_READER_H


#include <io_requests.h>

#include <package/hpkg/DataReader.h>

#include <condition_variable.h>
#include <lock.h>
#include <util/DoublyLinkedList.h>


using BPackageKit::BHPKG::BAbstractBufferedDataReader;


/*!	Reads file data for I/O requests nobody waits for (reading ahead) in a few
	threads: package files are compressed in chunks that can be read and
	decompressed independently.
*/
class ParallelReader {
public:
	static	status_t			Init();
	static	void				Uninit();

	static	bool				Read(BAbstractBufferedDataReader* reader,
									uint64 heapOffset, size_t size,
									io_request* request);

private:
			struct Job;
			struct RequestOutput;
			typedef DoublyLinkedList<Job> JobList;

private:
	static	status_t			_WorkerEntry(void* data);
	static	void				_Worker();
	static	void				_Finish(Job* job);

private:
	static	const int32			kMaxWorkers = 4;
	static	const size_t		kMaxPendingPerWorker = 1024 * 1024;

	static	mutex				sLock;
	static	ConditionVariable	sJobAdded;
	static	JobList				sJobs;
	static	thread_id			sWorkers[kMaxWorkers];
	static	int32				sWorkerCount;
	static	size_t				sPendingSize;
		// of what no worker has taken yet
	static	bool				sTerminating;
};


#endif	// PARALLEL_READER_H
