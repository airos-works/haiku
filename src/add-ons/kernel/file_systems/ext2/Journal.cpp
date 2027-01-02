/*
 * Copyright 2010, Haiku Inc. All rights reserved.
 * Copyright 2001-2010, Axel Dörfler, axeld@pinc-software.de.
 * This file may be used under the terms of the MIT License.
 *
 * Authors:
 *		Janito V. Ferreira Filho
 */


#include "Journal.h"

#include <new>
#include <string.h>
#include <unistd.h>

#include <Drivers.h>
#include <fs_cache.h>
#include <util/AutoLock.h>

#include "CachedBlock.h"
#include "CRCTable.h"
#include "HashRevokeManager.h"


//#define TRACE_EXT2
#ifdef TRACE_EXT2
#	define TRACE(x...) dprintf("\33[34mext2:\33[0m " x)
#else
#	define TRACE(x...) ;
#endif
#define ERROR(x...) dprintf("\33[34mext2:\33[0m " x)
#define WARN(x...) dprintf("\33[34mext2:\33[0m " x)


class LogEntry : public DoublyLinkedListLinkImpl<LogEntry> {
public:
							LogEntry(Journal* journal, uint32 logStart,
								uint32 length);
							~LogEntry();

			uint32			Start() const { return fStart; }
			uint32			CommitID() const { return fCommitID; }
			void			SetTo(uint32 logStart, uint32 commitID)
								{ fStart = logStart; fCommitID = commitID; }

			Journal*		GetJournal() { return fJournal; }

private:
			Journal*		fJournal;
			uint32			fStart;
			uint32			fCommitID;
};


LogEntry::LogEntry(Journal* journal, uint32 logStart, uint32 commitID)
	:
	fJournal(journal),
	fStart(logStart),
	fCommitID(commitID)
{
}


LogEntry::~LogEntry()
{
}


void
JournalHeader::MakeDescriptor(uint32 sequence)
{
	this->magic = B_HOST_TO_BENDIAN_INT32(JOURNAL_MAGIC);
	this->sequence = B_HOST_TO_BENDIAN_INT32(sequence);
	this->block_type = B_HOST_TO_BENDIAN_INT32(JOURNAL_DESCRIPTOR_BLOCK);
}


void
JournalHeader::MakeCommit(uint32 sequence)
{
	this->magic = B_HOST_TO_BENDIAN_INT32(JOURNAL_MAGIC);
	this->sequence = B_HOST_TO_BENDIAN_INT32(sequence);
	this->block_type = B_HOST_TO_BENDIAN_INT32(JOURNAL_COMMIT_BLOCK);
}


Journal::Journal(Volume* fsVolume, Volume* jVolume)
	:
	fJournalVolume(jVolume),
	fJournalBlockCache(jVolume->BlockCache()),
	fFilesystemVolume(fsVolume),
	fFilesystemBlockCache(fsVolume->BlockCache()),
	fOwner(NULL),
	fRevokeManager(NULL),
	fInitStatus(B_OK),
	fBlockSize(sizeof(JournalSuperBlock)),
	fFirstCommitID(0),
	fFirstCacheCommitID(0),
	fFirstLogBlock(1),
	fLogSize(0),
	fVersion(0),
	fIsStarted(false),
	fLogStart(0),
	fLogEnd(0),
	fFreeBlocks(0),
	fMaxTransactionSize(0),
	fDescriptorTags(1),
	fCurrentCommitID(0),
	fHasSubTransaction(false),
	fSeparateSubTransactions(false),
	fUnwrittenTransactions(0),
	fTransactionID(0),
	fChecksumEnabled(false),
	fChecksumV3Enabled(false),
	fFeature64bits(false)
{
	recursive_lock_init(&fLock, "ext2 journal");
	mutex_init(&fLogEntriesLock, "ext2 journal log entries");

	HashRevokeManager* revokeManager = new(std::nothrow) HashRevokeManager();
	TRACE("Journal::Journal(): Allocated a hash revoke manager at %p\n",
		revokeManager);

	if (revokeManager == NULL)
		fInitStatus = B_NO_MEMORY;
	else {
		fInitStatus = revokeManager->Init();

		if (fInitStatus == B_OK) {
			fRevokeManager = revokeManager;
			fInitStatus = _LoadSuperBlock();
		} else
			delete revokeManager;
	}
}


Journal::Journal()
	:
	fJournalVolume(NULL),
	fJournalBlockCache(NULL),
	fFilesystemVolume(NULL),
	fFilesystemBlockCache(NULL),
	fOwner(NULL),
	fRevokeManager(NULL),
	fInitStatus(B_OK),
	fBlockSize(sizeof(JournalSuperBlock)),
	fFirstCommitID(0),
	fFirstCacheCommitID(0),
	fFirstLogBlock(1),
	fLogSize(0),
	fVersion(0),
	fIsStarted(false),
	fLogStart(0),
	fLogEnd(0),
	fFreeBlocks(0),
	fMaxTransactionSize(0),
	fDescriptorTags(1),
	fCurrentCommitID(0),
	fHasSubTransaction(false),
	fSeparateSubTransactions(false),
	fUnwrittenTransactions(0),
	fTransactionID(0),
	fChecksumEnabled(false),
	fChecksumV3Enabled(false),
	fFeature64bits(false)
{
	recursive_lock_init(&fLock, "ext2 journal");
	mutex_init(&fLogEntriesLock, "ext2 journal log entries");
}


Journal::~Journal()
{
	TRACE("Journal destructor.\n");

	TRACE("Journal::~Journal(): Attempting to delete revoke manager at %p\n",
		fRevokeManager);
	delete fRevokeManager;

	recursive_lock_destroy(&fLock);
	mutex_destroy(&fLogEntriesLock);
}


status_t
Journal::InitCheck()
{
	return fInitStatus;
}


status_t
Journal::Uninit()
{
	// There can be an open transaction, even if the log was not started (again)
	// yet: that is only done when a transaction is written to it.
	status_t status = FlushLogAndBlocks();
	if (status != B_OK)
		return status;

	RecursiveLocker locker(fLock);
	if (!fIsStarted)
		return B_OK;

	MutexLocker entriesLocker(fLogEntriesLock);
	if (!fLogEntries.IsEmpty()) {
		// Someone else has written to the log in the meantime
		return B_OK;
	}

	// The blocks must have left the drive's cache before the log is given up.
	// (Not every drive has one, so an error does not matter here.)
	ioctl(fJournalVolume->Device(), B_FLUSH_DRIVE_CACHE);

	// Mark journal as clean
	fLogStart = 0;
	status = _SaveSuperBlock();
	ioctl(fJournalVolume->Device(), B_FLUSH_DRIVE_CACHE);
	fIsStarted = false;

	return status;
}


/*virtual*/ status_t
Journal::StartLog()
{
	fLogStart = fFirstLogBlock;
	fLogEnd = fFirstLogBlock;
	fFreeBlocks = 0;
	fCurrentCommitID = fFirstCommitID;

	status_t status = _SaveSuperBlock();
	if (status != B_OK)
		return status;
	ioctl(fJournalVolume->Device(), B_FLUSH_DRIVE_CACHE);
	fIsStarted = true;
	return B_OK;
}


status_t
Journal::RestartLog()
{
	fFirstCommitID = 1;

	return B_OK;
}


/*virtual*/ status_t
Journal::Lock(Transaction* owner, bool separateSubTransactions)
{
	TRACE("Journal::Lock()\n");
	status_t status = recursive_lock_lock(&fLock);
	if (status != B_OK)
		return status;

	TRACE("Journal::Lock(): Aquired lock\n");

	if (!fSeparateSubTransactions && recursive_lock_get_recursion(&fLock) > 1) {
		// reuse current transaction
		TRACE("Journal::Lock(): Reusing current transaction\n");
		return B_OK;
	}

	if (separateSubTransactions)
		fSeparateSubTransactions = true;

	if (owner != NULL)
		owner->SetParent(fOwner);

	fOwner = owner;

	if (fOwner != NULL) {
		if (fUnwrittenTransactions > 0) {
			// start a sub transaction
			TRACE("Journal::Lock(): Starting sub transaction\n");
			cache_start_sub_transaction(fFilesystemBlockCache, fTransactionID);
			fHasSubTransaction = true;
		} else {
			TRACE("Journal::Lock(): Starting new transaction\n");
			fTransactionID = cache_start_transaction(fFilesystemBlockCache);
		}

		if (fTransactionID < B_OK) {
			recursive_lock_unlock(&fLock);
			return fTransactionID;
		}

		cache_add_transaction_listener(fFilesystemBlockCache, fTransactionID,
			TRANSACTION_IDLE, _TransactionIdle, this);
	}

	return B_OK;
}


/*virtual*/ status_t
Journal::Unlock(Transaction* owner, bool success)
{
	TRACE("Journal::Unlock(): Lock recursion: %" B_PRId32 "\n",
		recursive_lock_get_recursion(&fLock));
	if (fSeparateSubTransactions
		|| recursive_lock_get_recursion(&fLock) == 1) {
		// we only end the transaction if we unlock it
		if (owner != NULL) {
			TRACE("Journal::Unlock(): Calling _TransactionDone\n");
			status_t status = _TransactionDone(success);
			if (status != B_OK)
				return status;

			TRACE("Journal::Unlock(): Returned from _TransactionDone\n");
			bool separateSubTransactions = fSeparateSubTransactions;
			fSeparateSubTransactions = true;
			TRACE("Journal::Unlock(): Notifying listeners for: %p\n", owner);
			owner->NotifyListeners(success);
			TRACE("Journal::Unlock(): Done notifying listeners\n");
			fSeparateSubTransactions = separateSubTransactions;

			fOwner = owner->Parent();
		} else
			fOwner = NULL;

		if (fSeparateSubTransactions
			&& recursive_lock_get_recursion(&fLock) == 1)
			fSeparateSubTransactions = false;
	} else
		owner->MoveListenersTo(fOwner);

	TRACE("Journal::Unlock(): Unlocking the lock\n");

	recursive_lock_unlock(&fLock);
	return B_OK;
}


status_t
Journal::MapBlock(off_t logical, fsblock_t& physical)
{
	TRACE("Journal::MapBlock()\n");
	physical = logical;

	return B_OK;
}


inline uint32
Journal::FreeLogBlocks()
{
	MutexLocker locker(fLogEntriesLock);
	TRACE("Journal::FreeLogBlocks(): start: %" B_PRIu32 ", end: %" B_PRIu32
		", size: %" B_PRIu32 "\n", fLogStart, fLogEnd, fLogSize);
	return fLogStart <= fLogEnd
		? fLogSize - fLogEnd + fLogStart - fFirstLogBlock
		: fLogStart - fLogEnd;
}


status_t
Journal::FlushLogAndBlocks()
{
	return _FlushLog(true, true);
}


int32
Journal::TransactionID() const
{
	return fTransactionID;
}


/*!	A block moving from the block cache to file data must no longer be
	reachable through an older journal transaction. Checkpoint any outstanding
	transactions before reuse. This gives the same guarantee as writing revoke
	records, without a revoke list for each subtransaction. The caller holds
	fLock, so no new transaction can commit before block_cache_discard().
*/
status_t
Journal::CheckpointBeforeReuse()
{
	{
		MutexLocker locker(fLogEntriesLock);
		if (fLogEntries.IsEmpty())
			return B_OK;
	}

	status_t status = cache_sync_transaction(fFilesystemBlockCache, fTransactionID);
	if (status != B_OK)
		return status;

	MutexLocker locker(fLogEntriesLock);
	return fLogEntries.IsEmpty() ? B_OK : B_IO_ERROR;
}


status_t
Journal::_TransferBlock(uint32 logical, void* buffer, bool write)
{
	fsblock_t physical;
	status_t status = MapBlock(logical, physical);
	if (status != B_OK)
		return status;
	if (physical == 0 || physical >= fJournalVolume->NumBlocks())
		return B_BAD_DATA;

	off_t offset = physical * fBlockSize;
	ssize_t bytes = write
		? write_pos(fJournalVolume->Device(), offset, buffer, fBlockSize)
		: read_pos(fJournalVolume->Device(), offset, buffer, fBlockSize);
	return bytes == fBlockSize ? B_OK : B_IO_ERROR;
}


uint32
Journal::_DataChecksum(uint32 sequence, const uint8* data) const
{
	uint32 id = B_HOST_TO_BENDIAN_INT32(sequence);
	uint32 crc = calculate_crc32c(fChecksumSeed, (uint8*)&id, sizeof(id));
	return calculate_crc32c(crc, data, fBlockSize);
}


/*!	All descriptors, however many, belong to the same transaction. Only
	its final commit block makes any of them eligible for replay.
*/
status_t
Journal::_WriteTransactionToLog()
{
	size_t size = _FullTransactionSize();
	bool detached = size > fMaxTransactionSize;
	if (detached) {
		size = _MainTransactionSize();
		if (!fHasSubTransaction || size == 0 || size > fMaxTransactionSize
			|| _CurrentTransactionSize() > fMaxTransactionSize) {
			return B_BUFFER_OVERFLOW;
		}
	}

	if (!fIsStarted) {
		status_t status = StartLog();
		if (status != B_OK)
			return status;
	}

	if (_LogBlocks(size) >= FreeLogBlocks()) {
		status_t status = CheckpointBeforeReuse();
		if (status != B_OK)
			return status;
		if (_LogBlocks(size) >= FreeLogBlocks())
			return B_BUFFER_OVERFLOW;
	}

	uint8* buffer = new(std::nothrow) uint8[2 * fBlockSize];
	if (buffer == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<uint8> deleter(buffer);
	JournalHeader* header = (JournalHeader*)buffer;
	uint8* escaped = buffer + fBlockSize;

	uint32 position = fLogEnd;
	long cookie = 0;
	off_t number;
	void* data;
	status_t status = cache_next_block_in_transaction(fFilesystemBlockCache,
		fTransactionID, detached, &cookie, &number, &data, NULL);
	while (status == B_OK) {
		uint32 descriptor = position;
		memset(buffer, 0, fBlockSize);
		header->MakeDescriptor(fCurrentCommitID);
		uint8* next = (uint8*)header->data;
		for (uint32 i = 0; i < fDescriptorTags; i++) {
			// Use the version returned by the cache. When detaching a
			// subtransaction this can differ from the current block.
			if (number < 0 || (uint64)number >= fFilesystemVolume->NumBlocks()
				|| (!fFeature64bits && number > UINT32_MAX)) {
				return B_BAD_DATA;
			}

			uint32 flags = i == 0 ? 0 : JOURNAL_FLAG_SAME_UUID;
			if (((JournalHeader*)data)->CheckMagic()) {
				memcpy(escaped, data, fBlockSize);
				memset(escaped, 0, sizeof(uint32));
				data = escaped;
				flags |= JOURNAL_FLAG_ESCAPED;
			}

			position = _WrapAroundLog(position + 1);
			status = _TransferBlock(position, data, true);
			if (status != B_OK)
				return status;

			JournalBlockTagV3* tag = (JournalBlockTagV3*)next;
			tag->SetBlockNumber(number, fFeature64bits);
			if (fChecksumV3Enabled) {
				tag->checksum = B_HOST_TO_BENDIAN_INT32(
					_DataChecksum(fCurrentCommitID, (const uint8*)data));
			}
			next += _TagSize();
			if (i == 0) {
				memcpy(next, fUUID, sizeof(fUUID));
				next += sizeof(fUUID);
			}

			status = cache_next_block_in_transaction(fFilesystemBlockCache,
				fTransactionID, detached, &cookie, &number, &data, NULL);
			if (status != B_OK || i + 1 == fDescriptorTags)
				flags |= JOURNAL_FLAG_LAST_TAG;
			// For legacy tags the high half of this word stays zero.
			tag->SetFlags(flags);
			if (status != B_OK)
				break;
		}

		if (fChecksumEnabled)
			_Checksum(buffer, true);
		status_t result = _TransferBlock(descriptor, buffer, true);
		if (result != B_OK)
			return result;
		position = _WrapAroundLog(position + 1);
	}
	if (status != B_ENTRY_NOT_FOUND)
		return status;

	memset(buffer, 0, fBlockSize);
	header->MakeCommit(fCurrentCommitID);
	if (fChecksumEnabled)
		_Checksum(buffer, true);

	LogEntry* entry = new(std::nothrow) LogEntry(this,
		_WrapAroundLog(position + 1), fCurrentCommitID + 1);
	if (entry == NULL)
		return B_NO_MEMORY;

	// The journal must reach the medium before the commit, and the commit
	// before the cache can write even the first block to its home location.
	ioctl(fJournalVolume->Device(), B_FLUSH_DRIVE_CACHE);
	status = _TransferBlock(position, buffer, true);
	if (status != B_OK) {
		delete entry;
		return status;
	}
	ioctl(fJournalVolume->Device(), B_FLUSH_DRIVE_CACHE);

	fLogEnd = entry->Start();
	fCurrentCommitID++;
	{
		MutexLocker locker(fLogEntriesLock);
		fLogEntries.Add(entry);
	}
	fHasSubTransaction = false;
	if (detached) {
		fTransactionID = cache_detach_sub_transaction(fFilesystemBlockCache,
			fTransactionID, _TransactionWritten, entry);
		fUnwrittenTransactions = 1;
	} else {
		cache_end_transaction(fFilesystemBlockCache, fTransactionID,
			_TransactionWritten, entry);
		fUnwrittenTransactions = 0;
	}

	return B_OK;
}


status_t
Journal::_SaveSuperBlock()
{
	TRACE("Journal::_SaveSuperBlock()\n");
	fsblock_t physicalBlock;
	status_t status = MapBlock(0, physicalBlock);
	if (status != B_OK)
		return status;

	off_t superblockPos = physicalBlock * fBlockSize;

	JournalSuperBlock superblock;
	size_t bytesRead = read_pos(fJournalVolume->Device(), superblockPos,
		&superblock, sizeof(superblock));

	if (bytesRead != sizeof(superblock))
		return B_IO_ERROR;

	superblock.SetFirstCommitID(fFirstCommitID);
	superblock.SetLogStart(fLogStart);

	if (fChecksumEnabled)
		superblock.SetChecksum(_Checksum(&superblock));

	TRACE("Journal::SaveSuperBlock(): Write to %" B_PRIdOFF "\n",
		superblockPos);
	size_t bytesWritten = write_pos(fJournalVolume->Device(), superblockPos,
		&superblock, sizeof(superblock));

	if (bytesWritten != sizeof(superblock))
		return B_IO_ERROR;

	TRACE("Journal::_SaveSuperBlock(): Done\n");

	return B_OK;
}


status_t
Journal::_LoadSuperBlock()
{
	STATIC_ASSERT(sizeof(struct JournalHeader) == 12);
	STATIC_ASSERT(sizeof(struct JournalSuperBlock) == 1024);

	TRACE("Journal::_LoadSuperBlock()\n");
	fsblock_t superblockPos;

	status_t status = MapBlock(0, superblockPos);
	if (status != B_OK)
		return status;

	TRACE("Journal::_LoadSuperBlock(): superblock physical block: %" B_PRIu64
		"\n", superblockPos);

	JournalSuperBlock superblock;
	size_t bytesRead = read_pos(fJournalVolume->Device(), superblockPos
		* fJournalVolume->BlockSize(), &superblock, sizeof(superblock));

	if (bytesRead != sizeof(superblock)) {
		ERROR("Journal::_LoadSuperBlock(): failed to read superblock\n");
		return B_IO_ERROR;
	}

	if (!superblock.header.CheckMagic()) {
		ERROR("Journal::_LoadSuperBlock(): Invalid superblock magic %" B_PRIx32
			"\n", superblock.header.Magic());
		return B_BAD_VALUE;
	}

	if (superblock.header.BlockType() == JOURNAL_SUPERBLOCK_V1) {
		TRACE("Journal::_LoadSuperBlock(): Journal superblock version 1\n");
		fVersion = 1;
	} else if (superblock.header.BlockType() == JOURNAL_SUPERBLOCK_V2) {
		TRACE("Journal::_LoadSuperBlock(): Journal superblock version 2\n");
		fVersion = 2;
	} else {
		ERROR("Journal::_LoadSuperBlock(): Invalid superblock version\n");
		return B_BAD_VALUE;
	}

	if (fVersion >= 2) {
		TRACE("Journal::_LoadSuperBlock(): incompatible features %" B_PRIx32
			", read-only features %" B_PRIx32 "\n",
			superblock.IncompatibleFeatures(),
			superblock.ReadOnlyCompatibleFeatures());

		status = _CheckFeatures(&superblock);

		if (status != B_OK)
			return status;

		if (fChecksumEnabled) {
			if (superblock.Checksum() != _Checksum(&superblock)) {
				ERROR("Journal::_LoadSuperBlock(): Invalid checksum\n");
				return B_BAD_DATA;
			}
			fChecksumSeed = calculate_crc32c(0xffffffff, (uint8*)superblock.uuid,
				sizeof(superblock.uuid));
		}
	}

	fBlockSize = superblock.BlockSize();
	fFirstCommitID = superblock.FirstCommitID();
	fFirstLogBlock = superblock.FirstLogBlock();
	fLogStart = superblock.LogStart();
	fLogSize = superblock.NumBlocks();

	if (fBlockSize != fJournalVolume->BlockSize()
		|| fLogSize > fJournalVolume->NumBlocks() || fFirstLogBlock == 0
		|| fFirstLogBlock >= fLogSize || fLogSize - fFirstLogBlock < 4
		|| (fLogStart != 0 && (fLogStart < fFirstLogBlock || fLogStart >= fLogSize))) {
		return B_BAD_DATA;
	}

	memcpy(fUUID, superblock.uuid, sizeof(fUUID));
	fDescriptorTags = (fBlockSize - sizeof(JournalHeader) - sizeof(fUUID)
		- (fChecksumEnabled ? sizeof(JournalBlockTail) : 0)) / _TagSize();
	// Reserve one empty block and one commit block. Each descriptor
	// consumes one more block for every fDescriptorTags data blocks.
	uint32 usable = fLogSize - fFirstLogBlock - 2;
	fMaxTransactionSize = usable - (usable + (uint64)fDescriptorTags) / (fDescriptorTags + 1);

	TRACE("Journal::_LoadSuperBlock(): block size: %" B_PRIu32 ", first commit"
		" id: %" B_PRIu32 ", first log block: %" B_PRIu32 ", log start: %"
		B_PRIu32 ", log size: %" B_PRIu32 ", max transaction size: %" B_PRIu32
		"\n", fBlockSize, fFirstCommitID, fFirstLogBlock, fLogStart,
		fLogSize, fMaxTransactionSize);

	return B_OK;
}


status_t
Journal::_CheckFeatures(JournalSuperBlock* superblock)
{
	uint32 readonly = superblock->ReadOnlyCompatibleFeatures();
	uint32 incompatible = superblock->IncompatibleFeatures();
	bool hasReadonly = (readonly & ~JOURNAL_KNOWN_READ_ONLY_COMPATIBLE_FEATURES)
		!= 0;
	bool hasIncompatible = (incompatible
		& ~JOURNAL_KNOWN_INCOMPATIBLE_FEATURES) != 0;
	if (hasReadonly || hasIncompatible ) {
		ERROR("Journal::_CheckFeatures(): Unsupported features: %" B_PRIx32
			" %" B_PRIx32 "\n", readonly, incompatible);
		return B_UNSUPPORTED;
	}

	bool hasCsumV2 =
		(superblock->IncompatibleFeatures() & JOURNAL_FEATURE_INCOMPATIBLE_CSUM_V2) != 0;
	bool hasCsumV3 =
		(superblock->IncompatibleFeatures() & JOURNAL_FEATURE_INCOMPATIBLE_CSUM_V3) != 0;
	if (hasCsumV2 && hasCsumV3) {
		return B_BAD_VALUE;
	}

	if (hasCsumV2 || superblock->compatible_features != 0)
		return B_UNSUPPORTED;
	if (hasCsumV3 && superblock->checksum_type != JOURNAL_CHECKSUM_TYPE_CRC32C)
		return B_BAD_DATA;

	fChecksumEnabled = hasCsumV3;
	fChecksumV3Enabled = hasCsumV3;
	fFeature64bits =
		(superblock->IncompatibleFeatures() & JOURNAL_FEATURE_INCOMPATIBLE_64BIT) != 0;
	return B_OK;
}


uint32
Journal::_Checksum(JournalSuperBlock* superblock)
{
	uint32 oldChecksum = superblock->checksum;
	superblock->checksum = 0;
	uint32 checksum = calculate_crc32c(0xffffffff, (uint8*)superblock,
		sizeof(JournalSuperBlock));
	superblock->checksum = oldChecksum;
	return checksum;
}


bool
Journal::_Checksum(uint8* block, bool set)
{
	// Commit headers store h_chksum[0] at byte 16. Descriptors and
	// revoke records have a checksum in the last four bytes instead.
	size_t offset = ((JournalHeader*)block)->BlockType() == JOURNAL_COMMIT_BLOCK
		? 16 : fBlockSize - sizeof(JournalBlockTail);
	JournalBlockTail* field = (JournalBlockTail*)(block + offset);
	uint32 old = field->Checksum();
	field->SetChecksum(0);
	uint32 checksum = calculate_crc32c(fChecksumSeed, block, fBlockSize);
	field->SetChecksum(set ? checksum : old);
	return checksum == old;
}


size_t
Journal::_TagSize() const
{
	if (fChecksumV3Enabled)
		return sizeof(JournalBlockTagV3);
	return sizeof(JournalBlockTag) + (fFeature64bits ? sizeof(uint32) : 0);
}


status_t
Journal::Recover()
{
	if ((fFilesystemVolume->SuperBlock().IncompatibleFeatures()
			& EXT2_INCOMPATIBLE_FEATURE_RECOVER) == 0) {
		return B_OK;
	}
	if (fLogStart == 0)
		return fFilesystemVolume->ReloadAfterReplay();

	uint32 end = fFirstCommitID;
	status_t status = _WalkLog(kScan, end);
	if (status == B_OK)
		status = _WalkLog(kRevoke, end);
	if (status == B_OK)
		status = _WalkLog(kReplay, end);
	if (status != B_OK)
		return status;

	// Before starting over, make replay durable and forget the copies of
	// group descriptors and free counts used to find the journal inode.
	status = fFilesystemVolume->FlushDevice();
	if (status != B_OK)
		return status;
	ioctl(fFilesystemVolume->Device(), B_FLUSH_DRIVE_CACHE);
	fFirstCommitID = end + 1;
		// Don't reuse the ID of a possibly incomplete transaction.
	return fFilesystemVolume->ReloadAfterReplay();
}


/*!	Use one bounded parser for all three passes. Scan stops at the first
	missing commit. Validate all committed data and collect revokes before
	modifying any home blocks. Sequence numbers wrap modulo 2^32.
*/
status_t
Journal::_WalkLog(RecoveryPass pass, uint32& end)
{
	uint8* buffer = new(std::nothrow) uint8[2 * fBlockSize];
	if (buffer == NULL)
		return B_NO_MEMORY;
	ArrayDeleter<uint8> deleter(buffer);
	JournalHeader* header = (JournalHeader*)buffer;
	uint8* data = buffer + fBlockSize;
	uint32 sequence = fFirstCommitID;
	uint32 position = fLogStart;
	uint32 remaining = fLogSize - fFirstLogBlock;
	const size_t limit = fBlockSize - (fChecksumEnabled ? sizeof(JournalBlockTail) : 0);

	while (pass == kScan || sequence != end) {
		if (remaining-- == 0)
			return B_BAD_DATA;
		status_t status = _TransferBlock(position, buffer, false);
		if (status != B_OK)
			return status;
		position = _WrapAroundLog(position + 1);

		if (!header->CheckMagic() || header->Sequence() != sequence)
			break;
		uint32 type = header->BlockType();
		if (type != JOURNAL_DESCRIPTOR_BLOCK && type != JOURNAL_COMMIT_BLOCK
			&& type != JOURNAL_REVOKE_BLOCK) {
			break;
		}
		if (fChecksumEnabled && !_Checksum(buffer))
			return B_BAD_DATA;

		if (type == JOURNAL_COMMIT_BLOCK) {
			sequence++;
			continue;
		}
		if (type == JOURNAL_REVOKE_BLOCK) {
			if (pass == kRevoke) {
				status = fRevokeManager->ScanRevokeBlock(
					(JournalRevokeHeader*)header, sequence, limit, fFeature64bits);
				if (status != B_OK)
					return status;
			}
			continue;
		}

		size_t offset = sizeof(JournalHeader);
		for (;;) {
			if (offset + _TagSize() > limit || remaining-- == 0)
				return B_BAD_DATA;

			const JournalBlockTagV3* tag = (const JournalBlockTagV3*)(buffer + offset);
			uint32 flags = fChecksumV3Enabled ? tag->Flags()
				: ((const JournalBlockTag*)tag)->Flags();
			fsblock_t number = tag->BlockNumber(fFeature64bits);
			offset += _TagSize();
			if ((flags & JOURNAL_FLAG_SAME_UUID) == 0) {
				// Linux can leave the UUID slot zero in an internal journal.
				static const uint8 emptyUUID[16] = {};
				if (offset + sizeof(fUUID) > limit
					|| (memcmp(buffer + offset, fUUID, sizeof(fUUID)) != 0
						&& memcmp(buffer + offset, emptyUUID, sizeof(emptyUUID)) != 0)) {
					return B_BAD_DATA;
				}
				offset += sizeof(fUUID);
			}

			if (number >= fFilesystemVolume->NumBlocks())
				return B_BAD_DATA;
			if ((pass == kRevoke && fChecksumV3Enabled)
				|| (pass == kReplay && !fRevokeManager->Lookup(number, sequence))) {
				status = _TransferBlock(position, data, false);
				if (status != B_OK)
					return status;
				if (fChecksumV3Enabled && _DataChecksum(sequence, data)
						!= B_BENDIAN_TO_HOST_INT32(tag->checksum)) {
					return B_BAD_DATA;
				}
				if (pass == kReplay) {
					if ((flags & JOURNAL_FLAG_ESCAPED) != 0)
						((JournalHeader*)data)->magic = B_HOST_TO_BENDIAN_INT32(JOURNAL_MAGIC);
					CachedBlock cached(fFilesystemVolume);
					uint8* block = cached.SetToWritableWithoutTransaction(number, true);
					if (block == NULL)
						return B_IO_ERROR;
					memcpy(block, data, fBlockSize);
				}
			}
			position = _WrapAroundLog(position + 1);
			if ((flags & JOURNAL_FLAG_LAST_TAG) != 0)
				break;
		}
	}

	if (pass == kScan)
		end = sequence;
	return sequence == end ? B_OK : B_BAD_DATA;
}


status_t
Journal::_FlushLog(bool canWait, bool flushBlocks)
{
	TRACE("Journal::_FlushLog()\n");
	status_t status = canWait ? recursive_lock_lock(&fLock)
		: recursive_lock_trylock(&fLock);

	TRACE("Journal::_FlushLog(): Acquired fLock, recursion: %" B_PRId32 "\n",
		recursive_lock_get_recursion(&fLock));
	if (status != B_OK)
		return status;

	if (recursive_lock_get_recursion(&fLock) > 1) {
		// Called from inside a transaction
		recursive_lock_unlock(&fLock);
		TRACE("Journal::_FlushLog(): Called from a transaction. Leaving...\n");
		return B_OK;
	}

	// If the transaction is too large, only the part before its sub transaction
	// is written, and the rest is left for another round.
	size_t size;
	while (fUnwrittenTransactions != 0 && (size = _FullTransactionSize()) != 0) {
		status = _WriteTransactionToLog();
		if (status == B_OK && fUnwrittenTransactions != 0
			&& _FullTransactionSize() >= size) {
			// Nothing was written: there is nothing before the sub transaction,
			// and that alone is too large.
			status = B_BUFFER_OVERFLOW;
		}
		if (status != B_OK) {
			ERROR("Journal::_FlushLog(): Failed flushing transaction: %s\n",
				strerror(status));
			recursive_lock_unlock(&fLock);
			return status;
		}
	}

	TRACE("Journal::_FlushLog(): Attempting to flush journal volume at %p\n",
		fJournalVolume);

	// TODO: Not sure this is correct. Need to review...
	// NOTE: Not correct. Causes double lock of a block cache mutex
	// TODO: Need some other way to synchronize the journal...
	/*status = fJournalVolume->FlushDevice();
	if (status != B_OK)
		return status;*/

	TRACE("Journal::_FlushLog(): Flushed journal volume\n");

	if (flushBlocks) {
		TRACE("Journal::_FlushLog(): Attempting to flush file system volume "
			"at %p\n", fFilesystemVolume);
		status = fFilesystemVolume->FlushDevice();
		if (status == B_OK)
			TRACE("Journal::_FlushLog(): Flushed file system volume\n");
	}

	TRACE("Journal::_FlushLog(): Finished. Releasing lock\n");

	recursive_lock_unlock(&fLock);

	TRACE("Journal::_FlushLog(): Done, final status: %s\n", strerror(status));
	return status;
}


inline uint32
Journal::_WrapAroundLog(uint32 block)
{
	TRACE("Journal::_WrapAroundLog()\n");
	if (block >= fLogSize)
		return block - fLogSize + fFirstLogBlock;
	else
		return block;
}


size_t
Journal::_CurrentTransactionSize() const
{
	TRACE("Journal::_CurrentTransactionSize(): transaction %" B_PRIu32 "\n",
		fTransactionID);

	size_t count;

	if (fHasSubTransaction) {
		count = cache_blocks_in_sub_transaction(fFilesystemBlockCache,
			fTransactionID);

		TRACE("\tSub transaction size: %" B_PRIuSIZE "\n", count);
	} else {
		count =  cache_blocks_in_transaction(fFilesystemBlockCache,
			fTransactionID);

		TRACE("\tTransaction size: %" B_PRIuSIZE "\n", count);
	}

	return count;
}


size_t
Journal::_FullTransactionSize() const
{
	TRACE("Journal::_FullTransactionSize(): transaction %" B_PRIu32 "\n",
		fTransactionID);
	TRACE("\tFile sytem block cache: %p\n", fFilesystemBlockCache);

	size_t count = cache_blocks_in_transaction(fFilesystemBlockCache,
		 fTransactionID);

	TRACE("\tFull transaction size: %" B_PRIuSIZE "\n", count);

	return count;
}


/*!	The number of blocks that a transaction of \a size blocks takes in the log,
	together with its descriptor and commit blocks.
*/
size_t
Journal::_LogBlocks(size_t size) const
{
	return size + (size + fDescriptorTags - 1) / fDescriptorTags + 1;
}


size_t
Journal::_MainTransactionSize() const
{
	TRACE("Journal::_MainTransactionSize(): transaction %" B_PRIu32 "\n",
		fTransactionID);

	size_t count =  cache_blocks_in_main_transaction(fFilesystemBlockCache,
		fTransactionID);

	TRACE("\tMain transaction size: %" B_PRIuSIZE "\n", count);

	return count;
}


status_t
Journal::_TransactionDone(bool success)
{
	// Don't group a freeing operation with a later allocation. Otherwise
	// detaching the latter could put old metadata back into the log after
	// CheckpointBeforeReuse() has already run for its new owner.
	bool freed = fBlocksFreed;
	fBlocksFreed = false;
	if (!success) {
		if (fHasSubTransaction) {
			TRACE("Journal::_TransactionDone(): transaction %" B_PRIu32
				" failed, aborting subtransaction\n", fTransactionID);
			cache_abort_sub_transaction(fFilesystemBlockCache, fTransactionID);
			// parent is unaffected
		} else {
			TRACE("Journal::_TransactionDone(): transaction %" B_PRIu32
				" failed, aborting\n", fTransactionID);
			cache_abort_transaction(fFilesystemBlockCache, fTransactionID);
			fUnwrittenTransactions = 0;
		}

		TRACE("Journal::_TransactionDone(): returning B_OK\n");
		return B_OK;
	}

	// If possible, delay flushing the transaction
	uint32 size = _FullTransactionSize();
	TRACE("Journal::_TransactionDone(): full transaction size: %" B_PRIu32
		", max transaction size: %" B_PRIu32 ", free log blocks: %" B_PRIu32
		"\n", size, fMaxTransactionSize, FreeLogBlocks());
	if (!freed && fMaxTransactionSize > 0 && size < fMaxTransactionSize) {
		TRACE("Journal::_TransactionDone(): delaying flush of transaction "
			"%" B_PRIu32 "\n", fTransactionID);

		fUnwrittenTransactions++;
		TRACE("Journal::_TransactionDone(): returning B_OK\n");
		return B_OK;
	}

	status_t status = _WriteTransactionToLog();
	if (status == B_OK && freed && fUnwrittenTransactions != 0)
		status = _WriteTransactionToLog();
	return status;
}


/*static*/ void
Journal::_TransactionWritten(int32 transactionID, int32 event, void* _logEntry)
{
	LogEntry* logEntry = (LogEntry*)_logEntry;

	TRACE("Journal::_TransactionWritten(): Transaction %" B_PRIu32
		" checkpointed\n", transactionID);

	Journal* journal = logEntry->GetJournal();

	TRACE("Journal::_TransactionWritten(): log entry: %p, journal: %p\n",
		logEntry, journal);
	TRACE("Journal::_TransactionWritten(): log entries: %p\n",
		&journal->fLogEntries);

	mutex_lock(&journal->fLogEntriesLock);

	TRACE("Journal::_TransactionWritten(): first log entry: %p\n",
		journal->fLogEntries.First());
	if (logEntry == journal->fLogEntries.First()) {
		TRACE("Journal::_TransactionWritten(): Moving start of log to %"
			B_PRIu32 "\n", logEntry->Start());
		// Ensure the checkpoint is durable before retiring its log entries.
		ioctl(journal->fFilesystemVolume->Device(), B_FLUSH_DRIVE_CACHE);
		journal->fLogStart = logEntry->Start();
		journal->fFirstCommitID = logEntry->CommitID();
		TRACE("Journal::_TransactionWritten(): Setting commit ID to %" B_PRIu32
			"\n", logEntry->CommitID());

		if (journal->_SaveSuperBlock() != B_OK)
			panic("ext2: Failed to write journal superblock\n");
		ioctl(journal->fJournalVolume->Device(), B_FLUSH_DRIVE_CACHE);
	} else {
		// An earlier transaction is still needed, and so is this part of the
		// log. It becomes free together with the one of the entry before.
		LogEntry* previous = journal->fLogEntries.GetPrevious(logEntry);
		if (previous != NULL)
			previous->SetTo(logEntry->Start(), logEntry->CommitID());
	}

	TRACE("Journal::_TransactionWritten(): Removing log entry\n");
	journal->fLogEntries.Remove(logEntry);

	TRACE("Journal::_TransactionWritten(): Unlocking entries list\n");
	mutex_unlock(&journal->fLogEntriesLock);

	TRACE("Journal::_TransactionWritten(): Deleting log entry at %p\n", logEntry);
	delete logEntry;
}


/*static*/ void
Journal::_TransactionIdle(int32 transactionID, int32 event, void* _journal)
{
	Journal* journal = (Journal*)_journal;
	journal->_FlushLog(false, false);
}
