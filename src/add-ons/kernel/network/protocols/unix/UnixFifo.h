/*
 * Copyright 2008, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */
#ifndef UNIX_FIFO_H
#define UNIX_FIFO_H

#include <Referenceable.h>

#include <condition_variable.h>
#include <lock.h>
#include <util/AutoLock.h>
#include <util/DoublyLinkedList.h>

#include <net_buffer.h>


#define UNIX_FIFO_SHUTDOWN_READ		1
#define UNIX_FIFO_SHUTDOWN_WRITE	2

#define UNIX_FIFO_SHUTDOWN			(B_ERRORS_END + 1)
	// error code returned by Read()/Write()

#define UNIX_FIFO_MINIMAL_CAPACITY	1024
#define UNIX_FIFO_MAXIMAL_CAPACITY	(128 * 1024)


enum class UnixFifoType {
	Stream,
	Datagram
};


struct ring_buffer;

class UnixFifo;

class UnixRequest : public DoublyLinkedListLinkImpl<UnixRequest> {
public:
	UnixRequest(const iovec* vecs, size_t count,
			ancillary_data_container* ancillaryData,
			struct sockaddr_storage* address, bool clone = false);

	off_t TotalSize() const			{ return fTotalSize; }
	off_t BytesTransferred() const	{ return fBytesTransferred; }
	off_t BytesRemaining() const	{ return fTotalSize - fBytesTransferred; }

	void AddBytesTransferred(size_t size);
	void TakeBackBytesTransferred(size_t size)
		{ fBytesTransferred -= size; }
		// what could not be queued in the end; the request is over then
	bool GetCurrentChunk(void*& data, size_t& size);

	ancillary_data_container* AncillaryData() const	 { return fAncillaryData; }
	void AddAncillaryData(ancillary_data_container* data);
	status_t CloneAncillaryData(ancillary_data_container* data);
	void UnsetAncillaryData();

	struct sockaddr_storage* Address() const	{ return fAddress; }
	bool IsClone() const			{ return fClone; }

	off_t Pending() const			{ return fPending; }
	void SetPending(off_t pending)	{ fPending = pending; }
		// how much of the FIFO's data or space the request still lays claim to

private:
	const iovec*					fVecs;
	size_t							fVecCount;
	ancillary_data_container*		fAncillaryData;
	off_t							fTotalSize;
	off_t							fBytesTransferred;
	off_t							fPending;
	size_t							fVecIndex;
	size_t							fVecOffset;
	struct sockaddr_storage*		fAddress;
	bool							fClone;
};


class UnixBufferQueue {
public:
	UnixBufferQueue(size_t capacity, UnixFifoType type);
	~UnixBufferQueue();

	size_t	Readable() const;
	size_t	Writable() const;

	status_t Read(UnixFifo& fifo, UnixRequest& request);
	status_t Write(UnixFifo& fifo, UnixRequest& request);

	size_t Capacity() const				{ return fCapacity; }
	status_t SetCapacity(size_t capacity);

private:
	size_t _PrepareWrite(UnixFifo& fifo, size_t size);
	status_t _CopyFrom(size_t position, uint8* data, size_t size);
	status_t _CopyTo(size_t position, const uint8* data, size_t size);
	void _AdvanceAncillaryData(size_t bytes, UnixRequest* request);

private:
	struct AncillaryDataEntry : DoublyLinkedListLinkImpl<AncillaryDataEntry> {
		ancillary_data_container*	data;
		size_t						offset;
	};

	typedef DoublyLinkedList<AncillaryDataEntry> AncillaryDataList;

	struct DatagramEntry : DoublyLinkedListLinkImpl<DatagramEntry> {
		struct sockaddr_storage	address;
		size_t	size;
	};

	typedef DoublyLinkedList<DatagramEntry> DatagramList;

	ring_buffer*		fBuffer;
		// NULL before the first write, grows up to fCapacity
	size_t				fCapacity;
	AncillaryDataList	fAncillaryData;
	DatagramList		fDatagrams;
	UnixFifoType		fType;
};


class UnixFifo final : public BReferenceable {
public:
	UnixFifo(size_t capacity, UnixFifoType type);
	~UnixFifo();

	bool Lock()
	{
		return mutex_lock(&fLock) == B_OK;
	}

	void Unlock()
	{
		mutex_unlock(&fLock);
	}

	void Shutdown(uint32 shutdown);

	bool IsReadShutdown() const
	{
		return (fShutdown & UNIX_FIFO_SHUTDOWN_READ);
	}

	bool IsWriteShutdown() const
	{
		return (fShutdown & UNIX_FIFO_SHUTDOWN_WRITE);
	}

	ssize_t Read(const iovec* vecs, size_t vecCount,
		ancillary_data_container** _ancillaryData,
		struct sockaddr_storage* address, bigtime_t timeout, bool peek);
	ssize_t Write(const iovec* vecs, size_t vecCount,
		ancillary_data_container* ancillaryData,
		const struct sockaddr_storage* address, bigtime_t timeout);

	size_t Readable() const;
	size_t Writable() const;

	status_t SetBufferCapacity(size_t capacity);

	// for UnixBufferQueue, while it is reading or writing
	void SetReadPending(UnixRequest& request, off_t size);
	void SetWritePending(UnixRequest& request, off_t size);
	bool WaitForReader();
	void DataAdded();
	void SpaceAdded();

private:
	typedef DoublyLinkedList<UnixRequest> RequestList;

private:
	status_t _Read(UnixRequest& request, bigtime_t timeout);
	status_t _Write(UnixRequest& request, bigtime_t timeout);
	status_t _WriteNonBlocking(UnixRequest& request);
	status_t _ReadBuffer(UnixRequest& request);
	status_t _WriteBuffer(UnixRequest& request);
	void _WaitForCopy();
	size_t _MinimumWritableSize(const UnixRequest& request) const;

private:
	mutex				fLock;
	UnixBufferQueue		fBuffer;
	RequestList			fReaders;
	RequestList			fWriters;
	off_t				fReadRequested;
	off_t				fWriteRequested;
	ConditionVariable	fReadCondition;
	ConditionVariable	fWriteCondition;
	uint32				fShutdown;
	UnixFifoType		fType;

	// The first reader and the first writer may release the lock while they
	// copy. Until they are done, they own the buffer's data they announced to
	// take, and its free space, respectively.
	bool				fReaderActive;
	bool				fWriterActive;
	int32				fCopyWaiters;
	ConditionVariable	fCopyCondition;
};


typedef AutoLocker<UnixFifo> UnixFifoLocker;


#endif	// UNIX_FIFO_H
