/*
 * Copyright 2006-2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */


#include "BufferQueue.h"

#include <KernelExport.h>
#include <arpa/inet.h>

#include <kernel.h>


//#define TRACE_BUFFER_QUEUE
#ifdef TRACE_BUFFER_QUEUE
#	define TRACE(x) dprintf x
#else
#	define TRACE(x)
#endif

#if DEBUG_TCP_BUFFER_QUEUE
#	define VERIFY() Verify(DEBUG_TCP_BUFFER_QUEUE > 1);
#else
#	define VERIFY() ;
#endif


static const size_t kMaxMergedSize = 1600;
	// what fits into a buffer that has a single block of memory; two buffers
	// that are smaller together are merged

static const size_t kMinQueueMemory = 64 * 1024;
	// what a queue may always take, no matter what the others do
static const size_t kReserveSize = 16 * 1024;
	// a queue asks for this much at once, as sMemory is shared by all CPUs

int64 BufferQueue::sMemory = 0;
int64 BufferQueue::sMemoryTight = INT64_MAX;
int64 BufferQueue::sMemoryLimit = INT64_MAX;


BufferQueue::BufferQueue(size_t maxBytes)
	:
	fMaxBytes(maxBytes),
	fNumBytes(0),
	fMemory(0),
	fReserved(0),
	fContiguousBytes(0),
	fFirstSequence(0),
	fLastSequence(0),
	fPushPointer(0),
	fGetHint(NULL)
{
}


BufferQueue::~BufferQueue()
{
	// free up any buffers left in the queue

	fGetHint = NULL;
	net_buffer *buffer;
	while ((buffer = fList.RemoveHead()) != NULL) {
		gBufferModule->free(buffer);
	}

	fMemory = 0;
	_UpdateReserved();
}


/*!	Sets the limits for the memory of all connections together, by the memory
	of the machine. From a sixteenth of it on, connections share what there is:
	buffers stop growing, windows get smaller, and data that arrives ahead of
	its turn is dropped. From an eighth on, each queue can only have
	kMinQueueMemory, and at half as much again no new connections are accepted.
	Every connection can go on with that, if slowly.
*/
/*static*/ void
BufferQueue::InitMemoryLimits()
{
	system_info info;
	if (get_system_info(&info) != B_OK)
		return;

	const int64 memory = (int64)info.max_pages * B_PAGE_SIZE;
	sMemoryTight = memory / 16;
	sMemoryLimit = memory / 8;
}


/*static*/ bool
BufferQueue::IsMemoryTight()
{
	return atomic_get64(&sMemory) > sMemoryTight;
}


/*static*/ bool
BufferQueue::IsMemoryExhausted()
{
	return atomic_get64(&sMemory) > sMemoryLimit;
}


/*static*/ bool
BufferQueue::CanAddConnection()
{
	return atomic_get64(&sMemory) <= sMemoryLimit + sMemoryLimit / 2;
}


/*static*/ void
BufferQueue::DumpMemory()
{
	kprintf("memory of all queues: %" B_PRId64 " KB (tight at %" B_PRId64
		" KB, limit %" B_PRId64 " KB)\n", sMemory / 1024, sMemoryTight / 1024,
		sMemoryLimit / 1024);
}


/*!	How much data the queue should hold: Size(), but less when all connections
	together take much memory. It is never less than the \a minimum, or what the
	application waits for would not come.
*/
size_t
BufferQueue::CurrentSize(size_t minimum) const
{
	const int64 memory = atomic_get64(&sMemory);
	if (memory <= sMemoryTight)
		return fMaxBytes;

	return min_c(fMaxBytes, max_c(minimum,
		(size_t)(memory > sMemoryLimit ? 16 * 1024 : 65535)));
}


/*!	Whether the buffers take so much more memory than the size of the queue
	allows for that nothing should be added. This is not the case for any
	segment sizes a peer normally sends, as small ones are merged: the worst of
	those take less than six times their size.
	Data that is next \a inSequence gets a higher limit, so that there is always
	room for the segment that closes a gap and lets the rest be read. As long as
	there is nothing to read, it is never refused: reading could not make room
	(SO_RCVBUF may have shrunk the queue below what waits behind the gap).
	The same goes for the memory of all queues together, as long as the queue can
	hold the \a minimum the application waits for.
*/
bool
BufferQueue::MemoryExceeded(bool inSequence, size_t minimum) const
{
	if (inSequence && fContiguousBytes == 0)
		return false;

	const size_t limit = 4 * fMaxBytes + 256 * 1024;
	if (fMemory > (inSequence ? 2 * limit : limit))
		return true;

	if (fMemory <= kMinQueueMemory)
		return false;
	if (inSequence)
		return fContiguousBytes >= minimum && IsMemoryExhausted();
	return IsMemoryTight();
}


/*!	Adds the data of \a buffer, which follows on the last one's, to that one,
	and frees \a buffer. Every buffer takes at least 2.5 KB, no matter how small
	it is; without this, a queue of single bytes took 3,000 times its size, and
	sending or reading it went through a list of as many buffers.
	Returns false if they are too large together; nothing is changed then.
*/
bool
BufferQueue::_Merge(net_buffer* buffer)
{
	net_buffer* last = fList.Last();
	if (last == NULL || buffer->size > kMaxMergedSize)
		return false;

	if (gBufferModule->append_to_free_space(last, buffer) != B_OK) {
		if (last->size + buffer->size > kMaxMergedSize)
			return false;

		// The data of the last buffer belongs to another one, too (on a local
		// connection, to the sender's), or is not in one piece.
		net_buffer* merged = gBufferModule->duplicate(last);
		if (merged == NULL)
			return false;
		if (gBufferModule->append_to_free_space(merged, buffer) != B_OK) {
			gBufferModule->free(merged);
			return false;
		}

		merged->sequence = last->sequence;
		if (fGetHint == last)
			fGetHint = merged;
		fList.Remove(last);
		_Free(last);
		fList.Add(merged);
		_Charge(merged);
	}

	gBufferModule->free(buffer);
	return true;
}


void
BufferQueue::_Charge(net_buffer* buffer)
{
	buffer->queue_memory = gBufferModule->memory_size(buffer);
	fMemory += buffer->queue_memory;
	_UpdateReserved();
}


void
BufferQueue::_UpdateReserved()
{
	if (fMemory > fReserved || fReserved - fMemory > 2 * kReserveSize
		|| fMemory == 0) {
		const size_t reserved = ROUNDUP(fMemory, kReserveSize);
		if (reserved != fReserved) {
			atomic_add64(&sMemory, (int64)reserved - (int64)fReserved);
			fReserved = reserved;
		}
	}
}


/*!	Frees a \a buffer that was removed from the list. */
void
BufferQueue::_Free(net_buffer* buffer)
{
	fMemory -= buffer->queue_memory;
	_UpdateReserved();
	gBufferModule->free(buffer);
}


void
BufferQueue::SetMaxBytes(size_t maxBytes)
{
	fMaxBytes = maxBytes;
}


void
BufferQueue::SetInitialSequence(tcp_sequence sequence)
{
	TRACE(("BufferQueue@%p::SetInitialSequence(%" B_PRIu32 ")\n", this,
		sequence.Number()));

	fFirstSequence = fLastSequence = sequence;
}



void
BufferQueue::Add(net_buffer *buffer)
{
	Add(buffer, fLastSequence);
}


void
BufferQueue::Add(net_buffer *buffer, tcp_sequence sequence)
{
	TRACE(("BufferQueue@%p::Add(buffer %p, size %" B_PRIu32 ", sequence %"
		B_PRIu32 ")\n", this, buffer, buffer->size, sequence.Number()));
	TRACE(("  in: first: %" B_PRIu32 ", last: %" B_PRIu32 ", num: %lu, cont: "
		"%lu\n", fFirstSequence.Number(), fLastSequence.Number(), fNumBytes,
		fContiguousBytes));
	VERIFY();

	if (tcp_sequence(sequence + buffer->size) <= fFirstSequence
		|| buffer->size == 0) {
		// This buffer does not contain any data of interest
		gBufferModule->free(buffer);
		return;
	}
	if (sequence < fFirstSequence) {
		// this buffer contains data that is already long gone - trim it
		gBufferModule->remove_header(buffer,
			(fFirstSequence - sequence).Number());
		sequence = fFirstSequence;
	}

	if (fList.IsEmpty() || sequence >= fLastSequence) {
		// we usually just add the buffer to the end of the queue
		const uint32 size = buffer->size;
		if (sequence != fLastSequence || !_Merge(buffer)) {
			fList.Add(buffer);
			buffer->sequence = sequence.Number();
			_Charge(buffer);
		}

		if (sequence == fLastSequence
			&& fLastSequence - fFirstSequence == fNumBytes) {
			// there is no hole in the buffer, we can make the whole buffer
			// available
			fContiguousBytes += size;
		}

		fLastSequence = sequence + size;
		fNumBytes += size;

		TRACE(("  out0: first: %" B_PRIu32 ", last: %" B_PRIu32 ", num: %"
			B_PRIuSIZE ", cont: %" B_PRIuSIZE "\n",	fFirstSequence.Number(),
			fLastSequence.Number(), fNumBytes, fContiguousBytes));
		VERIFY();
		return;
	}

	if (fLastSequence < sequence + buffer->size)
		fLastSequence = sequence + buffer->size;

	// buffers may be removed or inserted below
	fGetHint = NULL;

	// find the place where to insert the buffer into the queue

	SegmentList::ReverseIterator iterator = fList.GetReverseIterator();
	net_buffer *previous = NULL;
	net_buffer *next = NULL;
	while ((previous = iterator.Next()) != NULL) {
		if (sequence >= previous->sequence) {
			// The new fragment can be inserted after this one
			break;
		}

		next = previous;
	}

	// check if we have duplicate data, and remove it if that is the case
	if (previous != NULL) {
		if (sequence == previous->sequence) {
			// we already have at least part of this data - ignore new data
			// whenever it makes sense (because some TCP implementations send
			// bogus data when probing the window)
			if (previous->size >= buffer->size) {
				gBufferModule->free(buffer);
				buffer = NULL;
			} else {
				fList.Remove(previous);
				fNumBytes -= previous->size;
				_Free(previous);
			}
		} else if (tcp_sequence(previous->sequence + previous->size)
				>= sequence + buffer->size) {
			// We already know this data
			gBufferModule->free(buffer);
			buffer = NULL;
		} else if (tcp_sequence(previous->sequence + previous->size)
				> sequence) {
			// We already have the first part of this buffer
			gBufferModule->remove_header(buffer,
				(previous->sequence + previous->size - sequence).Number());
			sequence = previous->sequence + previous->size;
		}
	}

	// "next" always starts at or after the buffer sequence
	ASSERT(next == NULL || buffer == NULL || next->sequence >= sequence);

	while (buffer != NULL && next != NULL
		&& tcp_sequence(sequence + buffer->size) > next->sequence) {
		// we already have at least part of this data
		if (tcp_sequence(next->sequence + next->size)
				<= sequence + buffer->size) {
			net_buffer *remove = next;
			next = (net_buffer *)next->link.next;

			fList.Remove(remove);
			fNumBytes -= remove->size;
			_Free(remove);
		} else if (tcp_sequence(next->sequence) > sequence) {
			// We have the end of this buffer already
			gBufferModule->remove_trailer(buffer,
				(sequence + buffer->size - next->sequence).Number());
		} else {
			// We already have this data
			gBufferModule->free(buffer);
			buffer = NULL;
		}
	}

	if (buffer == NULL) {
		TRACE(("  out1: first: %" B_PRIu32 ", last: %" B_PRIu32 ", num: %"
			B_PRIuSIZE ", cont: %" B_PRIuSIZE "\n", fFirstSequence.Number(),
			fLastSequence.Number(), fNumBytes, fContiguousBytes));
		VERIFY();
		return;
	}

	fList.InsertBefore(next, buffer);
	buffer->sequence = sequence.Number();
	_Charge(buffer);
	fNumBytes += buffer->size;

	// we might need to update the number of bytes available

	if (fLastSequence - fFirstSequence == fNumBytes)
		fContiguousBytes = fNumBytes;
	else if (fFirstSequence + fContiguousBytes == sequence) {
		// the complicated case: the new segment may have connected almost all
		// buffers in the queue (but not all, or the above would be true)

		do {
			fContiguousBytes += buffer->size;

			buffer = (struct net_buffer *)buffer->link.next;
		} while (buffer != NULL
			&& fFirstSequence + fContiguousBytes == buffer->sequence);
	}

	TRACE(("  out2: first: %" B_PRIu32 ", last: %" B_PRIu32 ", num: %lu, cont: "
		"%lu\n", fFirstSequence.Number(), fLastSequence.Number(), fNumBytes,
		fContiguousBytes));
	VERIFY();
}


/*!	Removes all data in the queue up to the \a sequence number as specified.

	NOTE: If there are missing segments in the buffers to be removed,
	fContiguousBytes is not maintained correctly!
*/
status_t
BufferQueue::RemoveUntil(tcp_sequence sequence)
{
	TRACE(("BufferQueue@%p::RemoveUntil(sequence %" B_PRIu32 ")\n", this,
		sequence.Number()));
	VERIFY();

	if (sequence < fFirstSequence)
		return B_OK;

	SegmentList::Iterator iterator = fList.GetIterator();
	tcp_sequence lastRemoved = fFirstSequence;
	net_buffer *buffer = NULL;
	while ((buffer = iterator.Next()) != NULL && buffer->sequence < sequence) {
		ASSERT(lastRemoved == buffer->sequence);
			// This assures that the queue has no holes, and fContiguousBytes
			// is maintained correctly.

		if (sequence >= buffer->sequence + buffer->size) {
			// remove this buffer completely
			if (buffer == fGetHint)
				fGetHint = NULL;
			iterator.Remove();
			fNumBytes -= buffer->size;

			fContiguousBytes -= buffer->size;
			lastRemoved = buffer->sequence + buffer->size;
			_Free(buffer);
		} else {
			// remove the header as far as needed
			size_t size = (sequence - buffer->sequence).Number();
			gBufferModule->remove_header(buffer, size);

			buffer->sequence += size;
			fNumBytes -= size;
			fContiguousBytes -= size;
			break;
		}
	}

	if (fList.IsEmpty())
		fFirstSequence = fLastSequence;
	else
		fFirstSequence = fList.Head()->sequence;

	VERIFY();
	return B_OK;
}


/*!	Clones the requested data in the buffer queue into the provided \a buffer.
*/
status_t
BufferQueue::Get(net_buffer *buffer, tcp_sequence sequence, size_t bytes)
{
	TRACE(("BufferQueue@%p::Get(sequence %" B_PRIu32 ", bytes %lu)\n", this,
		sequence.Number(), bytes));
	VERIFY();

	if (bytes == 0)
		return B_OK;

	if (sequence >= fLastSequence || sequence < fFirstSequence) {
		// we don't have the requested data
		return B_BAD_VALUE;
	}
	if (tcp_sequence(sequence + bytes) > fLastSequence)
		bytes = (fLastSequence - sequence).Number();

	size_t bytesLeft = bytes;

	// find first buffer matching the sequence, from where the last range
	// started if this one starts at or after it

	net_buffer *source = fGetHint;
	if (source == NULL || sequence < tcp_sequence(source->sequence))
		source = fList.First();
	while (source != NULL
		&& !(sequence < source->sequence + source->size))
		source = fList.GetNext(source);
	fGetHint = source;

	if (source == NULL)
		panic("we should have had that data...");
	if (tcp_sequence(source->sequence) > sequence) {
		panic("source %p, sequence = %" B_PRIu32 " (%" B_PRIu32 ")\n", source,
			source->sequence, sequence.Number());
	}

	// clone the data

	uint32 offset = (sequence - source->sequence).Number();

	while (source != NULL && bytesLeft > 0) {
		size_t size = min_c(source->size - offset, bytesLeft);
		status_t status = gBufferModule->append_cloned(buffer, source, offset,
			size);
		if (status < B_OK)
			return status;

		bytesLeft -= size;
		offset = 0;
		source = fList.GetNext(source);
	}

	VERIFY();
	return B_OK;
}


/*!	Creates a new buffer containing \a bytes bytes from the start of the
	buffer queue. If \a remove is \c true, the data is removed from the
	queue, if not, the data is cloned from the queue.
*/
status_t
BufferQueue::Get(size_t bytes, bool remove, net_buffer **_buffer)
{
	if (bytes > Available())
		bytes = Available();

	if (bytes == 0) {
		// we don't need to create a buffer when there is no data
		*_buffer = NULL;
		return B_OK;
	}

	net_buffer *buffer = fList.First();
	size_t bytesLeft = bytes;
	ASSERT(buffer != NULL);

	if (!remove || buffer->size > bytes) {
		// we need a new buffer
		buffer = gBufferModule->create(256);
		if (buffer == NULL)
			return B_NO_MEMORY;
	} else {
		// we can reuse this buffer
		bytesLeft -= buffer->size;
		fFirstSequence += buffer->size;

		if (buffer == fGetHint)
			fGetHint = NULL;
		fList.Remove(buffer);
		fMemory -= buffer->queue_memory;
	}

	// clone/copy the remaining data

	SegmentList::Iterator iterator = fList.GetIterator();
	net_buffer *source = NULL;
	status_t status = B_OK;
	while (bytesLeft > 0 && (source = iterator.Next()) != NULL) {
		size_t size = min_c(source->size, bytesLeft);
		status = gBufferModule->append_cloned(buffer, source, 0, size);
		if (status < B_OK)
			break;

		bytesLeft -= size;

		if (!remove)
			continue;

		// remove either the whole buffer or only the part we cloned

		fFirstSequence += size;

		if (size == source->size) {
			if (source == fGetHint)
				fGetHint = NULL;
			iterator.Remove();
			_Free(source);
		} else {
			gBufferModule->remove_header(source, size);
			source->sequence += size;
		}
	}

	if (remove && buffer->size) {
		fNumBytes -= buffer->size;
		fContiguousBytes -= buffer->size;
	}

	// We always return what we got, or else we would lose data
	if (status < B_OK && buffer->size == 0) {
		// We could not remove any bytes from the buffer, so
		// let this call fail.
		gBufferModule->free(buffer);
		VERIFY();
		return status;
	}

	*_buffer = buffer;
	VERIFY();
	return B_OK;
}


size_t
BufferQueue::Available(tcp_sequence sequence) const
{
	if (sequence > (fFirstSequence + fContiguousBytes).Number())
		return 0;

	return (fContiguousBytes + fFirstSequence - sequence).Number();
}


void
BufferQueue::SetPushPointer()
{
	if (fList.IsEmpty())
		fPushPointer = 0;
	else
		fPushPointer = fList.Tail()->sequence + fList.Tail()->size;
}


int
BufferQueue::PopulateSackInfo(tcp_sequence sequence, int maxSackCount,
	tcp_sack* sacks)
{
	SegmentList::ReverseIterator iterator = fList.GetReverseIterator();
	net_buffer* buffer = iterator.Next();

	int sackCount = 0;
	TRACE(("BufferQueue::PopulateSackInfo() %" B_PRIu32 "\n",
		sequence.Number()));
	while (buffer != NULL && buffer->sequence > sequence) {
		if (buffer->sequence + buffer->size < sacks[sackCount].left_edge) {
			if (sackCount + 1 == maxSackCount)
				break;
			++sackCount;
			sacks[sackCount].left_edge = buffer->sequence;
			sacks[sackCount].right_edge = buffer->sequence + buffer->size;
		} else {
			sacks[sackCount].left_edge = buffer->sequence;
			if (sacks[sackCount].right_edge == 0)
				sacks[sackCount].right_edge = buffer->sequence + buffer->size;
		}

		buffer = iterator.Next();
	}

	if (sacks[0].left_edge != 0) {
		for (int i = 0; i <= sackCount; ++i) {
			sacks[i].left_edge = htonl(sacks[i].left_edge);
			sacks[i].right_edge = htonl(sacks[i].right_edge);
		}
		++sackCount;
	}

	return sackCount;
}

#if DEBUG_TCP_BUFFER_QUEUE

/*!	Check the queue's boundary invariants. A full scan is available for
	diagnostics, but doing it on every packet makes a growing queue quadratic.
*/
void
BufferQueue::Verify(bool full) const
{
	ASSERT(Available() == 0 || fList.First() != NULL);
	ASSERT(fContiguousBytes <= fNumBytes);

	if (fList.First() == NULL) {
		ASSERT(fNumBytes == 0);
		ASSERT(fMemory == 0);
		return;
	}
	ASSERT(fList.First()->size > 0);
	ASSERT(fFirstSequence <= fList.First()->sequence);
	ASSERT(fContiguousBytes == 0 || fFirstSequence == fList.First()->sequence);
	ASSERT(fList.Last()->size > 0);
	ASSERT(fLastSequence == fList.Last()->sequence + fList.Last()->size);
	if (!full)
		return;

	SegmentList::ConstIterator iterator = fList.GetIterator();
	size_t numBytes = 0;
	size_t contiguousBytes = 0;
	bool contiguous = true;
	tcp_sequence last = fFirstSequence;

	while (net_buffer* buffer = iterator.Next()) {
		if (contiguous && buffer->sequence == last)
			contiguousBytes += buffer->size;
		else
			contiguous = false;

		ASSERT(last <= buffer->sequence);
		ASSERT(buffer->size > 0);

		numBytes += buffer->size;
		last = buffer->sequence + buffer->size;
	}

	ASSERT(last == fLastSequence);
	ASSERT(contiguousBytes == fContiguousBytes);
	ASSERT(numBytes == fNumBytes);
}


void
BufferQueue::Dump() const
{
	SegmentList::ConstIterator iterator = fList.GetIterator();
	int32 number = 0;
	while (net_buffer* buffer = iterator.Next()) {
		kprintf("      %" B_PRId32 ". buffer %p, sequence %" B_PRIu32
			", size %" B_PRIu32 "\n", ++number, buffer, buffer->sequence,
			buffer->size);
	}
}

#endif	// DEBUG_TCP_BUFFER_QUEUE
