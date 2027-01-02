/*
 * Copyright 2010, Haiku Inc. All rights reserved.
 * This file may be used under the terms of the MIT License.
 *
 * Authors:
 *		Janito V. Ferreira Filho
 */


#include "HTreeEntryIterator.h"

#include <new>

#include "CachedBlock.h"
#include "CRCTable.h"
#include "HTree.h"
#include "Inode.h"


//#define TRACE_EXT2
#ifdef TRACE_EXT2
#	define TRACE(x...) dprintf("\33[34mext2:\33[0m " x)
#else
#	define TRACE(x...) ;
#endif
#define ERROR(x...) dprintf("\33[34mext2:\33[0m " x)


HTreeEntryIterator::HTreeEntryIterator(off_t offset, Inode* directory)
	:
	fDirectory(directory),
	fVolume(directory->GetVolume()),
	fHash(0),
	fLimit(0),
	fCount(0),
	fBlockSize(directory->GetVolume()->BlockSize()),
	fParent(NULL),
	fChild(NULL)
{
	fInitStatus = fDirectory->FindBlock(offset, fBlockNum);
	
	if (fInitStatus == B_OK) {
		fFirstEntry = offset / sizeof(HTreeEntry);
		fCurrentEntry = fFirstEntry;
	}
	fStartEntry = fCurrentEntry;
	fStartBlockNum = fBlockNum;

	TRACE("HTreeEntryIterator::HTreeEntryIterator(): created %p, block %" B_PRIu64 ", "
		"entry no. %u, parent: %p\n", this, fBlockNum, fCurrentEntry,
		fParent);
}


HTreeEntryIterator::HTreeEntryIterator(fsblock_t block, uint32 blockSize,
	Inode* directory, HTreeEntryIterator* parent)
	:
	fDirectory(directory),
	fVolume(directory->GetVolume()),
	fHash(0),
	fLimit(0),
	fCount(0),
	fFirstEntry(1),
	fCurrentEntry(1),
	fBlockSize(blockSize),
	fBlockNum(block),
	fParent(parent),
	fChild(NULL)
{
	// fCurrentEntry is initialized to 1 to skip the fake directory entry
	fStartEntry = fCurrentEntry;
	fStartBlockNum = fBlockNum;
	fInitStatus = B_OK;

	TRACE("HTreeEntryIterator::HTreeEntryIterator(): created %p, block %"
		B_PRIu64 ", parent: %p\n", this, block, fParent);
}


status_t
HTreeEntryIterator::Init()
{
	TRACE("HTreeEntryIterator::Init() first entry: %u\n",
		fFirstEntry);
	
	if (fInitStatus != B_OK)
		return fInitStatus;

	CachedBlock cached(fVolume);
	const uint8* block = cached.SetTo(fBlockNum);
	if (block == NULL) {
		ERROR("Failed to read htree entry block.\n");
		fCount = fLimit = 0;
		return B_IO_ERROR;
	}

	HTreeCountLimit* countLimit = (HTreeCountLimit*)(
		&((HTreeEntry*)block)[fFirstEntry]);

	fCount = countLimit->Count();
	fLimit = countLimit->Limit();

	if (fCount > fLimit) {
		ERROR("HTreeEntryIterator::Init() bad fCount %u (fLimit %u)\n",
			fCount, fLimit);
		fCount = fLimit = 0;
		return B_ERROR;
	}

	uint32 maxSize = fBlockSize;
	if (fVolume->HasMetaGroupChecksumFeature())
		maxSize -= sizeof(ext2_htree_tail);

	if (fLimit != maxSize / sizeof(HTreeEntry) - fFirstEntry) {
		ERROR("HTreeEntryIterator::Init() bad fLimit %u should be %" B_PRIu32
			" at block %" B_PRIu64 "\n", fLimit,
			(uint32)(maxSize / sizeof(HTreeEntry) - fFirstEntry), fBlockNum);
		fCount = fLimit = 0;
		return B_ERROR;
	}

	TRACE("HTreeEntryIterator::Init() count %u limit %u\n",
		fCount, fLimit);

	return B_OK;
}


HTreeEntryIterator::~HTreeEntryIterator()
{
	TRACE("HTreeEntryIterator::~HTreeEntryIterator(): %p, parent: %p\n", this,
		fParent);
	delete fParent;
	TRACE("HTreeEntryIterator::~HTreeEntryIterator(): Deleted the parent\n");
}


status_t
HTreeEntryIterator::Lookup(uint32 hash, int indirections,
	DirectoryIterator** directoryIterator, bool& detachRoot)
{
	TRACE("HTreeEntryIterator::Lookup()\n");

	fHash = hash;

	if (fCount == 0)
		return B_ENTRY_NOT_FOUND;

	CachedBlock cached(fVolume);
	const uint8* block = cached.SetTo(fBlockNum);
	if (block == NULL) {
		ERROR("Failed to read htree entry block.\n");
		// Fallback to linear search
		*directoryIterator = new(std::nothrow)
			DirectoryIterator(fDirectory);

		if (*directoryIterator == NULL)
			return B_NO_MEMORY;

		return B_OK;
	}

	HTreeEntry* start = (HTreeEntry*)block + fCurrentEntry + 1;
	HTreeEntry* end = (HTreeEntry*)block + fCount + fFirstEntry - 1;
	HTreeEntry* middle = start;
	
	TRACE("HTreeEntryIterator::Lookup() current entry: %u\n",
		fCurrentEntry);
	TRACE("HTreeEntryIterator::Lookup() indirections: %d s:%p m:%p e:%p\n",
		indirections, start, middle, end);

	while (start <= end) {
		middle = (HTreeEntry*)((end - start) / 2
			+ start);

		TRACE("HTreeEntryIterator::Lookup() indirections: %d s:%p m:%p e:%p\n",
			indirections, start, middle, end);

		TRACE("HTreeEntryIterator::Lookup() %" B_PRIx32 " %" B_PRIx32 "\n",
			hash, middle->Hash());

		if (hash >= middle->Hash())
			start = middle + 1;
		else
			end = middle - 1;
	}

	--start;

	fCurrentEntry = ((uint8*)start - block) / sizeof(HTreeEntry);
	fStartEntry = fCurrentEntry;
	fStartBlockNum = fBlockNum;

	if (indirections == 0) {
		TRACE("HTreeEntryIterator::Lookup(): Creating an indexed directory "
			"iterator starting at block: %" B_PRIu32 ", hash: 0x%" B_PRIx32
			"\n", start->Block(), start->Hash());
		*directoryIterator = new(std::nothrow)
			DirectoryIterator(fDirectory, start->Block() * fBlockSize, this);

		if (*directoryIterator == NULL)
			return B_NO_MEMORY;

		detachRoot = true;
		return B_OK;
	}

	TRACE("HTreeEntryIterator::Lookup(): Creating a HTree entry iterator "
		"starting at block: %" B_PRIu32 ", hash: 0x%" B_PRIx32 "\n",
		start->Block(), start->Hash());
	fsblock_t blockNum;
	status_t status = fDirectory->FindBlock(start->Block() * fBlockSize,
		blockNum);
	if (status != B_OK)
		return status;

	delete fChild;

	fChild = new(std::nothrow) HTreeEntryIterator(blockNum, fBlockSize,
		fDirectory, this);
	if (fChild == NULL)
		return B_NO_MEMORY;
	
	status = fChild->Init();
	if (status != B_OK)
		return status;
	
	return fChild->Lookup(hash, indirections - 1, directoryIterator,
		detachRoot);
}


/*!	Moves on to the next block, if that has more names with the hash that was
	looked up: its own hash is the same one then, with the lowest bit set.
	Otherwise, nothing is changed, and B_ENTRY_NOT_FOUND is returned.
*/
status_t
HTreeEntryIterator::GetNext(uint32& childBlock)
{
	TRACE("HTreeEntryIterator::GetNext(): current entry: %u count: %u, "
		"limit: %u\n", fCurrentEntry, fCount, fLimit);

	const bool endOfBlock = fCurrentEntry + 1 >= fCount + fFirstEntry;
	if (endOfBlock) {
		TRACE("HTreeEntryIterator::GetNext(): end of entries in the block\n");
		if (fParent == NULL) {
			TRACE("HTreeEntryIterator::GetNext(): block was the root block\n");
			return B_ENTRY_NOT_FOUND;
		}

		uint32 logicalBlock;
		status_t status = fParent->GetNext(logicalBlock);
		if (status != B_OK)
			return status;

		TRACE("HTreeEntryIterator::GetNext(): moving to next block: %" B_PRIx32
			"\n", logicalBlock);

		status = fDirectory->FindBlock((off_t)logicalBlock * fBlockSize,
			fBlockNum);
		if (status != B_OK)
			return status;

		fFirstEntry = 1; // Skip fake directory entry
		fCurrentEntry = 1;
		status = Init();
		if (status != B_OK)
			return status;
	}

	CachedBlock cached(fVolume);
	const uint8* block = cached.SetTo(fBlockNum);
	if (block == NULL)
		return B_IO_ERROR;

	const HTreeEntry* entries = (const HTreeEntry*)block;
	if (!endOfBlock) {
		// (The first entry of a block has no hash, it is the one in the parent)
		if ((entries[fCurrentEntry + 1].Hash() & ~1) != fHash)
			return B_ENTRY_NOT_FOUND;
		fCurrentEntry++;
	}

	childBlock = entries[fCurrentEntry].Block();
	TRACE("HTreeEntryIterator::GetNext(): next block: %" B_PRIu32 "\n",
		childBlock);

	return B_OK;
}


/*!	Goes back to the block that Lookup() found, after GetNext() was called. */
void
HTreeEntryIterator::Restart()
{
	fCurrentEntry = fStartEntry;
	if (fBlockNum != fStartBlockNum) {
		fBlockNum = fStartBlockNum;
		Init();
			// (an error leaves no entries)
	}
	if (fParent != NULL)
		fParent->Restart();
}


bool
HTreeEntryIterator::IsFull() const
{
	return fCount >= fLimit;
}


/*!	Make room for one more leaf pointer. The caller has appended an empty
	index block at logicalBlock, and will insert after the current entry.
*/
status_t
HTreeEntryIterator::Split(Transaction& transaction, uint32 logicalBlock)
{
	if (fCount != fLimit || fCount < 2 || fCurrentEntry < fFirstEntry
		|| fCurrentEntry >= fFirstEntry + fCount) {
		return B_BAD_DATA;
	}
	if (fParent != NULL && fParent->IsFull())
		return B_DEVICE_FULL;

	fsblock_t physical;
	status_t status = fDirectory->FindBlock((off_t)logicalBlock * fBlockSize,
		physical);
	if (status != B_OK)
		return status;
	if (physical == 0 || physical == fBlockNum)
		return B_BAD_DATA;

	CachedBlock oldBlock(fVolume);
	CachedBlock newBlock(fVolume);
	uint8* oldData = oldBlock.SetToWritable(transaction, fBlockNum);
	uint8* newData = newBlock.SetToWritable(transaction, physical, true);
	if (oldData == NULL || newData == NULL)
		return B_IO_ERROR;

	HTreeEntry* entries = (HTreeEntry*)oldData + fFirstEntry;
	HTreeIndirectNode* node = (HTreeIndirectNode*)newData;
	node->fake_entry.SetEntryLength(fBlockSize);

	// The root has less space than an indirect node. Move all its entries
	// down on the first split. Later split full indirect nodes in half.
	const uint16 keep = fParent == NULL ? 0 : fCount / 2;
	const uint16 moved = fCount - keep;
	uint32 size = fBlockSize - sizeof(HTreeIndirectNode);
	if (fVolume->HasMetaGroupChecksumFeature())
		size -= sizeof(ext2_htree_tail);

	memcpy(node->entries, entries + keep, moved * sizeof(HTreeEntry));
	HTreeCountLimit* limits = (HTreeCountLimit*)node->entries;
	limits->SetCount(moved);
	limits->SetLimit(size / sizeof(HTreeEntry));

	HTreeEntryIterator sibling(physical, fBlockSize, fDirectory, NULL);
	sibling.fCount = moved;
	sibling._SetHTreeEntryChecksum(newData);

	const uint16 current = fCurrentEntry - fFirstEntry;
	if (fParent == NULL) {
		HTreeRoot* root = (HTreeRoot*)oldData;
		root->indirection_levels = 1;
		entries[0].SetBlock(logicalBlock);
		fCount = 1;
	} else {
		// The first hash is implicit in a node. Keep its collision bit
		// in the parent when it moves there.
		uint32 hash = entries[keep].Hash();
		status = fParent->InsertEntry(transaction, hash, logicalBlock, hash & 1);
		if (status != B_OK)
			return status;
		fCount = keep;
	}
	((HTreeCountLimit*)entries)->SetCount(fCount);
	_SetHTreeEntryChecksum(oldData);

	if (current >= keep) {
		fFirstEntry = 1;
		fCurrentEntry = fFirstEntry + current - keep;
		fBlockNum = physical;
		fCount = moved;
		fLimit = limits->Limit();
	}
	return B_OK;
}


/*!	\a hasCollision tells that the names in the new block begin with the hash the
	block before it ends with.
*/
status_t
HTreeEntryIterator::InsertEntry(Transaction& transaction, uint32 hash,
	uint32 blockNum, bool hasCollision)
{
	TRACE("HTreeEntryIterator::InsertEntry(): block num: %" B_PRIu64 "\n",
		fBlockNum);
	CachedBlock cached(fVolume);

	uint8* blockData = cached.SetToWritable(transaction, fBlockNum);
	if (blockData == NULL)
		return B_IO_ERROR;

	HTreeEntry* entries = (HTreeEntry*)blockData;

	HTreeCountLimit* countLimit = (HTreeCountLimit*)&entries[fFirstEntry];
	uint16 count = countLimit->Count();

	if (count >= countLimit->Limit())
		return B_DEVICE_FULL;

	TRACE("HTreeEntryIterator::InsertEntry(): Inserting node. Count: %u, "
		"current entry: %u\n", count, fCurrentEntry);

	if (count > 0) {
		TRACE("HTreeEntryIterator::InsertEntry(): memmove(%u, %u, %u)\n",
			fCurrentEntry + 2, fCurrentEntry + 1, count + fFirstEntry
				- fCurrentEntry - 1);
		memmove(&entries[fCurrentEntry + 2], &entries[fCurrentEntry + 1],
			(count + fFirstEntry - fCurrentEntry - 1) * sizeof(HTreeEntry));
	}

	entries[fCurrentEntry + 1].SetHash(hasCollision ? hash | 1 : hash & ~1);
	entries[fCurrentEntry + 1].SetBlock(blockNum);
	fCount = count + 1;
	countLimit->SetCount(fCount);

	_SetHTreeEntryChecksum(blockData);

	return B_OK;
}


ext2_htree_tail*
HTreeEntryIterator::_HTreeEntryTail(uint8* block) const
{
	HTreeEntry* entries = (HTreeEntry*)block;
	HTreeCountLimit* countLimit = (HTreeCountLimit*)&entries[fFirstEntry];
	uint16 limit = countLimit->Limit();
	return (ext2_htree_tail*)(&entries[fFirstEntry + limit]);
}


uint32
HTreeEntryIterator::_Checksum(uint8* block) const
{
	uint32 number = fDirectory->ID();
	uint32 checksum = calculate_crc32c(fVolume->ChecksumSeed(),
		(uint8*)&number, sizeof(number));
	uint32 gen = fDirectory->Node().generation;
	checksum = calculate_crc32c(checksum, (uint8*)&gen, sizeof(gen));
	checksum = calculate_crc32c(checksum, block,
		(fFirstEntry + fCount) * sizeof(HTreeEntry));
	ext2_htree_tail dummy = {};
	checksum = calculate_crc32c(checksum, (uint8*)&dummy, sizeof(dummy));
	return checksum;
}


void
HTreeEntryIterator::_SetHTreeEntryChecksum(uint8* block)
{
	if (fVolume->HasMetaGroupChecksumFeature()) {
		ext2_htree_tail* tail = _HTreeEntryTail(block);
		tail->reserved = 0;
		tail->checksum = _Checksum(block);
	}
}

