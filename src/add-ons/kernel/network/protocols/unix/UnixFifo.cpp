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

static const size_t kUnlockedCopySize = 4096;
	// from this size on, reader and writer copy at the same time
static const size_t kMaxCopySize = 16384;
	// how much is copied before the other side gets to see it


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
	fPending(0),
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
UnixBufferQueue::_PrepareWrite(UnixFifo& fifo, size_t size)
{
	size_t available;
	while (true) {
		size = min_c(size, Writable());

		available = fBuffer != NULL ? ring_buffer_writable(fBuffer) : 0;
		if (available >= size)
			return size;

		// The buffer cannot be replaced while someone is reading from it. We
		// only have to wait until it has its full size, a few times at most.
		if (!fifo.WaitForReader())
			break;
	}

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


/*!	Copies \a size bytes that begin at \a position from the buffer. */
status_t
UnixBufferQueue::_CopyFrom(size_t position, uint8* data, size_t size)
{
	const size_t upper = min_c(size, fBuffer->size - position);
	const size_t lower = size - upper;

	if (!gStackModule->is_syscall()) {
		memcpy(data, fBuffer->buffer + position, upper);
		memcpy(data + upper, fBuffer->buffer, lower);
		return B_OK;
	}

	if (user_memcpy(data, fBuffer->buffer + position, upper) != B_OK
		|| (lower > 0
			&& user_memcpy(data + upper, fBuffer->buffer, lower) != B_OK))
		return B_BAD_ADDRESS;
	return B_OK;
}


/*!	Copies \a size bytes to \a position in the buffer. */
status_t
UnixBufferQueue::_CopyTo(size_t position, const uint8* data, size_t size)
{
	const size_t upper = min_c(size, fBuffer->size - position);
	const size_t lower = size - upper;

	if (!gStackModule->is_syscall()) {
		memcpy(fBuffer->buffer + position, data, upper);
		memcpy(fBuffer->buffer, data + upper, lower);
		return B_OK;
	}

	if (user_memcpy(fBuffer->buffer + position, data, upper) != B_OK
		|| (lower > 0
			&& user_memcpy(fBuffer->buffer, data + upper, lower) != B_OK))
		return B_BAD_ADDRESS;
	return B_OK;
}


/*!	Adjusts the offsets of the ancillary data after \a bytes have been removed
	from the buffer. What belongs to them is added to the \a request, or
	deleted, if that is \c NULL.
*/
void
UnixBufferQueue::_AdvanceAncillaryData(size_t bytes, UnixRequest* request)
{
	AncillaryDataEntry* entry = fAncillaryData.Head();
	while (entry != NULL && bytes > entry->offset) {
		fAncillaryData.RemoveHead();
		bytes -= entry->offset;
		if (request != NULL)
			request->AddAncillaryData(entry->data);
		else
			gStackModule->delete_ancillary_data_container(entry->data);
		delete entry;

		entry = fAncillaryData.Head();
	}

	if (entry != NULL)
		entry->offset -= bytes;
}


/*!	Reads as much as there is, and the request has room for.
	Larger pieces of a stream are copied with the FIFO unlocked, so that the
	writer can go on meanwhile: only one reader is ever here, the writer does
	not touch the data in the buffer, and the buffer is not replaced until the
	reader is done.
*/
status_t
UnixBufferQueue::Read(UnixFifo& fifo, UnixRequest& request)
{
	const bool clone = request.IsClone();
	const bool stream = fType == UnixFifoType::Stream;
	void* data;
	size_t size;

	DatagramEntry* datagramEntry = NULL;
	if (!stream) {
		datagramEntry = fDatagrams.Head();
		if (datagramEntry == NULL)
			return B_ERROR;
	}

	while (true) {
		size_t readable = stream ? Readable() : datagramEntry->size;
		bool complete = clone || !stream;

		if (AncillaryDataEntry* entry = stream ? fAncillaryData.Head() : NULL) {
			// A stream read must not take the ancillary data of more than one
			// write, as on Linux (unix_stream_read_generic() stops once it has
			// detached an skb's descriptors), which IPC users such as
			// Ladybird's LibIPC rely on. Entry offsets are relative to the
			// previous entry (see Write()), so if this read reaches the head
			// entry, stop where the next entry's data begin.
			if (readable > entry->offset) {
				AncillaryDataEntry* next = fAncillaryData.GetNext(entry);
				if (next != NULL && readable - entry->offset > next->offset)
					readable = entry->offset + next->offset;
				complete = true;
			}
		}

		// Others can have what this request leaves.
		readable = min_c((off_t)readable, request.BytesRemaining());
		if (readable == 0)
			break;
		if (!clone && stream)
			fifo.SetReadPending(request, readable);

		while (readable > 0 && request.GetCurrentChunk(data, size)) {
			size = min_c(size, readable);

			// (the data of a datagram stay in the buffer until all are copied)
			const size_t offset = stream && !clone
				? 0 : request.BytesTransferred();
			const size_t position = (fBuffer->first + offset) % fBuffer->size;

			const bool unlock = stream && !clone && size >= kUnlockedCopySize;
			if (unlock) {
				size = min_c(size, kMaxCopySize);
				fifo.Unlock();
			}

			status_t status = _CopyFrom(position, (uint8*)data, size);

			if (unlock)
				fifo.Lock();
			if (status != B_OK)
				return status;

			request.AddBytesTransferred(size);
			readable -= size;

			if (stream && !clone) {
				ring_buffer_flush(fBuffer, size);
				_AdvanceAncillaryData(size, &request);
				fifo.SetReadPending(request, readable);
				fifo.SpaceAdded();
			}
		}

		// The writer may have added something meanwhile. Do not go on if this
		// could get us the ancillary data of another write.
		if (complete || request.AncillaryData() != NULL)
			break;
	}

	if (!clone && !stream) {
		fDatagrams.RemoveHead();
		if (datagramEntry->size > 0)
			ring_buffer_flush(fBuffer, datagramEntry->size);

		_AdvanceAncillaryData(request.BytesTransferred(), &request);
		const size_t left = datagramEntry->size - request.BytesTransferred();
		if (left > 0) {
			_AdvanceAncillaryData(left, NULL);
			// for MSG_TRUNC on atomic sockets
			request.AddBytesTransferred(left);
		}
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
	}

	if (datagramEntry != NULL) {
		if (request.Address() != NULL) {
			memcpy(request.Address(), &datagramEntry->address,
				sizeof(datagramEntry->address));
		}
		if (!clone)
			delete datagramEntry;
	}

	return B_OK;
}


/*!	Writes as much as there is space for.
	Larger pieces of a stream are copied with the FIFO unlocked, like in Read():
	only one writer is ever here, and no reader looks at the free part of the
	buffer.
*/
status_t
UnixBufferQueue::Write(UnixFifo& fifo, UnixRequest& request)
{
	const bool stream = fType == UnixFifoType::Stream;
	void* data;
	size_t size;

	DatagramEntry* datagramEntry = NULL;
	ObjectDeleter<DatagramEntry> datagramEntryDeleter;
	if (!stream) {
		datagramEntry = new(std::nothrow) DatagramEntry;
		if (datagramEntry == NULL)
			return B_NO_MEMORY;

		datagramEntryDeleter.SetTo(datagramEntry);
		if (request.Address() != NULL)
			memcpy(&datagramEntry->address, request.Address(), sizeof(datagramEntry->address));
		datagramEntry->size = request.TotalSize();
	}

	// If the request has ancillary data create an entry first.
	AncillaryDataEntry* ancillaryEntry = NULL;
	ObjectDeleter<AncillaryDataEntry> ancillaryEntryDeleter;
	if (request.BytesRemaining() > 0 && request.AncillaryData() != NULL) {
		ancillaryEntry = new(std::nothrow) AncillaryDataEntry;
		if (ancillaryEntry == NULL)
			return B_NO_MEMORY;

		ancillaryEntryDeleter.SetTo(ancillaryEntry);
		ancillaryEntry->data = request.AncillaryData();
	}

	status_t error = B_OK;
	while (error == B_OK) {
		// write as much as we can
		if (stream && (request.BytesRemaining() == 0 || Writable() == 0))
			break;

		size_t writable = _PrepareWrite(fifo,
			min_c(request.BytesRemaining(), (off_t)Writable()));

		// UnixFifo has checked that the capacity allows for it
		if (!stream && writable < datagramEntry->size) {
			TRACE("UnixBufferQueue::Write(): not enough space for"
				"datagram of size %lu (%lu bytes left)\n", datagramEntry->size, writable);
			return B_NO_MEMORY;
		}
		if (stream && writable == 0) {
			// (waiting for the reader, the capacity may have changed)
			if (Writable() > 0)
				error = B_NO_MEMORY;
			break;
		}

		// Smaller writes to a stream appear as a whole, too.
		const size_t part = stream ? min_c(writable, kMaxCopySize) : writable;
		fifo.SetWritePending(request, writable);

		size_t written = 0;
			// what is in the buffer, but not part of its data yet
		while (written < part && request.GetCurrentChunk(data, size)) {
			size = min_c(size, part - written);

			// (this stays the same when the reader takes data out of the buffer)
			const size_t position = (fBuffer->first + fBuffer->in + written)
				% fBuffer->size;

			const bool unlock = stream && size >= kUnlockedCopySize;
			if (unlock)
				fifo.Unlock();
			error = _CopyTo(position, (uint8*)data, size);
			if (unlock)
				fifo.Lock();

			// Nothing may follow once the reader has been told that this is the
			// end.
			if (fifo.IsWriteShutdown() || fifo.IsReadShutdown()) {
				request.TakeBackBytesTransferred(written);
				return fifo.IsWriteShutdown() ? UNIX_FIFO_SHUTDOWN : EPIPE;
			}
			if (error != B_OK)
				break;

			request.AddBytesTransferred(size);
			written += size;
		}

		if (!stream) {
			// A datagram is queued as a whole, or not at all. The caller keeps
			// the ancillary data.
			if (error != B_OK)
				return error;
		} else if (written == 0)
			break;

		if (ancillaryEntry != NULL && written > 0) {
			// The offsets are relative to the previous entry.
			ancillaryEntry->offset = Readable();
			AncillaryDataList::Iterator it = fAncillaryData.GetIterator();
			while (AncillaryDataEntry* entry = it.Next())
				ancillaryEntry->offset -= entry->offset;
				// TODO: This is inefficient when the list is long. Rather also
				// store and maintain the absolute offset of the last queued
				// entry.

			fAncillaryData.Add(ancillaryEntry);
			ancillaryEntryDeleter.Detach();
			request.UnsetAncillaryData();
			ancillaryEntry = NULL;
		}

		if (written > 0)
			fBuffer->in += written;
		fifo.SetWritePending(request, writable - written);

		// the reader may have made more space meanwhile
		if (!stream)
			break;
		fifo.DataAdded();
	}

	if (!stream) {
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
	fType(type),
	fReaderActive(false),
	fWriterActive(false),
	fCopyWaiters(0)
{
	fReadCondition.Init(this, "unix fifo read");
	fWriteCondition.Init(this, "unix fifo write");
	fCopyCondition.Init(this, "unix fifo copy");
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
	if (!peek)
		SetReadPending(request, request.TotalSize());

	status_t error = _Read(request, timeout);

	bool firstInQueue = fReaders.Head() == &request;
	fReaders.Remove(&request);
	SetReadPending(request, 0);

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
	SetWritePending(request, request.TotalSize());

	status_t error = _Write(request, timeout);

	bool firstInQueue = fWriters.Head() == &request;
	fWriters.Remove(&request);
	SetWritePending(request, 0);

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


/*!	Sets what the \a request will still take from the FIFO. What is there
	beyond that is Readable() for others.
*/
void
UnixFifo::SetReadPending(UnixRequest& request, off_t size)
{
	fReadRequested += size - request.Pending();
	request.SetPending(size);
}


/*!	Sets what the \a request will still write to the FIFO. */
void
UnixFifo::SetWritePending(UnixRequest& request, off_t size)
{
	fWriteRequested += size - request.Pending();
	request.SetPending(size);
}


/*!	If a reader is copying from the buffer without the lock, waits for it.
	Returns whether that was the case. The lock was released then.
*/
bool
UnixFifo::WaitForReader()
{
	if (!fReaderActive)
		return false;

	_WaitForCopy();
	return true;
}


/*!	The writer added data, and has not finished yet. If the first reader is
	waiting, it can start.
*/
void
UnixFifo::DataAdded()
{
	if (!fReaderActive && !fReaders.IsEmpty())
		fReadCondition.NotifyAll();
}


/*!	The reader made space, and has not finished yet. If the first writer is
	waiting, it can start.
*/
void
UnixFifo::SpaceAdded()
{
	if (!fWriterActive && !fWriters.IsEmpty())
		fWriteCondition.NotifyAll();
}


/*!	Waits until a reader or writer is done with the buffer. This takes as long
	as copying the data does, like waiting for the lock.
*/
void
UnixFifo::_WaitForCopy()
{
	ConditionVariableEntry entry;
	fCopyCondition.Add(&entry);
	fCopyWaiters++;

	mutex_unlock(&fLock);
	entry.Wait();
	mutex_lock(&fLock);

	fCopyWaiters--;
}


status_t
UnixFifo::_ReadBuffer(UnixRequest& request)
{
	fReaderActive = true;
	status_t status = fBuffer.Read(*this, request);
	fReaderActive = false;

	if (fCopyWaiters > 0)
		fCopyCondition.NotifyAll();
	return status;
}


status_t
UnixFifo::_WriteBuffer(UnixRequest& request)
{
	fWriterActive = true;
	status_t status = fBuffer.Write(*this, request);
	fWriterActive = false;

	if (fCopyWaiters > 0)
		fCopyCondition.NotifyAll();
	return status;
}


status_t
UnixFifo::_Read(UnixRequest& request, bigtime_t timeout)
{
	// The first reader may have released the lock while it is copying. It takes
	// no longer than that, so also those who don't want to wait for data wait.
	while (timeout == 0 && fReaders.Head() != &request && fReaderActive)
		_WaitForCopy();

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

	RETURN_ERROR(_ReadBuffer(request));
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
		error = _WriteBuffer(request);

		if (request.BytesTransferred() >= (ssize_t)minimumWrite)
			break;
	}

	RETURN_ERROR(error);
}


status_t
UnixFifo::_WriteNonBlocking(UnixRequest& request)
{
	// (see _Read())
	while (fWriters.Head() != &request && fWriterActive)
		_WaitForCopy();

	if (IsWriteShutdown())
		RETURN_ERROR(UNIX_FIFO_SHUTDOWN);
	if (IsReadShutdown())
		RETURN_ERROR(EPIPE);

	// We need to be first in queue and space should be available right now,
	// otherwise we need to fail.
	if (fWriters.Head() != &request || fBuffer.Writable() < _MinimumWritableSize(request))
		RETURN_ERROR(B_WOULD_BLOCK);

	if (request.TotalSize() == 0)
		return 0;

	// Write as much as we can.
	status_t error = _WriteBuffer(request);
	if (error == B_OK && request.BytesTransferred() == 0) {
		// the capacity was reduced meanwhile
		error = B_WOULD_BLOCK;
	}
	RETURN_ERROR(error);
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
