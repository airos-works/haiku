/*
 * Copyright 2008, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */

#include "UnixFifo.h"

#include <new>

#include <AutoDeleter.h>

#include <net_stack.h>
#include <util/ring_buffer.h>

#include "unix.h"


#define UNIX_FIFO_DEBUG_LEVEL	0
#define UNIX_DEBUG_LEVEL		UNIX_FIFO_DEBUG_LEVEL
#include "UnixDebug.h"


static const size_t kInitialBufferAllocation = 4096;
	// including the ring_buffer itself


// #pragma mark - UnixRequest


UnixRequest::UnixRequest(const iovec* vecs, size_t count,
		ancillary_data_container* ancillaryData,
		struct sockaddr_storage* address, bool clone)
	:
	fVecs(vecs),
	fVecCount(count),
	fAncillaryData(ancillaryData),
	fTotalSize(0),
	fBytesTransferred(0),
	fVecIndex(0),
	fVecOffset(0),
	fAddress(address),
	fClone(clone)
{
	for (size_t i = 0; i < fVecCount; i++)
		fTotalSize += fVecs[i].iov_len;
}


void
UnixRequest::AddBytesTransferred(size_t size)
{
	fBytesTransferred += size;

	// also adjust the current iovec index/offset
	while (fVecIndex < fVecCount
			&& fVecs[fVecIndex].iov_len - fVecOffset <= size) {
		size -= fVecs[fVecIndex].iov_len - fVecOffset;
		fVecIndex++;
		fVecOffset = 0;
	}

	if (fVecIndex < fVecCount)
		fVecOffset += size;
}


bool
UnixRequest::GetCurrentChunk(void*& data, size_t& size)
{
	while (fVecIndex < fVecCount
			&& fVecOffset >= fVecs[fVecIndex].iov_len) {
		fVecIndex++;
		fVecOffset = 0;
	}
	if (fVecIndex >= fVecCount)
		return false;

	data = (uint8*)fVecs[fVecIndex].iov_base + fVecOffset;
	size = fVecs[fVecIndex].iov_len - fVecOffset;
	return true;
}


void
UnixRequest::UnsetAncillaryData()
{
	fAncillaryData = NULL;
}


void
UnixRequest::AddAncillaryData(ancillary_data_container* data)
{
	if (fAncillaryData != NULL) {
		gStackModule->move_ancillary_data(data, fAncillaryData);
		gStackModule->delete_ancillary_data_container(data);
	} else
		fAncillaryData = data;
}


status_t
UnixRequest::CloneAncillaryData(ancillary_data_container* data)
{
	if (fAncillaryData == NULL) {
		fAncillaryData = gStackModule->create_ancillary_data_container();
		if (fAncillaryData == NULL)
			return B_NO_MEMORY;
	}

	return gStackModule->clone_ancillary_data(data, fAncillaryData);
}


// #pragma mark - UnixBufferQueue


UnixBufferQueue::UnixBufferQueue(size_t capacity, UnixFifoType type)
	:
	fBuffer(NULL),
	fCapacity(capacity),
	fType(type)
{
	// the capacity may come from a socket option, so keep it within the
	// same limits SetBufferCapacity() uses
	if (fCapacity > UNIX_FIFO_MAXIMAL_CAPACITY)
		fCapacity = UNIX_FIFO_MAXIMAL_CAPACITY;
	else if (fCapacity < UNIX_FIFO_MINIMAL_CAPACITY)
		fCapacity = UNIX_FIFO_MINIMAL_CAPACITY;
}


UnixBufferQueue::~UnixBufferQueue()
{
	while (AncillaryDataEntry* entry = fAncillaryData.RemoveHead()) {
		gStackModule->delete_ancillary_data_container(entry->data);
		delete entry;
	}

	delete_ring_buffer(fBuffer);
}


size_t
UnixBufferQueue::Readable() const
{
	return fBuffer != NULL ? ring_buffer_readable(fBuffer) : 0;
}


size_t
UnixBufferQueue::Writable() const
{
	const size_t readable = Readable();
	return fCapacity > readable ? fCapacity - readable : 0;
}


/*!	Makes room for \a size more bytes, as far as the capacity allows, and
	returns how many can be written now.
	The buffer starts small and grows when it is needed: most connections only
	ever carry short messages, many none at all in one direction, and the
	buffers took 137 KB of kernel memory for each.
*/
size_t
UnixBufferQueue::_PrepareWrite(size_t size)
{
	size = min_c(size, Writable());

	const size_t available
		= fBuffer != NULL ? ring_buffer_writable(fBuffer) : 0;
	if (available >= size)
		return size;

	const size_t readable = Readable();
	size_t allocation = kInitialBufferAllocation;
	while (allocation - sizeof(ring_buffer) < readable + size)
		allocation *= 2;

	ring_buffer* newBuffer = create_ring_buffer(
		min_c(allocation - sizeof(ring_buffer), fCapacity));
	if (newBuffer == NULL)
		return available;

	if (fBuffer != NULL) {
		ring_buffer_move(newBuffer, readable, fBuffer);
		delete_ring_buffer(fBuffer);
	}
	fBuffer = newBuffer;

	return size;
}


status_t
UnixBufferQueue::Read(UnixRequest& request)
{
	bool user = gStackModule->is_syscall();

	size_t readable = Readable();
	const bool clone = request.IsClone();
	const bool datagram = fType == UnixFifoType::Datagram;
	void* data;
	size_t size;

	DatagramEntry* datagramEntry = NULL;
	if (fType == UnixFifoType::Datagram) {
		datagramEntry = fDatagrams.Head();
		if (datagramEntry == NULL)
			return B_ERROR;

		if (datagramEntry->size > readable)
			TRACE("UnixBufferQueue::Read(): expected to read a datagram of size %lu, "
				"but only %lu bytes are readable\n", datagramEntry->size, readable);
		else
			readable = datagramEntry->size;
	} else if (AncillaryDataEntry* entry = fAncillaryData.Head()) {
		// A stream read must not take the ancillary data of more than one
		// write, as on Linux (unix_stream_read_generic() stops once it has
		// detached an skb's descriptors), which IPC users such as Ladybird's
		// LibIPC rely on. Entry offsets are relative to the previous entry
		// (see Write()), so if this read reaches the head entry, stop where
		// the next entry's data begin.
		if (readable > entry->offset) {
			AncillaryDataEntry* next = fAncillaryData.GetNext(entry);
			if (next != NULL && readable - entry->offset > next->offset)
				readable = entry->offset + next->offset;
		}
	}

	while (readable > 0 && request.GetCurrentChunk(data, size)) {
		if (size > readable)
			size = readable;

		// A datagram stays in the buffer until all of it could be copied.
		ssize_t bytesRead;
		if (user) {
			if (clone || datagram) {
				bytesRead = ring_buffer_user_peek(fBuffer, request.BytesTransferred(),
					(uint8*)data, size);
			} else {
				bytesRead = ring_buffer_user_read(fBuffer, (uint8*)data, size);
			}
		} else {
			if (clone || datagram) {
				bytesRead = ring_buffer_peek(fBuffer, request.BytesTransferred(),
					(uint8*)data, size);
			} else {
				bytesRead = ring_buffer_read(fBuffer, (uint8*)data, size);
			}
		}
		if (bytesRead < 0)
			return bytesRead;
		if (bytesRead == 0)
			return B_ERROR;

		if (clone || datagram) {
			// Clone, respectively attach ancillary data afterwards
		} else if (AncillaryDataEntry* entry = fAncillaryData.Head()) {
			// Adjust ancillary data entry offsets, respectively attach the ones
			// that belong to the read data to the request.
			size_t offsetDelta = bytesRead;
			while (entry != NULL && offsetDelta > entry->offset) {
				// entry data have been read -- add ancillary data to request
				fAncillaryData.RemoveHead();
				offsetDelta -= entry->offset;
				request.AddAncillaryData(entry->data);
				delete entry;

				entry = fAncillaryData.Head();
			}

			if (entry != NULL)
				entry->offset -= offsetDelta;
		}

		request.AddBytesTransferred(bytesRead);
		readable -= bytesRead;
	}

	if (!clone && datagram) {
		const size_t datagramSize = request.BytesTransferred() + readable;

		fDatagrams.RemoveHead();

		if (request.Address() != NULL)
			memcpy(request.Address(), &datagramEntry->address, sizeof(datagramEntry->address));
		delete datagramEntry;

		if (datagramSize > 0)
			ring_buffer_flush(fBuffer, datagramSize);

		size_t offsetDelta = datagramSize;
		AncillaryDataEntry* entry = fAncillaryData.Head();
		while (entry != NULL && offsetDelta > entry->offset) {
			fAncillaryData.RemoveHead();
			offsetDelta -= entry->offset;
			if (request.BytesTransferred() > 0)
				request.AddAncillaryData(entry->data);
			else
				gStackModule->delete_ancillary_data_container(entry->data);
			delete entry;

			entry = fAncillaryData.Head();
		}

		if (entry != NULL)
			entry->offset -= offsetDelta;

		// for MSG_TRUNC on atomic sockets
		request.AddBytesTransferred(readable);
	}

	if (clone) {
		AncillaryDataEntry* entry = fAncillaryData.Head();
		size_t offsetDelta = request.BytesTransferred();
		while (entry != NULL && offsetDelta > entry->offset) {
			// offsets are relative to the previous entry, as in the read path
			offsetDelta -= entry->offset;
			request.CloneAncillaryData(entry->data);
			entry = fAncillaryData.GetNext(entry);
		}
		if (fType == UnixFifoType::Datagram && request.Address() != NULL)
			memcpy(request.Address(), &datagramEntry->address, sizeof(datagramEntry->address));
	}


	return B_OK;
}


status_t
UnixBufferQueue::Write(UnixRequest& request)
{
	bool user = gStackModule->is_syscall();

	const size_t requested = min_c((size_t)request.BytesRemaining(),
		Writable());
	size_t writable = _PrepareWrite(requested);
	if (writable == 0 && requested > 0)
		return B_NO_MEMORY;

	void* data;
	size_t size;

	DatagramEntry* datagramEntry = NULL;
	ObjectDeleter<DatagramEntry> datagramEntryDeleter;
	if (fType == UnixFifoType::Datagram) {
		datagramEntry = new(std::nothrow) DatagramEntry;
		if (datagramEntry == NULL)
			return B_NO_MEMORY;

		datagramEntryDeleter.SetTo(datagramEntry);
		if (request.Address() != NULL)
			memcpy(&datagramEntry->address, request.Address(), sizeof(datagramEntry->address));
		datagramEntry->size = request.TotalSize();

		// UnixFifo has checked that the capacity allows for it
		if (writable < datagramEntry->size) {
			TRACE("UnixBufferQueue::Write(): not enough space for"
				"datagram of size %lu (%lu bytes left)\n", datagramEntry->size, writable);
			return B_NO_MEMORY;
		}
	}

	// If the request has ancillary data create an entry first.
	AncillaryDataEntry* ancillaryEntry = NULL;
	ObjectDeleter<AncillaryDataEntry> ancillaryEntryDeleter;
	if (writable > 0 && request.AncillaryData() != NULL) {
		ancillaryEntry = new(std::nothrow) AncillaryDataEntry;
		if (ancillaryEntry == NULL)
			return B_NO_MEMORY;

		ancillaryEntryDeleter.SetTo(ancillaryEntry);
		ancillaryEntry->data = request.AncillaryData();
		ancillaryEntry->offset = Readable();

		// The offsets are relative to the previous entry.
		AncillaryDataList::Iterator it = fAncillaryData.GetIterator();
		while (AncillaryDataEntry* entry = it.Next())
			ancillaryEntry->offset -= entry->offset;
			// TODO: This is inefficient when the list is long. Rather also
			// store and maintain the absolute offset of the last queued entry.
	}

	// write as much as we can
	status_t error = B_OK;
	while (writable > 0 && request.GetCurrentChunk(data, size)) {
		if (size > writable)
			size = writable;

		ssize_t bytesWritten;
		if (user)
			bytesWritten = ring_buffer_user_write(fBuffer, (uint8*)data, size);
		else
			bytesWritten = ring_buffer_write(fBuffer, (uint8*)data, size);

		if (bytesWritten <= 0) {
			error = bytesWritten < 0 ? bytesWritten : B_ERROR;
			break;
		}

		request.AddBytesTransferred(bytesWritten);
		writable -= bytesWritten;
	}

	if (error != B_OK && fType == UnixFifoType::Datagram) {
		// A datagram is queued as a whole, or not at all: take back what has
		// been copied. The caller keeps the ancillary data.
		if (fBuffer != NULL)
			fBuffer->in -= request.BytesTransferred();
		return error;
	}

	if (ancillaryEntry != NULL && request.BytesTransferred() > 0) {
		fAncillaryData.Add(ancillaryEntry);
		ancillaryEntryDeleter.Detach();
		request.UnsetAncillaryData();
	}

	if (fType == UnixFifoType::Datagram) {
		fDatagrams.Add(datagramEntry);
		datagramEntryDeleter.Detach();
	}

	return error;
}


status_t
UnixBufferQueue::SetCapacity(size_t capacity)
{
	if (capacity < Readable())
		return B_OK;

	// The buffer grows when it is written to. One that is too large already
	// stays, only as much of it as was asked for is used.
	fCapacity = capacity;

	return B_OK;
}


// #pragma mark -


UnixFifo::UnixFifo(size_t capacity, UnixFifoType type)
	:
	fBuffer(capacity, type),
	fReaders(),
	fWriters(),
	fReadRequested(0),
	fWriteRequested(0),
	fShutdown(0),
	fType(type)

{
	fReadCondition.Init(this, "unix fifo read");
	fWriteCondition.Init(this, "unix fifo write");
	mutex_init(&fLock, "unix fifo");
}


UnixFifo::~UnixFifo()
{
	mutex_destroy(&fLock);
}


void
UnixFifo::Shutdown(uint32 shutdown)
{
	TRACE("[%" B_PRId32 "] %p->UnixFifo::Shutdown(0x%" B_PRIx32 ")\n",
		find_thread(NULL), this, shutdown);

	fShutdown |= shutdown;

	if (shutdown != 0) {
		// Shutting down either end also effects the other, so notify both.
		fReadCondition.NotifyAll();
		fWriteCondition.NotifyAll();
	}
}


ssize_t
UnixFifo::Read(const iovec* vecs, size_t vecCount,
	ancillary_data_container** _ancillaryData,
	struct sockaddr_storage* address, bigtime_t timeout, bool peek)
{
	TRACE("[%" B_PRId32 "] %p->UnixFifo::Read(%p, %ld, %" B_PRIdBIGTIME ") %d\n",
		find_thread(NULL), this, vecs, vecCount, timeout, peek);

	if (IsReadShutdown() && fBuffer.Readable() == 0)
		RETURN_ERROR(UNIX_FIFO_SHUTDOWN);

	UnixRequest request(vecs, vecCount, NULL, address, peek);
	fReaders.Add(&request);
	fReadRequested += request.TotalSize();

	status_t error = _Read(request, timeout);

	bool firstInQueue = fReaders.Head() == &request;
	fReaders.Remove(&request);
	fReadRequested -= request.TotalSize();

	if (firstInQueue && !fReaders.IsEmpty()
			&& (fBuffer.Readable() > 0 || fShutdown != 0)) {
		// There's more to read, other readers, and we were first in the queue.
		// So we need to notify the others. The same goes for the end of the
		// stream: Shutdown() has woken them, but they still had to wait for us.
		fReadCondition.NotifyAll();
	}

	if (request.BytesTransferred() > 0 && !fWriters.IsEmpty()
			&& !IsWriteShutdown()) {
		// We read something and there are writers. Notify them
		fWriteCondition.NotifyAll();
	}

	*_ancillaryData = request.AncillaryData();

	// (a datagram is transferred as a whole, or not at all)
	if (request.BytesTransferred() > 0
		&& (error == B_OK || fType == UnixFifoType::Stream)) {
		if (request.BytesTransferred() > SSIZE_MAX)
			RETURN_ERROR(SSIZE_MAX);
		RETURN_ERROR((ssize_t)request.BytesTransferred());
	}

	RETURN_ERROR(error);
}


ssize_t
UnixFifo::Write(const iovec* vecs, size_t vecCount,
	ancillary_data_container* ancillaryData,
	const struct sockaddr_storage* address, bigtime_t timeout)
{
	TRACE("[%" B_PRId32 "] %p->UnixFifo::Write(%p, %ld, %p, %" B_PRIdBIGTIME
		")\n", find_thread(NULL), this, vecs, vecCount, ancillaryData,
		timeout);

	if (IsWriteShutdown())
		RETURN_ERROR(UNIX_FIFO_SHUTDOWN);

	if (IsReadShutdown())
		RETURN_ERROR(EPIPE);

	UnixRequest request(vecs, vecCount, ancillaryData,
		(struct sockaddr_storage*)address);
	fWriters.Add(&request);
	fWriteRequested += request.TotalSize();

	status_t error = _Write(request, timeout);

	bool firstInQueue = fWriters.Head() == &request;
	fWriters.Remove(&request);
	fWriteRequested -= request.TotalSize();

	if (firstInQueue && !fWriters.IsEmpty()
			&& (fBuffer.Writable() > 0 || fShutdown != 0)) {
		// There's more space for writing, other writers, and we were first in
		// the queue. So we need to notify the others, also if nobody will ever
		// read what they want to write.
		fWriteCondition.NotifyAll();
	}

	if (request.BytesTransferred() > 0 && !fReaders.IsEmpty()
			&& !IsReadShutdown()) {
		// We've written something and there are readers. Notify them.
		fReadCondition.NotifyAll();
	}

	// (a datagram is transferred as a whole, or not at all)
	if (request.BytesTransferred() > 0
		&& (error == B_OK || fType == UnixFifoType::Stream)) {
		if (request.BytesTransferred() > SSIZE_MAX)
			RETURN_ERROR(SSIZE_MAX);
		RETURN_ERROR((ssize_t)request.BytesTransferred());
	}

	RETURN_ERROR(error);
}


size_t
UnixFifo::Readable() const
{
	size_t readable = fBuffer.Readable();
	return (off_t)readable > fReadRequested ? readable - fReadRequested : 0;
}


size_t
UnixFifo::Writable() const
{
	size_t writable = fBuffer.Writable();
	return (off_t)writable > fWriteRequested ? writable - fWriteRequested : 0;
}


status_t
UnixFifo::SetBufferCapacity(size_t capacity)
{
	// check against allowed minimal/maximal value
	if (capacity > UNIX_FIFO_MAXIMAL_CAPACITY)
		capacity = UNIX_FIFO_MAXIMAL_CAPACITY;
	else if (capacity < UNIX_FIFO_MINIMAL_CAPACITY)
		capacity = UNIX_FIFO_MINIMAL_CAPACITY;

	size_t oldCapacity = fBuffer.Capacity();
	if (capacity == oldCapacity)
		return B_OK;

	// set capacity
	status_t error = fBuffer.SetCapacity(capacity);
	if (error != B_OK)
		return error;

	// wake up waiting writers, if the capacity increased
	if (!fWriters.IsEmpty() && !IsWriteShutdown())
		fWriteCondition.NotifyAll();

	return B_OK;
}


status_t
UnixFifo::_Read(UnixRequest& request, bigtime_t timeout)
{
	// wait for the request to reach the front of the queue
	if (fReaders.Head() != &request && timeout == 0)
		RETURN_ERROR(B_WOULD_BLOCK);

	while (fReaders.Head() != &request
		&& !(IsReadShutdown() && fBuffer.Readable() == 0)) {
		ConditionVariableEntry entry;
		fReadCondition.Add(&entry);

		mutex_unlock(&fLock);
		status_t error = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT,
			timeout);
		mutex_lock(&fLock);

		if (error != B_OK)
			RETURN_ERROR(error);
	}

	if (fBuffer.Readable() == 0) {
		if (IsReadShutdown())
			RETURN_ERROR(UNIX_FIFO_SHUTDOWN);

		if (IsWriteShutdown())
			RETURN_ERROR(0);

		if (timeout == 0)
			RETURN_ERROR(B_WOULD_BLOCK);
	}

	// wait for any data to become available
// TODO: Support low water marks!
	while (fBuffer.Readable() == 0
			&& !IsReadShutdown() && !IsWriteShutdown()) {
		ConditionVariableEntry entry;
		fReadCondition.Add(&entry);

		mutex_unlock(&fLock);
		status_t error = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT,
			timeout);
		mutex_lock(&fLock);

		if (error != B_OK)
			RETURN_ERROR(error);
	}

	if (fBuffer.Readable() == 0) {
		if (IsReadShutdown())
			RETURN_ERROR(UNIX_FIFO_SHUTDOWN);
		if (IsWriteShutdown())
			RETURN_ERROR(0);
	}

	RETURN_ERROR(fBuffer.Read(request));
}


status_t
UnixFifo::_Write(UnixRequest& request, bigtime_t timeout)
{
	if (timeout == 0)
		RETURN_ERROR(_WriteNonBlocking(request));

	// wait for the request to reach the front of the queue
	while (fWriters.Head() != &request && !IsWriteShutdown()) {
		ConditionVariableEntry entry;
		fWriteCondition.Add(&entry);

		mutex_unlock(&fLock);
		status_t error = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT,
			timeout);
		mutex_lock(&fLock);

		if (error != B_OK)
			RETURN_ERROR(error);
	}

	if (IsWriteShutdown())
		RETURN_ERROR(UNIX_FIFO_SHUTDOWN);

	if (IsReadShutdown())
		RETURN_ERROR(EPIPE);

	if (request.TotalSize() == 0)
		return 0;

	status_t error = B_OK;
	const size_t minimumWrite = _MinimumWritableSize(request);

	while (error == B_OK && request.BytesRemaining() > 0) {
		// wait for any space to become available
		while (error == B_OK && fBuffer.Writable() < minimumWrite
				&& !IsWriteShutdown() && !IsReadShutdown()) {
			ConditionVariableEntry entry;
			fWriteCondition.Add(&entry);

			mutex_unlock(&fLock);
			error = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT, timeout);
			mutex_lock(&fLock);

			if (error != B_OK)
				RETURN_ERROR(error);
		}

		if (IsWriteShutdown())
			RETURN_ERROR(UNIX_FIFO_SHUTDOWN);

		if (IsReadShutdown())
			RETURN_ERROR(EPIPE);

		// write as much as we can
		error = fBuffer.Write(request);

		if (request.BytesTransferred() >= (ssize_t)minimumWrite)
			break;
	}

	RETURN_ERROR(error);
}


status_t
UnixFifo::_WriteNonBlocking(UnixRequest& request)
{
	// We need to be first in queue and space should be available right now,
	// otherwise we need to fail.
	if (fWriters.Head() != &request || fBuffer.Writable() < _MinimumWritableSize(request))
		RETURN_ERROR(B_WOULD_BLOCK);

	if (request.TotalSize() == 0)
		return 0;

	// Write as much as we can.
	RETURN_ERROR(fBuffer.Write(request));
}


size_t
UnixFifo::_MinimumWritableSize(const UnixRequest& request) const
{
	switch (fType) {
		case UnixFifoType::Datagram:
			return request.TotalSize();
		case UnixFifoType::Stream:
		default:
			return 1;
	}
}
