/*
 * Copyright 2001-2026, Axel Dörfler, axeld@pinc-software.de.
 * This file may be used under the terms of the MIT License.
 */
#ifndef BLOCK_ALLOCATOR_H
#define BLOCK_ALLOCATOR_H


#include "system_dependencies.h"


class AllocationGroup;
class Inode;
class Transaction;
class Volume;
struct disk_super_block;
struct block_run;


//#define DEBUG_ALLOCATION_GROUPS
//#define DEBUG_FRAGMENTER


//!	What a block that is freed was used for, see BlockAllocator::Free()
enum freed_blocks_type {
	FREED_METADATA,
		// may be in the log
	FREED_FILE_DATA,
		// was only ever written in place
	FREED_UNUSED
		// was allocated in advance, and never used
};


class BlockAllocator {
public:
							BlockAllocator(Volume* volume);
							~BlockAllocator();

			status_t		Initialize(bool full = true,
								bool alreadyLocked = false);
			status_t		InitializeAndClearBitmap(Transaction& transaction);
			status_t		Reinitialize();

			void			Uninitialize();

			void			SetAllowedRange(off_t beginBlock, off_t endBlock);
			bool			IsCompletelyInsideAllowedRange(block_run run) const;
			bool			IsCompletelyOutsideAllowedRange(block_run run) const;

			status_t		AllocateForInode(Transaction& transaction,
								const block_run* parent, mode_t type,
								block_run& run);
			status_t		Allocate(Transaction& transaction, Inode* inode,
								off_t numBlocks, block_run& run,
								uint16 minimum = 1, off_t needed = 0,
								bool forFileData = false);

			status_t		AllocateBlocks(Transaction& transaction,
								int32 group, uint16 start, uint16 numBlocks,
								uint16 minimum, block_run& run,
								uint16 needed = 0, bool discard = true,
								bool forFileData = false);
			status_t		AllocateBlockRun(Transaction& transaction,
									  block_run run);
			status_t		AllocateBlocks(Transaction& transaction, off_t start, off_t length);

			status_t		Free(Transaction& transaction, block_run run,
								freed_blocks_type type = FREED_METADATA);
			status_t		Free(Transaction& transaction, off_t start, off_t length);

			// Blocks that were freed, but cannot be used for file data yet;
			// these need the journal to be locked
			bool			HasBusyBlocks() const
								{ return fBusyBlocks > 0 || fBusyUnknown; }
			bool			IsShortOfBlocks() const;
			void			TransactionStarted();
			void			TransactionAborted(bool onlySubTransaction);
			void			TransactionWritten(int64 logEntry,
								bool withoutSubTransaction, bool durable);
			void			LogEntriesRemoved(int64 firstLogEntry);
			void			ReleaseBusyBlocks();

			status_t		Trim(uint64 offset, uint64 size,
								uint64& trimmedSize);

			status_t		CheckBlocks(off_t start, off_t length,
								bool allocated = true,
								off_t* firstError = NULL);
			status_t		CheckBlockRun(block_run run,
								const char* type = NULL,
								bool allocated = true);
			bool			IsValidBlockRun(block_run run,
								const char* type = NULL);

			recursive_lock&	Lock() { return fLock; }

#ifdef BFS_DEBUGGER_COMMANDS
			void			Dump(int32 index);
#endif
#ifdef DEBUG_FRAGMENTER
			void			Fragment();
#endif

private:
#ifdef DEBUG_ALLOCATION_GROUPS
			void			_CheckGroup(int32 group) const;
#endif
			bool			_AddTrim(fs_trim_data& trimData, uint32 maxRanges,
								uint64 offset, uint64 size);
			status_t		_TrimStep(uint64& block, uint64 end,
								fs_trim_data& trimData, uint32 maxRanges,
								uint64& trimmedSize);
			status_t		_Trim(fs_trim_data& trimData, uint64& trimmedSize);

			void			_AddFreedRun(block_run run, bool fileData);
			void			_MarkBusy(int32 index);
			void			_ClearBusy(int32 index);
			void			_RemarkBusy();

	static	status_t		_Initialize(BlockAllocator* self);

private:
			struct freed_run;

			Volume*			fVolume;
			recursive_lock	fLock;
			AllocationGroup* fGroups;
			int32			fNumGroups;
			uint32			fBlocksPerGroup;
			uint32			fNumBitmapBlocks;

			off_t			fAllowedBeginBlock;
			off_t			fAllowedEndBlock;

			// All of this is guarded by the journal lock
			freed_run*		fFreedRuns;
				// first those in the log, in its order, then those of the
				// open transaction
			int32			fFreedCount;
			int32			fFreedCapacity;
			int32			fFreedInLog;
			int32			fFreedInMainTransaction;
				// where those of the sub transaction start
			off_t			fBusyBlocks;
			bool			fBusyOverlaps;
				// a block may be in more than one of the runs
			bool			fBusyUnknown;
				// there was no memory to note a run
};

#ifdef BFS_DEBUGGER_COMMANDS
#if BFS_TRACING
int dump_block_allocator_blocks(int argc, char** argv);
#endif
int dump_block_allocator(int argc, char** argv);
#endif

#endif	// BLOCK_ALLOCATOR_H
