/*
 * Copyright 2001-2025, Axel Dörfler, axeld@pinc-software.de.
 * This file may be used under the terms of the MIT License.
 */


//! Transaction and logging


#include "Journal.h"

#ifndef FS_SHELL
#	include <heap.h>
#endif

#include "Debug.h"
#include "Inode.h"


struct run_array {
	int32		count;
	int32		max_runs;
	block_run	runs[0];

	void Init(int32 blockSize);
	void Add(const block_run& run);

	int32 CountRuns() const { return BFS_ENDIAN_TO_HOST_INT32(count); }
	int32 MaxRuns() const { return BFS_ENDIAN_TO_HOST_INT32(max_runs) - 1; }
		// that -1 accounts for an off-by-one error in Be's BFS implementation
	const block_run& RunAt(int32 i) const { return runs[i]; }

	static int32 MaxRuns(int32 blockSize);
};


//!	A block of the transaction that is written to the log.
struct logged_block {
	off_t		number;
	const void*	data;

	static int Compare(const void* _a, const void* _b);
};


/*!	Writes consecutive blocks into the log area, starting over at its beginning
	when its end is reached. The blocks are collected in a buffer: they can be
	smaller than a page, and lie anywhere in memory, which many drivers can
	only handle by copying them again, in small pieces.
*/
class LogWriter {
public:
							LogWriter(Volume* volume, int32 logSize,
								int32 position, uint8* buffer,
								int32 bufferBlocks);

			//! The next block in the buffer, to be filled by the caller.
			uint8*			NextBlock();
			status_t		Flush();

			int32			Position() const;

private:
			Volume*			fVolume;
			off_t			fLogOffset;
			int32			fLogSize;
			int32			fPosition;
				// of the first block in the buffer, in the log area
			uint8*			fBuffer;
			int32			fBufferBlocks;
			int32			fUsed;
			status_t		fStatus;
				// of the first write that failed
};


class LogEntry : public DoublyLinkedListLinkImpl<LogEntry> {
public:
							LogEntry(Journal* journal, uint32 logStart,
								uint32 length, int64 sequence);
							~LogEntry();

			uint32			Start() const { return fStart; }
			uint32			Length() const { return fLength; }
			int64			Sequence() const { return fSequence; }

			//! All its blocks were written to their places. Whoever sets this
			//! must not use the entry afterwards: it can be deleted at once.
			void			SetWritten() { atomic_set(&fWritten, 1); }
			bool			IsWritten() { return atomic_get(&fWritten) != 0; }

#ifdef BFS_DEBUGGER_COMMANDS
			void			SetTransactionID(int32 id) { fTransactionID = id; }
			int32			TransactionID() const { return fTransactionID; }
#endif

			Journal*		GetJournal() { return fJournal; }

private:
			Journal*		fJournal;
			uint32			fStart;
			uint32			fLength;
			int64			fSequence;
			int32			fWritten;
#ifdef BFS_DEBUGGER_COMMANDS
			int32			fTransactionID;
#endif
};


#if BFS_TRACING && !defined(FS_SHELL) && !defined(_BOOT_MODE)
namespace BFSJournalTracing {

class LogEntry : public AbstractTraceEntry {
public:
	LogEntry(::LogEntry* entry, off_t logPosition, bool started)
		:
		fEntry(entry),
#ifdef BFS_DEBUGGER_COMMANDS
		fTransactionID(entry->TransactionID()),
#endif
		fStart(entry->Start()),
		fLength(entry->Length()),
		fLogPosition(logPosition),
		fStarted(started)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
#ifdef BFS_DEBUGGER_COMMANDS
		out.Print("bfs:j:%s entry %p id %ld, start %lu, length %lu, log %s "
			"%lu\n", fStarted ? "Started" : "Written", fEntry,
			fTransactionID, fStart, fLength,
			fStarted ? "end" : "start", fLogPosition);
#else
		out.Print("bfs:j:%s entry %p start %lu, length %lu, log %s %lu\n",
			fStarted ? "Started" : "Written", fEntry, fStart, fLength,
			fStarted ? "end" : "start", fLogPosition);
#endif
	}

private:
	::LogEntry*	fEntry;
#ifdef BFS_DEBUGGER_COMMANDS
	int32		fTransactionID;
#endif
	uint32		fStart;
	uint32		fLength;
	uint32		fLogPosition;
	bool		fStarted;
};

}	// namespace BFSJournalTracing

#	define T(x) new(std::nothrow) BFSJournalTracing::x;
#else
#	define T(x) ;
#endif


//	#pragma mark -


//	#pragma mark - LogEntry


LogEntry::LogEntry(Journal* journal, uint32 start, uint32 length,
		int64 sequence)
	:
	fJournal(journal),
	fStart(start),
	fLength(length),
	fSequence(sequence),
	fWritten(0)
{
}


LogEntry::~LogEntry()
{
}


//	#pragma mark - run_array


/*!	The run_array's size equals the block size of the BFS volume, so we
	cannot use a (non-overridden) new.
	This makes a freshly allocated run_array ready to run.
*/
void
run_array::Init(int32 blockSize)
{
	memset(this, 0, blockSize);
	count = 0;
	max_runs = HOST_ENDIAN_TO_BFS_INT32(MaxRuns(blockSize));
}


/*!	Adds the block_run to the end of the array. You will have to make sure the
	array is large enough to contain the entry before calling this function.
*/
void
run_array::Add(const block_run& run)
{
	const int32 index = CountRuns();
	runs[index] = run;
	count = HOST_ENDIAN_TO_BFS_INT32(index + 1);
}


/*static*/ int32
run_array::MaxRuns(int32 blockSize)
{
	// For whatever reason, BFS restricts the maximum array size
	uint32 maxCount = (blockSize - sizeof(run_array)) / sizeof(block_run);
	if (maxCount < 128)
		return maxCount;

	return 127;
}


//	#pragma mark - logged_block


/*static*/ int
logged_block::Compare(const void* _a, const void* _b)
{
	const logged_block* a = (const logged_block*)_a;
	const logged_block* b = (const logged_block*)_b;

	return a->number < b->number ? -1 : a->number > b->number ? 1 : 0;
}


//	#pragma mark - LogWriter


LogWriter::LogWriter(Volume* volume, int32 logSize, int32 position,
	uint8* buffer, int32 bufferBlocks)
	:
	fVolume(volume),
	fLogOffset(volume->ToBlock(volume->Log())),
	fLogSize(logSize),
	fPosition(position),
	fBuffer(buffer),
	fBufferBlocks(bufferBlocks),
	fUsed(0),
	fStatus(B_OK)
{
}


uint8*
LogWriter::NextBlock()
{
	if (fUsed == fBufferBlocks || fPosition + fUsed == fLogSize)
		Flush();

	return fBuffer + (fUsed++ << fVolume->BlockShift());
}


//!	Returns an error if this or an earlier write failed.
status_t
LogWriter::Flush()
{
	if (fUsed == 0)
		return fStatus;

	const size_t size = (size_t)fUsed << fVolume->BlockShift();
	ssize_t written = write_pos(fVolume->Device(),
		(fLogOffset + fPosition) << fVolume->BlockShift(), fBuffer, size);
	if (written != (ssize_t)size) {
		status_t status = written < 0 ? errno : B_IO_ERROR;
		FATAL(("could not write log area: %s!\n", strerror(status)));
		if (fStatus == B_OK)
			fStatus = status;
	}

	fPosition = Position();
	fUsed = 0;
	return fStatus;
}


/*!	Where the next block will be written. An entry can end exactly at the end
	of the log; the next one, and so the log end, is then at its beginning.
*/
int32
LogWriter::Position() const
{
	return (fPosition + fUsed) % fLogSize;
}


//	#pragma mark - Journal


/*!	How long finished transactions may stay in memory only. The log is
	otherwise written when the batch of them gets large, or when no block was
	changed for two seconds (TRANSACTION_IDLE); a volume that sees a small
	change every second or so (a log file, a download) would keep everything
	done on it meanwhile out of the log for hours.
*/
static const bigtime_t kMaxUnwrittenTime = 5000000;

/*!	The size of the buffer that is always there to write the log, so that this
	works without memory. It is also enough for the usual fsync().
*/
static const size_t kLogBufferSize = 64 * 1024;

//!	The size of the buffer for a large transaction, if there is memory.
static const size_t kLargeLogBufferSize = 512 * 1024;


/*!	I/O is done directly from the buffer if it starts at a page. This does not
	wait for memory: there might be none before the log is written.
*/
static uint8*
allocate_log_buffer(size_t size)
{
#ifdef FS_SHELL
	return (uint8*)malloc(size);
#else
	// (the kernel heap returns whole pages for this size; asking for the
	// alignment would create an area each time)
	return (uint8*)malloc_etc(ROUNDUP(size, B_PAGE_SIZE),
		HEAP_DONT_WAIT_FOR_MEMORY);
#endif
}


Journal::Journal(Volume* volume)
	:
	fVolume(volume),
	fOwner(NULL),
	fLogSize(volume->Log().Length()),
	fMaxTransactionSize(fLogSize / 2 - 5),
	fUsed(0),
	fUnwrittenTransactions(0),
	fUnwrittenSince(0),
	fIdleFlushRequested(0),
	fDurableLogStart(volume->LogStart()),
	fFlushWorks(0),
	fSuperBlockUncertain(false),
	fCommitUncertain(false),
	fNextEntrySequence(1),
	fFirstEntrySequence(1),
	fTransactionID(0),
	fHasSubtransaction(false),
	fEndPending(false),
	fSeparateSubTransactions(false)
{
	recursive_lock_init(&fLock, "bfs journal");
	mutex_init(&fEntriesLock, "bfs journal entries");
#ifdef FS_SHELL
	fLogBuffer = allocate_log_buffer(kLogBufferSize);
#else
	// (this one can wait for memory)
	fLogBuffer = (uint8*)malloc(kLogBufferSize);
#endif

	fLogFlusherSem = create_sem(0, "bfs log flusher");
	fLogFlusher = spawn_kernel_thread(&Journal::_LogFlusher, "bfs log flusher",
		B_NORMAL_PRIORITY, this);
	if (fLogFlusher > 0)
		resume_thread(fLogFlusher);
}


Journal::~Journal()
{
	// Stop the log flusher first: it may wait for the journal lock
	sem_id logFlusher = fLogFlusherSem;
	fLogFlusherSem = -1;
	delete_sem(logFlusher);
	wait_for_thread(fLogFlusher, NULL);

	FlushLogAndBlocks();

	free(fLogBuffer);
	recursive_lock_destroy(&fLock);
	mutex_destroy(&fEntriesLock);
}


status_t
Journal::InitCheck()
{
	return fLogBuffer != NULL ? B_OK : B_NO_MEMORY;
}


/*!	\brief Does a very basic consistency check of the run array.
	It will check the maximum run count as well as if all of the runs fall
	within a the volume.
*/
status_t
Journal::_CheckRunArray(const run_array* array)
{
	int32 maxRuns = run_array::MaxRuns(fVolume->BlockSize()) - 1;
		// the -1 works around an off-by-one bug in Be's BFS implementation,
		// same as in run_array::MaxRuns()
	if (array->MaxRuns() != maxRuns
		|| array->CountRuns() > maxRuns
		|| array->CountRuns() <= 0) {
		dprintf("run count: %d, array max: %d, max runs: %d\n",
			(int)array->CountRuns(), (int)array->MaxRuns(), (int)maxRuns);
		FATAL(("Log entry has broken header!\n"));
		return B_ERROR;
	}

	for (int32 i = 0; i < array->CountRuns(); i++) {
		if (fVolume->ValidateBlockRun(array->RunAt(i)) != B_OK)
			return B_ERROR;
	}

	PRINT(("Log entry has %" B_PRId32 " entries\n", array->CountRuns()));
	return B_OK;
}


/*!	Replays an entry in the log.
	\a _start points to the entry in the log, and will be bumped to the next
	one if replaying succeeded.
*/
status_t
Journal::_ReplayRunArray(int32* _start)
{
	PRINT(("ReplayRunArray(start = %" B_PRId32 ")\n", *_start));

	off_t logOffset = fVolume->ToBlock(fVolume->Log());
	off_t firstBlockNumber = *_start % fLogSize;

	CachedBlock cachedArray(fVolume);

	status_t status = cachedArray.SetTo(logOffset + firstBlockNumber);
	if (status != B_OK)
		return status;

	const run_array* array = (const run_array*)cachedArray.Block();
	if (_CheckRunArray(array) < B_OK)
		return B_BAD_DATA;

	// First pass: check integrity of the blocks in the run array

	CachedBlock cached(fVolume);

	firstBlockNumber = (firstBlockNumber + 1) % fLogSize;
	off_t blockNumber = firstBlockNumber;
	int32 blockSize = fVolume->BlockSize();

	for (int32 index = 0; index < array->CountRuns(); index++) {
		const block_run& run = array->RunAt(index);

		off_t offset = fVolume->ToOffset(run);
		for (int32 i = 0; i < run.Length(); i++) {
			status = cached.SetTo(logOffset + blockNumber);
			if (status != B_OK)
				RETURN_ERROR(status);

			// TODO: eventually check other well known offsets, like the
			// root and index dirs
			if (offset == 0) {
				// This log entry writes over the superblock - check if
				// it's valid!
				if (Volume::CheckSuperBlock(cached.Block()) != B_OK) {
					FATAL(("Log contains invalid superblock!\n"));
					RETURN_ERROR(B_BAD_DATA);
				}
			}

			blockNumber = (blockNumber + 1) % fLogSize;
			offset += blockSize;
		}
	}

	// Second pass: write back its blocks

	blockNumber = firstBlockNumber;
	int32 count = 1;

	for (int32 index = 0; index < array->CountRuns(); index++) {
		const block_run& run = array->RunAt(index);
		INFORM(("replay block run %u:%u:%u in log at %" B_PRIdOFF "!\n",
			(int)run.AllocationGroup(), run.Start(), run.Length(), blockNumber));

		off_t offset = fVolume->ToOffset(run);
		for (int32 i = 0; i < run.Length(); i++) {
			status = cached.SetTo(logOffset + blockNumber);
			if (status != B_OK)
				RETURN_ERROR(status);

			ssize_t written = write_pos(fVolume->Device(), offset,
				cached.Block(), blockSize);
			if (written != blockSize)
				RETURN_ERROR(B_IO_ERROR);

			blockNumber = (blockNumber + 1) % fLogSize;
			offset += blockSize;
			count++;
		}
	}

	*_start += count;
	return B_OK;
}


/*!	Replays all log entries - this will put the disk into a
	consistent and clean state, if it was not correctly unmounted
	before.
	This method is called by Journal::InitCheck() if the log start
	and end pointer don't match.
*/
status_t
Journal::ReplayLog()
{
	// TODO: this logic won't work whenever the size of the pending transaction
	//	equals the size of the log (happens with the original BFS only)
	// Older versions could store a log end equal to the log size (when an
	// entry ended exactly at the end of the log), so compare positions
	// modulo the log size.
	if (fLogSize == 0) {
		// Only a damaged or crafted disk has a log of zero blocks; it can
		// neither be replayed nor written. Volume::Mount() then mounts the
		// volume read-only.
		return B_BAD_DATA;
	}
	int32 logEnd = fVolume->LogEnd() % fLogSize;
	if ((int32)(fVolume->LogStart() % fLogSize) == logEnd)
		return B_OK;

	INFORM(("Replay log, disk was not correctly unmounted...\n"));

	if (fVolume->SuperBlock().flags != SUPER_BLOCK_DISK_DIRTY) {
		INFORM(("log_start and log_end differ, but disk is marked clean - "
			"trying to replay log...\n"));
	}

	if (fVolume->IsReadOnly())
		return B_READ_ONLY_DEVICE;

	int32 start = fVolume->LogStart() % fLogSize;
	int32 lastStart = -1;
	while (true) {
		// stop if the log is completely flushed
		if (start == logEnd)
			break;

		if (start == lastStart) {
			// strange, flushing the log hasn't changed the log_start pointer
			return B_ERROR;
		}
		lastStart = start;

		status_t status = _ReplayRunArray(&start);
		if (status != B_OK) {
			FATAL(("replaying log entry from %d failed: %s\n", (int)start,
				strerror(status)));
			return B_ERROR;
		}
		start = start % fLogSize;
	}

	PRINT(("replaying worked fine!\n"));

	// The blocks must be on the medium before the log no longer has them.
	status_t status = _FlushDriveCache();
	if (status != B_OK)
		return status;

	fVolume->SuperBlock().log_start = HOST_ENDIAN_TO_BFS_INT64(logEnd);
	fVolume->SuperBlock().log_end = HOST_ENDIAN_TO_BFS_INT64(logEnd);
	fVolume->LogStart() = logEnd;
	fVolume->LogEnd() = logEnd;
	fVolume->SuperBlock().flags = HOST_ENDIAN_TO_BFS_INT32(
		SUPER_BLOCK_DISK_CLEAN);

	status = fVolume->WriteSuperBlock();
	if (status == B_OK && _FlushDriveCache() == B_OK)
		fDurableLogStart = logEnd;
	return status;
}


size_t
Journal::CurrentTransactionSize() const
{
	if (_HasSubTransaction()) {
		return cache_blocks_in_sub_transaction(fVolume->BlockCache(),
			fTransactionID);
	}

	return cache_blocks_in_main_transaction(fVolume->BlockCache(),
		fTransactionID);
}


bool
Journal::CurrentTransactionTooLarge() const
{
	return CurrentTransactionSize() >= fLogSize;
}


/*!	Makes the drive write its own cache: what was written to it before is on
	the medium afterwards.
	Many devices (and disk images) do not know this, and there is no common
	error that says so. Only when it has worked before, a failure means that
	something is wrong.
*/
status_t
Journal::_FlushDriveCache()
{
	if (ioctl(fVolume->Device(), B_FLUSH_DRIVE_CACHE) == 0) {
		atomic_set(&fFlushWorks, 1);
		return B_OK;
	}
	if (atomic_get(&fFlushWorks) == 0)
		return B_OK;

	status_t status = errno;
	FATAL(("could not flush the drive's cache: %s!\n", strerror(status)));
	return status != B_OK ? status : B_IO_ERROR;
}


/*!	After the superblock with a new log end could not be written, it is not
	known which one the medium has. If it is the new one, the place of the
	entry must not be used again before that is put right.
*/
status_t
Journal::_RestoreSuperBlock()
{
	mutex_lock(&fEntriesLock);
	status_t status = fVolume->WriteSuperBlock();
	mutex_unlock(&fEntriesLock);

	if (status == B_OK)
		status = _FlushDriveCache();
	if (status == B_OK)
		fSuperBlockUncertain = false;
	return status;
}


/*!	Whether what was written to the log is on the medium for certain. If it was
	not, this tries to flush the drive's cache once more.
*/
status_t
Journal::_CommitError()
{
	if (!fCommitUncertain)
		return B_OK;

	return _MakeLogStartDurable();
}


/*!	Makes sure that a crash does not replay the entries before the present log
	start anymore: their place in the log, and what they freed, can be used
	again. The journal must be locked.
*/
status_t
Journal::_MakeLogStartDurable()
{
	mutex_lock(&fEntriesLock);
	const int32 logStart = fVolume->LogStart();
	const int64 firstEntry = fFirstEntrySequence;
	mutex_unlock(&fEntriesLock);

	status_t status = _FlushDriveCache();
	if (status != B_OK)
		return status;

	fDurableLogStart = logStart;
	fCommitUncertain = false;
	fVolume->Allocator().LogEntriesRemoved(firstEntry);
	return B_OK;
}


/*!	Like FreeLogBlocks(), but as the superblock on the medium has it. */
uint32
Journal::_DurableFreeLogBlocks() const
{
	return fDurableLogStart <= fVolume->LogEnd()
		? fLogSize - fVolume->LogEnd() + fDurableLogStart
		: fDurableLogStart - fVolume->LogEnd();
}


/*!	This is a callback function that is called by the cache, whenever
	all blocks of a transaction have been flushed to disk.
	This lets us keep track of completed transactions. Note, the transactions
	may not be completed in the order they were written.

	It is called by the block cache's notifier thread, which others wait for
	with their journal locked. It must not wait for a disk, nor for a lock
	someone has while waiting for a disk: when this volume is an image file on
	another one, that needs the other volume's journal. _RemoveWrittenEntries()
	does the rest.
*/
/*static*/ void
Journal::_TransactionWritten(int32 transactionID, int32 event, void* _logEntry)
{
	LogEntry* logEntry = (LogEntry*)_logEntry;

	PRINT(("Log entry %p has been finished, transaction ID = %" B_PRId32 "\n",
		logEntry, transactionID));

	Journal* journal = logEntry->GetJournal();

	logEntry->SetWritten();
	release_sem(journal->fLogFlusherSem);
}


/*!	Takes the finished entries at the start of the log out of it. The log
	flusher does this soon after an entry was finished; who needs it done calls
	this after the block cache was synced. The journal needs not be locked.
*/
status_t
Journal::_RemoveWrittenEntries()
{
	int64 lastWritten = 0;

	mutex_lock(&fEntriesLock);
	LogEntry* entry = fEntries.First();
	while (entry != NULL && entry->IsWritten()) {
		lastWritten = entry->Sequence();
		entry = fEntries.GetNext(entry);
	}
	mutex_unlock(&fEntriesLock);

	if (lastWritten == 0)
		return B_OK;

	// The drive may still have the blocks of these entries only in its cache,
	// and could write the superblock first. If this fails, they stay in the
	// log, and the next one to come here tries it again.
	status_t status = _FlushDriveCache();
	if (status != B_OK)
		return status;

	// Update the superblock, and change the disk's state, if necessary. This
	// needs the lock, too: _CommitTransaction() changes the same fields.

	mutex_lock(&fEntriesLock);

	bool removed = false;
	while ((entry = fEntries.First()) != NULL
		&& entry->Sequence() <= lastWritten) {
		T(LogEntry(entry, fVolume->SuperBlock().LogStart(), false));

		fUsed -= entry->Length();
		fEntries.Remove(entry);
		delete entry;
		removed = true;
	}

	// (someone else may have done it meanwhile)
	if (removed)
		status = _UpdateLogStart();

	mutex_unlock(&fEntriesLock);

	if (status != B_OK) {
		// The entries stay in the log on the medium, where they do no harm.
		// The next one that is finished, or a full log, tries it again.
		FATAL(("could not move the log start: %s\n", strerror(status)));
	}
	return status;
}


/*!	Tries to get more than \a blocks free blocks in the log, if there are not
	enough. The journal must be locked.
*/
status_t
Journal::_FreeLogSpace(uint32 blocks)
{
	if (blocks < FreeLogBlocks())
		return B_OK;

	// There may be finished entries the log flusher did not get to yet
	status_t status = _RemoveWrittenEntries();
	if (status == B_OK && blocks < FreeLogBlocks())
		return B_OK;

	status = cache_sync_transaction(fVolume->BlockCache(), fTransactionID);
	if (status == B_OK)
		status = _RemoveWrittenEntries();
	return status;
}


/*!	Lets the log start with the first entry that is not finished yet. The blocks
	of those before it must be on the medium, and fEntriesLock be held.
*/
status_t
Journal::_UpdateLogStart()
{
	disk_super_block& superBlock = fVolume->SuperBlock();
	const int64 oldLogStart = superBlock.log_start;
	const int32 oldFlags = superBlock.flags;

	LogEntry* first = fEntries.First();
	superBlock.log_start = HOST_ENDIAN_TO_BFS_INT64(first != NULL
		? first->Start() % fLogSize : fVolume->LogEnd());
	if (superBlock.log_start == superBlock.log_end)
		superBlock.flags = HOST_ENDIAN_TO_BFS_INT32(SUPER_BLOCK_DISK_CLEAN);

	status_t status = fVolume->WriteSuperBlock();
	if (status != B_OK) {
		superBlock.log_start = oldLogStart;
		superBlock.flags = oldFlags;
		return status;
	}

	fVolume->LogStart() = superBlock.LogStart();
	fFirstEntrySequence = first != NULL
		? first->Sequence() : fNextEntrySequence;
	return B_OK;
}


/*!	Listens to TRANSACTION_IDLE events, and flushes the log when that happens */
/*static*/ void
Journal::_TransactionIdle(int32 transactionID, int32 event, void* _journal)
{
	// The current transaction seems to be idle - flush it. (We can't do this
	// in this thread, as flushing the log can produce new transaction events.)
	Journal* journal = (Journal*)_journal;
	atomic_set(&journal->fIdleFlushRequested, 1);
	release_sem(journal->fLogFlusherSem);
}


/*!	Writes the log when the current transaction is idle, and when finished
	transactions have waited in memory for kMaxUnwrittenTime. Also takes the
	entries out of the log whose blocks have been written.
*/
/*static*/ status_t
Journal::_LogFlusher(void* _journal)
{
	Journal* journal = (Journal*)_journal;
	while (true) {
		sem_id sem = journal->fLogFlusherSem;
		if (sem < 0)
			break;

		// The time is read without the lock: it is only a hint, _FlushLog()
		// looks again with the lock held.
		bigtime_t since = atomic_get64(&journal->fUnwrittenSince);
		status_t status;
		if (since == 0)
			status = acquire_sem(sem);
		else {
			status = acquire_sem_etc(sem, 1, B_ABSOLUTE_TIMEOUT,
				since + kMaxUnwrittenTime);
		}

		if (status == B_OK) {
			// Finished log entries, the idle notice, or a new batch of
			// transactions that needs a deadline
			journal->_RemoveWrittenEntries();
			if (atomic_get_and_set(&journal->fIdleFlushRequested, 0) != 0)
				journal->_FlushLog(false, false);
		} else if (status == B_TIMED_OUT) {
			since = atomic_get64(&journal->fUnwrittenSince);
			if (since != 0 && system_time() >= since + kMaxUnwrittenTime) {
				// Wait for the lock: a volume that is busy enough to never
				// get idle is the one that needs this.
				journal->_FlushLog(true, false);
			}
		} else if (status != B_INTERRUPTED)
			break;
	}
	return B_OK;
}


/*!	Sets the number of finished transactions that are not in the log yet,
	and when they started to wait. The journal must be locked.
*/
void
Journal::_SetUnwrittenTransactions(int32 count)
{
	bool wasEmpty = fUnwrittenTransactions == 0;
	fUnwrittenTransactions = count;

	if (count == 0)
		atomic_set64(&fUnwrittenSince, 0);
	else if (wasEmpty) {
		atomic_set64(&fUnwrittenSince, system_time());
		// let the log flusher start waiting for it
		release_sem_etc(fLogFlusherSem, 1, B_DO_NOT_RESCHEDULE);
	}
}


/*!	Writes the blocks that are part of current transaction into the log,
	and ends the current transaction.
	If the current transaction is too large to fit into the log, it will
	try to detach an existing sub-transaction.
*/
status_t
Journal::_WriteTransactionToLog()
{
	status_t status = _CommitTransaction();
	if (status != B_OK && fUnwrittenTransactions != 0) {
		// Nothing is lost yet, and the disk may recover: the log flusher tries
		// it again, but not without a pause.
		atomic_set64(&fUnwrittenSince, system_time());
	}
	return status;
}


/*!	Does the work for _WriteTransactionToLog(). When this fails, the
	transaction is still open, with its sub transaction, and the log on the
	medium is as it was.
*/
status_t
Journal::_CommitTransaction()
{
	bool detached = false;

	if (fEndPending) {
		// Nothing was changed since the last entry was written: the log must
		// not fill with copies of it.
		return _EndTransaction(false, NULL);
	}

	if (_TransactionSize() >= fLogSize) {
		// The current transaction won't fit into the log anymore (an entry
		// must leave at least one block free, see below), try to
		// detach the current sub-transaction
		if (_HasSubTransaction() && cache_blocks_in_main_transaction(
				fVolume->BlockCache(), fTransactionID) < (int32)fLogSize - 1) {
			detached = true;
		} else {
			// We created a transaction larger than one we can write back to
			// disk - the only option we have (besides risking disk corruption
			// by writing it back anyway), is to let it fail.
			dprintf("transaction too large (%d blocks, log size %d)!\n",
				(int)_TransactionSize(), (int)fLogSize);
			return B_BUFFER_OVERFLOW;
		}
	}

	if (fSuperBlockUncertain) {
		status_t status = _RestoreSuperBlock();
		if (status != B_OK)
			return status;
	}

	// Collect the changed blocks

	int32 blockCount = 0;
	const int32 maxBlocks = cache_blocks_in_transaction(fVolume->BlockCache(),
		fTransactionID);
	logged_block* blocks = (logged_block*)malloc(
		max_c(maxBlocks, 1) * sizeof(logged_block));
	if (blocks == NULL) {
		FATAL(("no memory to write the log!\n"));
		return B_NO_MEMORY;
	}
	MemoryDeleter blocksDeleter(blocks);

	off_t blockNumber;
	void* data;
	long cookie = 0;
	while (cache_next_block_in_transaction(fVolume->BlockCache(),
			fTransactionID, detached, &cookie, &blockNumber, &data,
			NULL) == B_OK) {
		if (blockCount == maxBlocks) {
			panic("bfs: transaction %d has more than its %d blocks!",
				(int)fTransactionID, (int)maxBlocks);
			return B_BAD_DATA;
		}

		// The data stays where it is: only the owner of the journal can change
		// a block of the open transaction. For a detached one, it is what the
		// block was before the sub transaction, which is not done yet.
		blocks[blockCount].number = blockNumber;
		blocks[blockCount].data = data;
		blockCount++;
	}

	if (blockCount == 0) {
		// nothing has changed during this transaction
		status_t status = _EndTransaction(detached, NULL);
		if (status != B_OK)
			return status;

		fVolume->Allocator().TransactionWritten(fNextEntrySequence, detached,
			false);
		return B_OK;
	}

	qsort(blocks, blockCount, sizeof(logged_block), &logged_block::Compare);

	const uint32 entryLength = _LogEntryLength(blockCount);

	// If necessary, flush the log, so that we have enough space for this
	// transaction. The entry must not fill the log completely: the log end
	// would then equal the log start, which means "empty", so a crash would
	// replay nothing, and later entries would overwrite pending ones.
	if (entryLength >= FreeLogBlocks()) {
		status_t status = _FreeLogSpace(entryLength);
		if (entryLength >= FreeLogBlocks() && status == B_OK) {
			// The log start could not be moved when the entries were finished
			status = _FlushDriveCache();
			if (status == B_OK) {
				mutex_lock(&fEntriesLock);
				status = _UpdateLogStart();
				mutex_unlock(&fEntriesLock);
			}
		}
		if (entryLength >= FreeLogBlocks()) {
			// The blocks of the earlier entries cannot be written to their
			// places: only the log has them, so they have to stay there.
			FATAL(("no space in log after sync (%ld for %ld blocks): %s!\n",
				(long)FreeLogBlocks(), (long)entryLength, strerror(status)));
			return status != B_OK ? status : B_IO_ERROR;
		}
	}

	// The space of finished entries can be used again only when the superblock
	// that says so is on the medium: until then a crash replays the log from
	// the old start.
	if (entryLength >= _DurableFreeLogBlocks()) {
		status_t status = _MakeLogStartDurable();
		if (status != B_OK)
			return status;
	}

	// Get the memory to end the transaction before its entry is in the log:
	// after that, it has to end.

	// (only changed with the journal locked)
	const int64 sequence = fNextEntrySequence;

	LogEntry* logEntry = new(std::nothrow) LogEntry(this, fVolume->LogEnd(),
		entryLength, sequence);
	if (logEntry == NULL
		|| cache_add_transaction_listener(fVolume->BlockCache(), fTransactionID,
			TRANSACTION_WRITTEN, _TransactionWritten, logEntry) != B_OK) {
		FATAL(("no memory to allocate log entries!"));
		delete logEntry;
		return B_NO_MEMORY;
	}

#ifdef BFS_DEBUGGER_COMMANDS
	logEntry->SetTransactionID(fTransactionID);
#endif

	// Write log entries to disk

	const uint32 blockSize = fVolume->BlockSize();
	size_t bufferSize = min_c((size_t)entryLength * blockSize,
		kLargeLogBufferSize);
	uint8* largeBuffer = NULL;
	if (bufferSize > kLogBufferSize)
		largeBuffer = allocate_log_buffer(bufferSize);
	MemoryDeleter largeBufferDeleter(largeBuffer);
	if (largeBuffer == NULL)
		bufferSize = kLogBufferSize;

	LogWriter writer(fVolume, fLogSize, fVolume->LogEnd() % fLogSize,
		largeBuffer != NULL ? largeBuffer : fLogBuffer, bufferSize / blockSize);

	for (int32 index = 0; index < blockCount;) {
		run_array* array = (run_array*)writer.NextBlock();
		array->Init(blockSize);

		// Be's BFS log replay routine can only deal with block_runs of size 1
		// A pity, isn't it? Too sad we have to be compatible.
		const int32 count = min_c(blockCount - index, array->MaxRuns());
		for (int32 i = 0; i < count; i++)
			array->Add(fVolume->ToBlockRun(blocks[index + i].number));

		for (int32 i = 0; i < count; i++)
			memcpy(writer.NextBlock(), blocks[index + i].data, blockSize);

		index += count;
	}

	status_t status = writer.Flush();
	const int32 logPosition = writer.Position();

	// The entry must be on the medium before the superblock refers to it. The
	// drive can write its cache in any order: with only the superblock written,
	// a crash would replay the old contents of this part of the log.
	if (status == B_OK)
		status = _FlushDriveCache();
	if (status != B_OK) {
		_DeleteUnusedEntry(logEntry);
		return status;
	}

	// Update the log end pointer in the superblock. The entry has to be in the
	// list as soon as the log end includes it: when the entry before it is
	// finished meanwhile, _RemoveWrittenEntries() would otherwise see an empty
	// list, move the log start to the new log end, and with that drop this
	// entry from the log before its blocks are written.

	mutex_lock(&fEntriesLock);

	const int32 oldFlags = fVolume->SuperBlock().flags;
	const int64 oldLogEnd = fVolume->SuperBlock().log_end;
	fVolume->SuperBlock().flags = SUPER_BLOCK_DISK_DIRTY;
	fVolume->SuperBlock().log_end = HOST_ENDIAN_TO_BFS_INT64(logPosition);

	status = fVolume->WriteSuperBlock();
	if (status != B_OK) {
		FATAL(("could not write the superblock: %s!\n", strerror(status)));
		fVolume->SuperBlock().flags = oldFlags;
		fVolume->SuperBlock().log_end = oldLogEnd;
		fSuperBlockUncertain = true;
		mutex_unlock(&fEntriesLock);
		_DeleteUnusedEntry(logEntry);
		return status;
	}

	fVolume->LogEnd() = logPosition;
	T(LogEntry(logEntry, fVolume->LogEnd(), true));

	fEntries.Add(logEntry);
	fNextEntrySequence++;
	fUsed += logEntry->Length();

	mutex_unlock(&fEntriesLock);

	// We need to flush the drives own cache here to ensure
	// disk consistency. If that fails, the entry is in the log nevertheless;
	// only who asked for a durable change needs to know, see _CommitError().
	fCommitUncertain = true;
	status = _MakeLogStartDurable();
	fVolume->Allocator().TransactionWritten(sequence, detached,
		status == B_OK);

	// at this point, we can finally end the transaction - we're in
	// a guaranteed valid state

	status = _EndTransaction(detached, logEntry);
	if (status != B_OK) {
		// The blocks of an earlier transaction that are in this one as well
		// could not be written to their places (or there was no memory left).
		// The transaction stays open. That does no harm: its blocks go into the
		// log again with what follows, and this entry stays there until they
		// are written, as the listener does with the transaction.
		FATAL(("could not end transaction %d: %s!\n", (int)fTransactionID,
			strerror(status)));
		if (detached) {
			// Only what was done before the sub transaction is in the log
			return status;
		}

		// All of it is in the log, and must not be aborted anymore: the next
		// one becomes a sub transaction of it. If there is none, the log
		// flusher tries it again after a pause.
		fHasSubtransaction = false;
		fEndPending = true;
		_SetUnwrittenTransactions(fUnwrittenTransactions + 1);
		atomic_set64(&fUnwrittenSince, system_time());
		return B_OK;
	}

	if (detached) {
		if (_TransactionSize() >= fLogSize) {
			// If the transaction is too large after writing, there is no way to
			// recover, so let this transaction fail.
			dprintf("transaction too large (%d blocks, log size %d)!\n",
				(int)_TransactionSize(), (int)fLogSize);
			return B_BUFFER_OVERFLOW;
		}
	}

	return B_OK;
}


/*!	Ends the current transaction in the block cache, or, with \a detach, the
	part of it before its sub transaction, which becomes a new one. If this
	fails, nothing has changed. When all blocks are written, \a logEntry (if any)
	is finished.
*/
status_t
Journal::_EndTransaction(bool detach, LogEntry* logEntry)
{
	transaction_notification_hook hook
		= logEntry != NULL ? _TransactionWritten : NULL;

	if (detach) {
		const int32 id = cache_detach_sub_transaction(fVolume->BlockCache(),
			fTransactionID, hook, logEntry);
		if (id < 0)
			return id;

		fTransactionID = id;
	} else {
		status_t status = cache_end_transaction(fVolume->BlockCache(),
			fTransactionID, hook, logEntry);
		if (status != B_OK)
			return status;
	}

	fHasSubtransaction = false;
	fEndPending = false;
	_SetUnwrittenTransactions(0);
	if (detach) {
		// the detached sub transaction is all that is left unwritten
		_SetUnwrittenTransactions(1);
	}
	return B_OK;
}


/*!	Deletes an entry that could not be written to the log. */
void
Journal::_DeleteUnusedEntry(LogEntry* logEntry)
{
	cache_remove_transaction_listener(fVolume->BlockCache(), fTransactionID,
		_TransactionWritten, logEntry);
	delete logEntry;
}


/*!	Flushes the current log entry to disk. If \a flushBlocks is \c true it will
	also write back all dirty blocks for this volume. If \a alreadyLocked is \c
	true, we allow the lock to be held when the function is called.
*/
status_t
Journal::_FlushLog(bool canWait, bool flushBlocks, bool alreadyLocked)
{
	status_t status = canWait ? recursive_lock_lock(&fLock)
		: recursive_lock_trylock(&fLock);
	if (status != B_OK)
		return status;

	int32 allowedLocks = alreadyLocked ? 2 : 1;
	if (recursive_lock_get_recursion(&fLock) > allowedLocks) {
		// whoa, FlushLogAndBlocks() was called from inside a transaction
		recursive_lock_unlock(&fLock);
		return B_OK;
	}

	// write the current log entry to disk

	if (fUnwrittenTransactions != 0) {
		status = _WriteTransactionToLog();
		if (status < B_OK)
			FATAL(("writing current log entry failed: %s\n", strerror(status)));
	}
	if (status == B_OK)
		status = _CommitError();

	if (flushBlocks) {
		status_t flushStatus = fVolume->FlushDevice();
		if (status == B_OK)
			status = flushStatus;

		// The log is empty now, and the superblock has to say so. If this
		// fails, nothing is lost: the entries are replayed.
		_RemoveWrittenEntries();

		if (status == B_OK && fEndPending) {
			// The blocks of the transaction that could not be ended are not in
			// their places. Nobody must take the log for empty (and move it).
			status = B_IO_ERROR;
		}
	}

	recursive_lock_unlock(&fLock);
	return status;
}


/*!	Writes the current log entry to disk if the given block was changed in
	it, which makes that change durable: the entry ends with flushing the
	drive's own cache. The changed blocks themselves are written later;
	replaying the log recovers them after a crash.
*/
status_t
Journal::FlushLogIfChanged(off_t blockNumber)
{
	status_t status = recursive_lock_lock(&fLock);
	if (status != B_OK)
		return status;

	if (recursive_lock_get_recursion(&fLock) == 1 && fUnwrittenTransactions != 0
		&& cache_has_block_in_transaction(fVolume->BlockCache(), fTransactionID,
			blockNumber)) {
		status = _WriteTransactionToLog();
		if (status < B_OK)
			FATAL(("writing current log entry failed: %s\n", strerror(status)));
	}
	if (status == B_OK)
		status = _CommitError();

	recursive_lock_unlock(&fLock);
	return status;
}


/*!	Flushes the current log entry to disk, and also writes back all dirty
	blocks for this volume (completing all open transactions).
*/
status_t
Journal::FlushLogAndBlocks()
{
	return _FlushLog(true, true);
}


/*!	Locks the journal, in addition to flushing the log and, if \a flushBlocks is
	\c true, the blocks. A return value of \c B_OK indicates that the operation
	was successful, and that the journal is locked.
*/
status_t
Journal::FlushLogAndLockJournal(bool flushBlocks)
{
	status_t status = Lock(NULL, true);
	if (status != B_OK)
		return status;

	status = _FlushLog(true, flushBlocks, true);

	if (status != B_OK)
		recursive_lock_unlock(&fLock);

	return status;
}


/*!	Makes all blocks that were freed usable for file data, which the allocator
	does not do before it is safe (see BlockAllocator::Free()). This is for
	a volume that has no others left. It cannot be done in a transaction, and
	fails with B_DEVICE_FULL then.
*/
status_t
Journal::ReleaseFreedBlocks(bool alreadyLocked)
{
	RecursiveLocker locker(fLock);
	if (recursive_lock_get_recursion(&fLock) > (alreadyLocked ? 2 : 1))
		return B_DEVICE_FULL;

	return _ReleaseFreedBlocks();
}


status_t
Journal::_ReleaseFreedBlocks()
{
	if (fUnwrittenTransactions != 0) {
		status_t status = _WriteTransactionToLog();
		if (status != B_OK)
			return status;
	}

	status_t status = cache_sync_transaction(fVolume->BlockCache(),
		fTransactionID);
	if (status == B_OK)
		status = _RemoveWrittenEntries();
	if (status == B_OK)
		status = _MakeLogStartDurable();
	if (status != B_OK)
		return status;

	mutex_lock(&fEntriesLock);
	const bool logEmpty = fFirstEntrySequence == fNextEntrySequence;
	mutex_unlock(&fEntriesLock);
	if (!logEmpty)
		return B_IO_ERROR;

	fVolume->Allocator().ReleaseBusyBlocks();
	return B_OK;
}


status_t
Journal::Lock(Transaction* owner, bool separateSubTransactions, bool canWait)
{
	status_t status = canWait ? recursive_lock_lock(&fLock)
		: recursive_lock_trylock(&fLock);
	if (status != B_OK)
		return status;

	if (!fSeparateSubTransactions && recursive_lock_get_recursion(&fLock) > 1) {
		// we'll just use the current transaction again
		return B_OK;
	}

	if (owner != NULL && recursive_lock_get_recursion(&fLock) == 1
		&& fVolume->Allocator().IsShortOfBlocks()) {
		// If this does not work, the transaction may still have enough
		_ReleaseFreedBlocks();
	}

	if (separateSubTransactions)
		fSeparateSubTransactions = true;

	if (owner != NULL)
		owner->SetParent(fOwner);

	fOwner = owner;

	// TODO: we need a way to find out how big the current transaction is;
	//	we need to be able to either detach the latest sub transaction on
	//	demand, as well as having some kind of fall back plan in case the
	//	sub transaction itself grows bigger than the log.
	//	For that, it would be nice to have some call-back interface in the
	//	cache transaction API...

	if (fOwner != NULL) {
		if (fUnwrittenTransactions > 0) {
			// start a sub transaction
			cache_start_sub_transaction(fVolume->BlockCache(), fTransactionID);
			fHasSubtransaction = true;
			fEndPending = false;
		} else
			fTransactionID = cache_start_transaction(fVolume->BlockCache());

		if (fTransactionID < B_OK) {
			recursive_lock_unlock(&fLock);
			return fTransactionID;
		}

		fVolume->Allocator().TransactionStarted();

		cache_add_transaction_listener(fVolume->BlockCache(), fTransactionID,
			TRANSACTION_IDLE, _TransactionIdle, this);
	}
	return B_OK;
}


status_t
Journal::Unlock(Transaction* owner, bool success)
{
	if (fSeparateSubTransactions || recursive_lock_get_recursion(&fLock) == 1) {
		// we only end the transaction if we would really unlock it
		// TODO: what about failing transactions that do not unlock?
		// (they must make the parent fail, too)
		if (owner != NULL) {
			status_t status = _TransactionDone(success);
			if (status != B_OK)
				return status;

			// Unlocking the inodes might trigger new transactions, but we
			// cannot reuse the current one anymore, as this one is already
			// closed.
			bool separateSubTransactions = fSeparateSubTransactions;
			fSeparateSubTransactions = true;
			owner->NotifyListeners(success);
			fSeparateSubTransactions = separateSubTransactions;

			fOwner = owner->Parent();
		} else
			fOwner = NULL;

		fTimestamp = system_time();

		if (fSeparateSubTransactions
			&& recursive_lock_get_recursion(&fLock) == 1)
			fSeparateSubTransactions = false;
	} else
		owner->MoveListenersTo(fOwner);

	recursive_lock_unlock(&fLock);
	return B_OK;
}


/*!	Waits until no other thread holds the journal, without keeping it. */
void
Journal::WaitForLock()
{
	recursive_lock_lock(&fLock);
	recursive_lock_unlock(&fLock);
}


uint32
Journal::_TransactionSize() const
{
	int32 count = cache_blocks_in_transaction(fVolume->BlockCache(),
		fTransactionID);
	if (count <= 0)
		return 0;

	return _LogEntryLength(count);
}


/*!	Returns the size of a log entry for \a blockCount changed blocks, which
	includes the blocks of the arrays that tell where they belong.
*/
uint32
Journal::_LogEntryLength(uint32 blockCount) const
{
	// (same as run_array::MaxRuns() of an initialized array)
	uint32 maxRuns = run_array::MaxRuns(fVolume->BlockSize()) - 1;
	return blockCount + (blockCount + maxRuns - 1) / maxRuns;
}


status_t
Journal::_TransactionDone(bool success)
{
	if (!success) {
		fVolume->Allocator().TransactionAborted(_HasSubTransaction());
		if (_HasSubTransaction()) {
			cache_abort_sub_transaction(fVolume->BlockCache(), fTransactionID);
			// We can continue to use the parent transaction afterwards
		} else {
			cache_abort_transaction(fVolume->BlockCache(), fTransactionID);
			_SetUnwrittenTransactions(0);
		}

		return B_OK;
	}

	// Up to a maximum size, we will just batch several
	// transactions together to improve speed
	uint32 size = _TransactionSize();
	if (size < fMaxTransactionSize) {
		// Flush the log from time to time, so that we have enough space
		// for this transaction
		_FreeLogSpace(size);

		_SetUnwrittenTransactions(fUnwrittenTransactions + 1);
		return B_OK;
	}

	return _WriteTransactionToLog();
}


status_t
Journal::MoveLog(block_run newLog)
{
	block_run oldLog = fVolume->Log();
	if (newLog == oldLog)
		return B_OK;

	off_t newEnd = newLog.Start() + newLog.Length();
	off_t oldEnd = oldLog.Start() + oldLog.Length();

	// make sure the new log position is ok
	if (newLog.AllocationGroup() != 0)
		return B_BAD_VALUE;

	if (fVolume->ValidateBlockRun(newLog) != B_OK)
		return B_BAD_VALUE;

	if (newLog.Start() < 1 + fVolume->NumBitmapBlocks())
		return B_BAD_VALUE;

	if (newEnd > fVolume->NumBlocks())
		return B_BAD_VALUE;

	status_t status;
	block_run allocatedRun = {};

	BlockAllocator& allocator = fVolume->Allocator();

	// allocate blocks if necessary
	if (newEnd > oldEnd) {
		if (oldEnd > newLog.Start())
			allocatedRun.SetTo(newLog.AllocationGroup(), oldEnd, newEnd - oldEnd);
		else
			allocatedRun = newLog;

		Transaction transaction(fVolume, 0);

		status = allocator.AllocateBlockRun(transaction, allocatedRun);
		if (status != B_OK) {
			FATAL(("MoveLog: Could not allocate space to move log area!\n"));
			return status;
		}

		status = transaction.Done();
		if (status != B_OK)
			return status;
	}

	MutexLocker volumeLock(fVolume->Lock());

	status = FlushLogAndLockJournal();
	if (status != B_OK)
		return status;

	// update references to the log location and size
	fVolume->SuperBlock().log_blocks = newLog;
	status = fVolume->WriteSuperBlock();
	if (status != B_OK) {
		fVolume->SuperBlock().log_blocks = oldLog;

		Unlock(NULL, true);

		// if we had to allocate some blocks, try to free them
		if (!allocatedRun.IsZero()) {
			Transaction transaction(fVolume, 0);
			status_t freeStatus = allocator.Free(transaction, allocatedRun);
			if (freeStatus == B_OK)
				freeStatus = transaction.Done();

			// don't really care if we fail
			if (freeStatus != B_OK)
				REPORT_ERROR(freeStatus);
		}

		return status;
	}

	fLogSize = newLog.Length();
	fMaxTransactionSize = fLogSize / 2 - 5;

	Unlock(NULL, true);
	volumeLock.Unlock();

	// at this point, the log is moved and functional in its new location

	// free blocks if necessary
	if (newEnd < oldEnd) {
		block_run runToFree = block_run::Run(0, newEnd, oldEnd - newEnd);

		Transaction transaction(fVolume, 0);

		status = allocator.Free(transaction, runToFree);
		if (status == B_OK)
			status = transaction.Done();

		// we've already moved the log, no sense in failing just because we
		// couldn't free a couple of blocks
		if (status != B_OK)
			REPORT_ERROR(status);
	}

	return B_OK;
}


//	#pragma mark - debugger commands


#ifdef BFS_DEBUGGER_COMMANDS


void
Journal::Dump()
{
	kprintf("Journal %p\n", this);
	kprintf("  log start:            %" B_PRId32 "\n", fVolume->LogStart());
	kprintf("  log end:              %" B_PRId32 "\n", fVolume->LogEnd());
	kprintf("  owner:                %p\n", fOwner);
	kprintf("  log size:             %" B_PRIu32 "\n", fLogSize);
	kprintf("  max transaction size: %" B_PRIu32 "\n", fMaxTransactionSize);
	kprintf("  used:                 %" B_PRIu32 "\n", fUsed);
	kprintf("  unwritten:            %" B_PRId32 "\n", fUnwrittenTransactions);
	if (fUnwrittenSince != 0) {
		kprintf("  unwritten for:        %" B_PRId64 " ms\n",
			(system_time() - fUnwrittenSince) / 1000);
	}
	kprintf("  timestamp:            %" B_PRId64 "\n", fTimestamp);
	kprintf("  transaction ID:       %" B_PRId32 "\n", fTransactionID);
	kprintf("  has subtransaction:   %d\n", fHasSubtransaction);
	kprintf("  separate sub-trans.:  %d\n", fSeparateSubTransactions);
	kprintf("entries:\n");
	kprintf("  address        id  start length\n");

	LogEntryList::Iterator iterator = fEntries.GetIterator();

	while (iterator.HasNext()) {
		LogEntry* entry = iterator.Next();

		kprintf("  %p %6" B_PRId32 " %6" B_PRIu32 " %6" B_PRIu32 "\n", entry,
			entry->TransactionID(), entry->Start(), entry->Length());
	}
}


int
dump_journal(int argc, char** argv)
{
	if (argc != 2 || !strcmp(argv[1], "--help")) {
		kprintf("usage: %s <ptr-to-volume>\n", argv[0]);
		return 0;
	}

	Volume* volume = (Volume*)parse_expression(argv[1]);
	Journal* journal = volume->GetJournal(0);

	journal->Dump();
	return 0;
}


#endif	// BFS_DEBUGGER_COMMANDS


//	#pragma mark - TransactionListener


TransactionListener::TransactionListener()
{
}


TransactionListener::~TransactionListener()
{
}


//	#pragma mark - Transaction


status_t
Transaction::Start(Volume* volume, off_t refBlock, bool canWait)
{
	// has it already been started?
	if (fJournal != NULL)
		return B_OK;

	fJournal = volume->GetJournal(refBlock);
	if (fJournal != NULL && fJournal->Lock(this, false, canWait) == B_OK)
		return B_OK;

	fJournal = NULL;
	return B_ERROR;
}


void
Transaction::AddListener(TransactionListener* listener)
{
	if (fJournal == NULL)
		panic("Transaction is not running!");

	fListeners.Add(listener);
}


void
Transaction::RemoveListener(TransactionListener* listener)
{
	if (fJournal == NULL)
		panic("Transaction is not running!");

	fListeners.Remove(listener);
	listener->RemovedFromTransaction();
}


void
Transaction::NotifyListeners(bool success)
{
	while (TransactionListener* listener = fListeners.RemoveHead()) {
		listener->TransactionDone(success);
		listener->RemovedFromTransaction();
	}
}


/*!	Move the inodes into the parent transaction. This is needed only to make
	sure they will still be reverted in case the transaction is aborted.
*/
void
Transaction::MoveListenersTo(Transaction* transaction)
{
	while (TransactionListener* listener = fListeners.RemoveHead()) {
		transaction->fListeners.Add(listener);
	}
}
