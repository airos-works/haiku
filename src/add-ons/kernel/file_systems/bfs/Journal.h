/*
 * Copyright 2001-2012, Axel Dörfler, axeld@pinc-software.de.
 * This file may be used under the terms of the MIT License.
 */
#ifndef JOURNAL_H
#define JOURNAL_H


#include "system_dependencies.h"

#include "Volume.h"
#include "Utility.h"


struct run_array;
class Inode;
class LogEntry;
typedef DoublyLinkedList<LogEntry> LogEntryList;


class Journal {
public:
							Journal(Volume* volume);
							~Journal();

			status_t		InitCheck();

			status_t		Lock(Transaction* owner,
								bool separateSubTransactions,
								bool canWait = true);
			status_t		Unlock(Transaction* owner, bool success);
			void			WaitForLock();
			void			AssertLocked() { ASSERT_LOCKED_RECURSIVE(&fLock); }

			status_t		ReplayLog();

			size_t			CurrentTransactionSize() const;
			bool			CurrentTransactionTooLarge() const;

			status_t		FlushLogIfChanged(off_t blockNumber);
			status_t		FlushLogAndBlocks();
			status_t		FlushLogAndLockJournal(bool flushBlocks = true);
			status_t		ReleaseFreedBlocks(bool alreadyLocked = false);

			Volume*			GetVolume() const { return fVolume; }
			int32			TransactionID() const { return fTransactionID; }

	inline	uint32			FreeLogBlocks() const;

			status_t		MoveLog(block_run newLog);

#ifdef BFS_DEBUGGER_COMMANDS
			void			Dump();
#endif

private:
			bool			_HasSubTransaction() const
								{ return fHasSubtransaction; }

			status_t		_FlushLog(bool canWait, bool flushBlocks,
								bool alreadyLocked = false);
			uint32			_TransactionSize() const;
			uint32			_LogEntryLength(uint32 blockCount) const;
			status_t		_WriteTransactionToLog();
			status_t		_CommitTransaction();
			status_t		_EndTransaction(bool detach, LogEntry* logEntry);
			void			_DeleteUnusedEntry(LogEntry* logEntry);
			status_t		_CheckRunArray(const run_array* array);
			status_t		_ReplayRunArray(int32* start);
			status_t		_TransactionDone(bool success);

	static	void			_TransactionWritten(int32 transactionID,
								int32 event, void* _logEntry);
	static	void			_TransactionIdle(int32 transactionID, int32 event,
								void* _journal);
	static	status_t		_LogFlusher(void* _journal);
			void			_SetUnwrittenTransactions(int32 count);
			status_t		_RemoveWrittenEntries();
			status_t		_FreeLogSpace(uint32 blocks);
			status_t		_UpdateLogStart();
			status_t		_RestoreSuperBlock();
			status_t		_FlushDriveCache();
			status_t		_MakeLogStartDurable();
			status_t		_CommitError();
			status_t		_ReleaseFreedBlocks();
			uint32			_DurableFreeLogBlocks() const;

private:
			Volume*			fVolume;
			recursive_lock	fLock;
			Transaction*	fOwner;
			uint32			fLogSize;
			uint32			fMaxTransactionSize;
			uint32			fUsed;
			int32			fUnwrittenTransactions;
			bigtime_t		fUnwrittenSince;
				// when the oldest of them was done, 0 without any
			int32			fIdleFlushRequested;
			int32			fDurableLogStart;
				// the log start of a superblock that has reached the medium,
				// guarded by fLock
			int32			fFlushWorks;
				// whether the drive ever accepted to flush its cache
			bool			fSuperBlockUncertain;
				// the medium may have a log end without an entry
			bool			fCommitUncertain;
				// the last entry may still be in the drive's cache only
			uint8*			fLogBuffer;
			mutex			fEntriesLock;
			LogEntryList	fEntries;
			int64			fNextEntrySequence;
			int64			fFirstEntrySequence;
				// of the entry at the log start in the superblock; both are
				// guarded by fEntriesLock
			bigtime_t		fTimestamp;
			int32			fTransactionID;
			bool			fHasSubtransaction;
			bool			fEndPending;
				// the current transaction is in the log already, but could not
				// be ended
			bool			fSeparateSubTransactions;

			thread_id		fLogFlusher;
			sem_id			fLogFlusherSem;
};


inline uint32
Journal::FreeLogBlocks() const
{
	return fVolume->LogStart() <= fVolume->LogEnd()
		? fLogSize - fVolume->LogEnd() + fVolume->LogStart()
		: fVolume->LogStart() - fVolume->LogEnd();
}


class TransactionListener
	: public DoublyLinkedListLinkImpl<TransactionListener> {
public:
								TransactionListener();
	virtual						~TransactionListener();

	virtual void				TransactionDone(bool success) = 0;
	virtual void				RemovedFromTransaction() = 0;
};

typedef DoublyLinkedList<TransactionListener> TransactionListeners;


class Transaction {
public:
	Transaction(Volume* volume, off_t refBlock)
		:
		fJournal(NULL),
		fParent(NULL)
	{
		Start(volume, refBlock);
	}

	Transaction(Volume* volume, block_run refRun)
		:
		fJournal(NULL),
		fParent(NULL)
	{
		Start(volume, volume->ToBlock(refRun));
	}

	Transaction()
		:
		fJournal(NULL),
		fParent(NULL)
	{
	}

	~Transaction()
	{
		if (fJournal != NULL)
			fJournal->Unlock(this, false);
	}

	status_t Start(Volume* volume, off_t refBlock, bool canWait = true);
	bool IsStarted() const { return fJournal != NULL; }

	status_t Done()
	{
		status_t status = B_OK;
		if (fJournal != NULL) {
			status = fJournal->Unlock(this, true);
			if (status == B_OK)
				fJournal = NULL;
		}
		return status;
	}

	bool HasParent() const
	{
		return fParent != NULL;
	}

	bool IsTooLarge() const
	{
		return fJournal->CurrentTransactionTooLarge();
	}

	status_t WriteBlocks(off_t blockNumber, const uint8* buffer,
		size_t numBlocks = 1)
	{
		if (fJournal == NULL)
			return B_NO_INIT;

		void* cache = GetVolume()->BlockCache();
		size_t blockSize = GetVolume()->BlockSize();

		for (size_t i = 0; i < numBlocks; i++) {
			void* block = block_cache_get_empty(cache, blockNumber + i,
				ID());
			if (block == NULL)
				return B_ERROR;

			memcpy(block, buffer, blockSize);
			buffer += blockSize;

			block_cache_put(cache, blockNumber + i);
		}

		return B_OK;
	}

	Volume* GetVolume() const
		{ return fJournal != NULL ? fJournal->GetVolume() : NULL; }
	int32 ID() const
		{ return fJournal->TransactionID(); }

	void AddListener(TransactionListener* listener);
	void RemoveListener(TransactionListener* listener);

	void NotifyListeners(bool success);
	void MoveListenersTo(Transaction* transaction);

	void SetParent(Transaction* parent)
		{ fParent = parent; }
	Transaction* Parent() const
		{ return fParent; }

private:
	Transaction(const Transaction& other);
	Transaction& operator=(const Transaction& other);
		// no implementation

	Journal*				fJournal;
	TransactionListeners	fListeners;
	Transaction*			fParent;
};


#ifdef BFS_DEBUGGER_COMMANDS
int dump_journal(int argc, char** argv);
#endif


#endif	// JOURNAL_H
