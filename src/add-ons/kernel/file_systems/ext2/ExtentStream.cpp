/*
 * Copyright 2001-2011, Haiku Inc. All rights reserved.
 * This file may be used under the terms of the MIT License.
 *
 * Authors:
 *		Jérôme Duval
 */


#include "ExtentStream.h"

#include <AutoDeleter.h>
#include <string.h>

#include "CachedBlock.h"
#include "Inode.h"
#include "Volume.h"


#undef ASSERT
//#define TRACE_EXT2
#ifdef TRACE_EXT2
#	define TRACE(x...) dprintf("\33[34mext2:\33[0m ExtentStream::" x)
#	define ASSERT(x) { if (!(x)) kernel_debugger("ext2: assert failed: " #x "\n"); }
#else
#	define TRACE(x...) ;
#	define ASSERT(x) ;
#endif
#define ERROR(x...)	dprintf("\33[34mext2:\33[0m ExtentStream::" x)


ExtentStream::ExtentStream(Volume* volume, Inode* inode,
	ext2_extent_stream* stream, off_t size)
	:
	fVolume(volume),
	fInode(inode),
	fStream(stream),
	fFirstBlock(volume->FirstDataBlock()),
	fAllocatedPos(fFirstBlock),
	fSize(size)
{
	fNumBlocks = size == 0 ? 0 : ((size - 1) >> fVolume->BlockShift()) + 1;
}


ExtentStream::~ExtentStream()
{
}


status_t
ExtentStream::FindBlock(off_t offset, fsblock_t& block, uint32 *_count)
{
	fileblock_t index = offset >> fVolume->BlockShift();
	TRACE("FindBlock(%" B_PRIdOFF ", %" B_PRIu64 ")\n", offset, index);

	if (offset >= fSize) {
		TRACE("FindBlock: offset larger than inode size\n");
		return B_ENTRY_NOT_FOUND;
	}

	ext2_extent_stream *stream = fStream;
	if (_CheckHeader(stream, false, -1) != B_OK) {
		ERROR("FindBlock() invalid header in inode\n");
		return B_BAD_DATA;
	}

	// where a hole behind the last extent of a leaf ends
	fileblock_t endIndex
		= (fSize + fVolume->BlockSize() - 1) >> fVolume->BlockShift();

	CachedBlock cached(fVolume);
	while (stream->extent_header.Depth() != 0) {
		TRACE("FindBlock() depth %d\n",
			stream->extent_header.Depth());
		int32 depth = stream->extent_header.Depth();
		int32 i = 1;
		while (i < stream->extent_header.NumEntries()
			&& stream->extent_index[i].LogicalBlock() <= index) {
			i++;
		}
		TRACE("FindBlock() getting index %" B_PRId32 " at %" B_PRIu64 "\n",
			i - 1, stream->extent_index[i - 1].PhysicalBlock());
		if (i < stream->extent_header.NumEntries()
			&& stream->extent_index[i].LogicalBlock() < endIndex) {
			endIndex = stream->extent_index[i].LogicalBlock();
		}
		stream = (ext2_extent_stream *)cached.SetTo(
			stream->extent_index[i - 1].PhysicalBlock());
		if (stream == NULL)
			return B_BAD_DATA;
		if (_CheckHeader(stream, true, depth - 1) != B_OK) {
			ERROR("FindBlock() invalid header\n");
			return B_BAD_DATA;
		}
		if (!fInode->VerifyExtentChecksum(stream)) {
			ERROR("FindBlock() invalid checksum\n");
			return B_BAD_DATA;
		}
	}

	// Find the first extent starting strictly after index. The result can
	// be zero even in a full leaf when the file begins with a hole.
	int32 extentIndex = 0;
	int32 end = stream->extent_header.NumEntries();
	while (extentIndex < end) {
		int32 middle = (extentIndex + end) / 2;
		if (stream->extent_entries[middle].LogicalBlock() <= index)
			extentIndex = middle + 1;
		else
			end = middle;
	}

	if (extentIndex == 0) {
		// sparse block at the beginning of the stream
		block = 0;
		if (_count != NULL) {
			*_count = stream->extent_header.NumEntries() == 0
				? endIndex - index
				: stream->extent_entries[0].LogicalBlock() - index;
		}
		TRACE("FindBlock() sparse block index %" B_PRIu64 " at beginning of "
			"stream\n", index);
		return B_OK;
	}

	const ext2_extent_entry& extent = stream->extent_entries[extentIndex - 1];
		// the extent supposedly containing the offset
	fileblock_t diff = index - extent.LogicalBlock();
	if (diff >= extent.Length()) {
		// sparse block between extends or at the end of the stream
		TRACE("FindBlock() sparse block index %" B_PRIu64 " at %" B_PRIu32
			"\n", index, extent.LogicalBlock());
		block = 0;
		if (_count != NULL) {
			*_count = stream->extent_header.NumEntries() == extentIndex
				? endIndex - index
				: stream->extent_entries[extentIndex].LogicalBlock() - index;
		}
		return B_OK;
	}

	// What was allocated, but never written, is zero
	block = extent.IsUnwritten() ? 0 : extent.PhysicalBlock() + diff;
	if (_count != NULL)
		*_count = extent.Length() - diff;

	TRACE("FindBlock(offset %" B_PRIdOFF "): %" B_PRIu64 " %" B_PRIu32
		"\n", offset, block, _count != NULL ? *_count : 1);

	return B_OK;
}


/*!	Insert one run into a hole, or convert part of an unwritten extent.
	FindBlock() has limited count to the next extent or index boundary.
*/
status_t
ExtentStream::FillHole(Transaction& transaction, uint32 start, uint32& count,
	off_t& added)
{
	if (_CheckHeader(fStream, false, -1) != B_OK
		|| fStream->extent_header.MaxEntries() == 0) {
		return B_BAD_DATA;
	}

	added = 0;
	ext2_extent_index unused = {};
	return _FillHole(transaction, fStream, start, count, added, unused);
}


status_t
ExtentStream::_FillHole(Transaction& transaction, ext2_extent_stream* node,
	uint32 start, uint32& count, off_t& added, ext2_extent_index& sibling)
{
	ext2_extent_header& header = node->extent_header;
	uint16 n = header.NumEntries();
	if (header.Depth() != 0) {
		ext2_extent_index* indices = node->extent_index;
		uint16 i = 0;
		while (i + 1 < n && indices[i + 1].LogicalBlock() <= start)
			i++;

		CachedBlock cached(fVolume);
		ext2_extent_stream* child = (ext2_extent_stream*)cached.SetToWritable(
			transaction, indices[i].PhysicalBlock());
		if (child == NULL)
			return B_IO_ERROR;
		if (_CheckHeader(child, true, header.Depth() - 1) != B_OK
			|| !fInode->VerifyExtentChecksum(child)) {
			return B_BAD_DATA;
		}

		ext2_extent_index right = {};
		status_t status = _FillHole(transaction, child, start, count,
			added, right);
		if (status != B_OK)
			return status;

		// A hole can precede the first extent of the whole tree.
		if (start < indices[i].LogicalBlock())
			indices[i].SetLogicalBlock(start);
		if (right.PhysicalBlock() != 0) {
			return _Replace(transaction, node, i + 1, 0, &right, 1, added,
				sibling);
		}
		fInode->SetExtentChecksum(node);
		return B_OK;
	}

	ext2_extent_entry* entries = node->extent_entries;
	uint16 i = 0;
	while (i < n && entries[i].LogicalBlock() <= start)
		i++;

	ext2_extent_entry replacement[3] = {};
	uint16 length = 0;
	uint16 remove = 0;
	if (i > 0
		&& start - entries[i - 1].LogicalBlock() < entries[i - 1].Length()) {
		// Reuse the existing blocks. The parts on either side must
		// continue to read as zeros.
		const ext2_extent_entry& old = entries[--i];
		if (!old.IsUnwritten())
			return B_BAD_DATA;
		uint16 before = start - old.LogicalBlock();
		if (before + count > old.Length())
			return B_BAD_DATA;
		if (before != 0) {
			replacement[length] = old;
			replacement[length++].SetLength(before, true);
		}
		replacement[length].SetLogicalBlock(start);
		replacement[length].SetPhysicalBlock(old.PhysicalBlock() + before);
		replacement[length++].SetLength(count);

		uint16 after = old.Length() - before - count;
		if (after != 0) {
			replacement[length].SetLogicalBlock(start + count);
			replacement[length].SetPhysicalBlock(
				old.PhysicalBlock() + before + count);
			replacement[length++].SetLength(after, true);
		}
		remove = 1;
	} else {
		uint32 group = 0;
		uint32 allocated;
		status_t status = fVolume->AllocateBlocks(transaction, 1,
			min_c(count, EXT2_EXTENT_MAX_LENGTH), group, fAllocatedPos,
			allocated);
		if (status != B_OK)
			return status;
		count = allocated;
		added += allocated;
		replacement[0].SetLogicalBlock(start);
		replacement[0].SetPhysicalBlock(fAllocatedPos);
		replacement[0].SetLength(count);
		length = 1;
	}
	return _Replace(transaction, node, i, remove, replacement, length, added,
		sibling);
}


/*!	Leaf and index records are both 12 bytes and start with the logical
	block number. A split returns the new right-hand index to the caller.
	The inline root can always fit in one external block when it grows.
*/
status_t
ExtentStream::_Replace(Transaction& transaction, ext2_extent_stream* node,
	uint16 index, uint16 remove, const void* records, uint16 length,
	off_t& added, ext2_extent_index& sibling)
{
	ext2_extent_header& header = node->extent_header;
	const uint16 total = header.NumEntries() - remove + length;
	const size_t size = sizeof(ext2_extent_entry);
	const size_t tail = (header.NumEntries() - index - remove) * size;
	uint8* entries = (uint8*)node->extent_entries;
	if (total <= header.MaxEntries()) {
		memmove(entries + (index + length) * size,
			entries + (index + remove) * size, tail);
		memcpy(entries + index * size, records, length * size);
		header.SetNumEntries(total);
		fInode->SetExtentChecksum(node);
		return B_OK;
	}

	if (node == fStream && header.Depth() == EXT2_EXTENT_MAX_DEPTH)
		return B_FILE_TOO_LARGE;

	uint8* all = (uint8*)malloc(total * size);
	if (all == NULL)
		return B_NO_MEMORY;
	MemoryDeleter deleter(all);
	memcpy(all, entries, index * size);
	memcpy(all + index * size, records, length * size);
	memcpy(all + (index + length) * size, entries + (index + remove) * size,
		tail);

	uint32 group = 0;
	uint32 allocated;
	fsblock_t physical = fFirstBlock;
	status_t status = fVolume->AllocateBlocks(transaction, 1, 1, group,
		physical, allocated);
	if (status != B_OK)
		return status;
	added++;

	CachedBlock cached(fVolume);
	ext2_extent_stream* right = (ext2_extent_stream*)cached.SetToWritable(
		transaction, physical, true);
	if (right == NULL)
		return B_IO_ERROR;
	uint16 keep = node == fStream ? 0 : total / 2;
	right->extent_header = header;
	right->extent_header.SetMaxEntries((fVolume->BlockSize()
		- sizeof(header) - sizeof(ext2_extent_tail)) / size);
	right->extent_header.SetNumEntries(total - keep);
	memcpy(right->extent_entries, all + keep * size, (total - keep) * size);
	fInode->SetExtentChecksum(right);

	ext2_extent_index link = {};
	link.SetLogicalBlock(right->extent_entries[0].LogicalBlock());
	link.SetPhysicalBlock(physical);
	if (node == fStream) {
		header.SetNumEntries(1);
		header.SetDepth(header.Depth() + 1);
		node->extent_index[0] = link;
	} else {
		memcpy(entries, all, keep * size);
		header.SetNumEntries(keep);
		fInode->SetExtentChecksum(node);
		sibling = link;
	}
	return B_OK;
}


status_t
ExtentStream::Enlarge(Transaction& transaction, off_t& numBlocks)
{
	TRACE("Enlarge(): current size: %" B_PRIdOFF ", target size: %" B_PRIdOFF
		"\n", fNumBlocks, numBlocks);
	
	// Other systems can allocate blocks behind the end of a file
	off_t targetBlocks = numBlocks;
	off_t freed;
	status_t status = _FreeBlocks(transaction, fNumBlocks, freed);
	if (status != B_OK)
		return status;

	numBlocks = targetBlocks - fNumBlocks - freed;
	uint32 allocated = 0;

	while (fNumBlocks < targetBlocks) {
		// allocate new blocks
		uint32 blockGroup = (fAllocatedPos - fFirstBlock)
				/ fVolume->BlocksPerGroup();
		
		if (allocated == 0) {
			status_t status = fVolume->AllocateBlocks(transaction, 1,
				targetBlocks - fNumBlocks, blockGroup, fAllocatedPos,
				allocated);
			if (status != B_OK) {
				ERROR("Enlarge(): AllocateBlocks() failed()\n");
				return status;
			}
		}

		ASSERT(_CheckBlock(fStream, fAllocatedPos) == B_OK);

		ext2_extent_stream *stream = fStream;
		if (_CheckHeader(stream, false, -1) != B_OK)
			return B_BAD_DATA;
		fsblock_t path[stream->extent_header.Depth()];
	
		// search for the leaf
		CachedBlock cached(fVolume);
		int32 level = -1;
		for (; stream->extent_header.Depth() != 0;) {
			int32 depth = stream->extent_header.Depth();
			int32 lastIndex = stream->extent_header.NumEntries() - 1;
			TRACE("Enlarge() depth %d\n", stream->extent_header.Depth());
			TRACE("Enlarge() getting index %" B_PRId32 " at %" B_PRIu64 "\n",
				lastIndex, stream->extent_index[lastIndex].PhysicalBlock());
			path[++level] = stream->extent_index[lastIndex].PhysicalBlock();
			stream = (ext2_extent_stream *)cached.SetTo(path[level]);
			if (stream == NULL)
				return B_IO_ERROR;
			if (_CheckHeader(stream, true, depth - 1) != B_OK)
				return B_BAD_DATA;
		}

		// check if the new extent is adjacent
		if (stream->extent_header.NumEntries() > 0) {
			ext2_extent_entry &last = stream->extent_entries[
				stream->extent_header.NumEntries() - 1];
			TRACE("Enlarge() last %" B_PRIu64 " allocatedPos %" B_PRIu64 "\n",
				last.PhysicalBlock() + last.Length(), fAllocatedPos);
			if (last.PhysicalBlock() + last.Length() == fAllocatedPos
				&& last.LogicalBlock() + last.Length() == fNumBlocks
				&& !last.IsUnwritten()
				&& (last.Length() + allocated) <= EXT2_EXTENT_MAX_LENGTH) {
				if (stream != fStream) {
					stream = (ext2_extent_stream *)cached.SetToWritable(
						transaction, cached.BlockNumber());
					if (stream == NULL)
						return B_IO_ERROR;
				}
				stream->extent_entries[stream->extent_header.NumEntries() - 1]
					.SetLength(last.Length() + allocated);
				fInode->SetExtentChecksum(stream);
				fNumBlocks += allocated;
				allocated = 0;
				TRACE("Enlarge() entry extended\n");
				continue;
			}
		}

		if (stream->extent_header.NumEntries()
			>= stream->extent_header.MaxEntries()) {
			TRACE("Enlarge() adding leaf and indexes at depth %d level %"
				B_PRId32 "\n", stream->extent_header.Depth(), level);
			// try to add a leaf and indexes
			while (--level >= 0) {
				stream = (ext2_extent_stream *)cached.SetTo(path[level]);
				if (stream == NULL)
					return B_IO_ERROR;
				if (stream->extent_header.NumEntries()
					< stream->extent_header.MaxEntries()) {
					break;
				}
				TRACE("Enlarge() going up from level %" B_PRId32 "\n", level);
			}

			if (level < 0 && fStream->extent_header.NumEntries()
					>= fStream->extent_header.MaxEntries()) {
				TRACE("Enlarge() add a level, increment root depth\n");
				fsblock_t newBlock = fStream->extent_index[0].PhysicalBlock();
				uint32 _allocated;
				status_t status = fVolume->AllocateBlocks(transaction, 1, 1,
					blockGroup, newBlock, _allocated);
				if (status != B_OK) {
					ERROR("Enlarge() AllocateBlocks() failed()\n");
					return status;
				}
				ASSERT(_CheckBlock(fStream, newBlock) == B_OK);
				TRACE("Enlarge() move root to block %" B_PRIu64 "\n",
					newBlock);
				numBlocks++;
				stream = (ext2_extent_stream *)cached.SetToWritable(
					transaction, newBlock);
				if (stream == NULL)
					return B_IO_ERROR;
				ASSERT(fStream->extent_header.IsValid());
				memcpy(stream, fStream, sizeof(ext2_extent_stream));
				fStream->extent_header.SetDepth(stream->extent_header.Depth()
					+ 1);
				TRACE("Enlarge() new root depth %d\n",
					fStream->extent_header.Depth());
				fStream->extent_header.SetNumEntries(1);
				// (the logical block is the one of the first entry already)
				fStream->extent_index[0].SetPhysicalBlock(newBlock);
				stream->extent_header.SetMaxEntries((fVolume->BlockSize()
					- sizeof(ext2_extent_header)) / sizeof(ext2_extent_index));
				fInode->SetExtentChecksum(stream);
				ASSERT(stream->extent_header.IsValid());

				ASSERT(Check());
				continue;
			}

			if (level < 0)
				stream = fStream;
			else {
				stream = (ext2_extent_stream *)cached.SetToWritable(
					transaction, path[level]);
				if (stream == NULL)
					return B_IO_ERROR;
			}

			uint16 depth = stream->extent_header.Depth();
			while (depth > 1) {
				TRACE("Enlarge() adding an index block at depth %d\n", depth);
				fsblock_t newBlock = level >= 0
					? path[level] : fStream->extent_index[0].PhysicalBlock();
				uint32 _allocated;
				status_t status = fVolume->AllocateBlocks(transaction, 1, 1,
					blockGroup, newBlock, _allocated);
				if (status != B_OK) {
					ERROR("Enlarge(): AllocateBlocks() failed()\n");
					return status;
				}
				ASSERT(_CheckBlock(fStream, newBlock) == B_OK);
				numBlocks++;
				int32 index = stream->extent_header.NumEntries();
				stream->extent_index[index].SetLogicalBlock(fNumBlocks);
				stream->extent_index[index].SetPhysicalBlock(newBlock);
				stream->extent_header.SetNumEntries(index + 1);
				fInode->SetExtentChecksum(stream);
				path[++level] = newBlock;

				depth = stream->extent_header.Depth() - 1;
				TRACE("Enlarge() init index block %" B_PRIu64 " at depth %d\n",
					newBlock, depth);
				stream = (ext2_extent_stream *)cached.SetToWritable(
					transaction, newBlock);
				if (stream == NULL)
					return B_IO_ERROR;
				stream->extent_header.magic = EXT2_EXTENT_MAGIC;
				stream->extent_header.SetNumEntries(0);
				stream->extent_header.SetMaxEntries((fVolume->BlockSize()
					- sizeof(ext2_extent_header)) / sizeof(ext2_extent_index));
				stream->extent_header.SetDepth(depth);
				stream->extent_header.SetGeneration(0);
				fInode->SetExtentChecksum(stream);

				ASSERT(Check());
			}

			TRACE("Enlarge() depth %d level %" B_PRId32 "\n", 
				stream->extent_header.Depth(), level);

			if (stream->extent_header.Depth() == 1) {
				TRACE("Enlarge() adding an entry block at depth %d level %"
					B_PRId32 "\n", depth, level);
				fsblock_t newBlock;
				if (level >= 0)
					newBlock = path[level];
				else
					newBlock = fStream->extent_index[0].PhysicalBlock();
				uint32 _allocated;
				status_t status = fVolume->AllocateBlocks(transaction, 1, 1,
					blockGroup, newBlock, _allocated);
				if (status != B_OK) {
					ERROR("Enlarge(): AllocateBlocks() failed()\n");
					return status;
				}

				ASSERT(_CheckBlock(fStream, newBlock) == B_OK);
				numBlocks++;
				int32 index = stream->extent_header.NumEntries();
				stream->extent_index[index].SetLogicalBlock(fNumBlocks);
				stream->extent_index[index].SetPhysicalBlock(newBlock);
				stream->extent_header.SetNumEntries(index + 1);
				fInode->SetExtentChecksum(stream);

				TRACE("Enlarge() init entry block %" B_PRIu64
					" at depth %d\n", newBlock, depth);
				stream = (ext2_extent_stream *)cached.SetToWritable(
					transaction, newBlock);
				if (stream == NULL)
					return B_IO_ERROR;
				stream->extent_header.magic = EXT2_EXTENT_MAGIC;
				stream->extent_header.SetNumEntries(0);
				stream->extent_header.SetMaxEntries((fVolume->BlockSize()
					- sizeof(ext2_extent_header)) / sizeof(ext2_extent_entry));
				stream->extent_header.SetDepth(0);
				stream->extent_header.SetGeneration(0);
				fInode->SetExtentChecksum(stream);
				ASSERT(Check());
			}
		}
		
		// add a new entry
		TRACE("Enlarge() add entry %" B_PRIu64 "\n", fAllocatedPos);
		if (stream != fStream) {
			stream = (ext2_extent_stream *)cached.SetToWritable(
				transaction, cached.BlockNumber());
			if (stream == NULL)
				return B_IO_ERROR;
		}
		int32 index = stream->extent_header.NumEntries();
		stream->extent_entries[index].SetLogicalBlock(fNumBlocks);
		stream->extent_entries[index].SetLength(allocated);
		stream->extent_entries[index].SetPhysicalBlock(fAllocatedPos);
		stream->extent_header.SetNumEntries(index + 1);
		fInode->SetExtentChecksum(stream);
		TRACE("Enlarge() entry added at index %" B_PRId32 "\n", index);
		ASSERT(stream->extent_header.IsValid());

		fNumBlocks += allocated;
		allocated = 0;
	}
	
	return B_OK;
}


status_t
ExtentStream::Shrink(Transaction& transaction, off_t& numBlocks)
{
	TRACE("DataStream::Shrink(): current size: %" B_PRIdOFF ", target size: %"
		B_PRIdOFF "\n", fNumBlocks, numBlocks);

	const off_t targetBlocks = numBlocks;
	status_t status = _FreeBlocks(transaction, targetBlocks, numBlocks);
	if (status == B_OK)
		fNumBlocks = targetBlocks;

	return status;
}


/*!	Frees all blocks of the file from \a firstBlock on, wherever it ends, and what
	is not needed of the tree then. There can be holes anywhere.
	\param _freed Set to the number of blocks that were freed.
*/
status_t
ExtentStream::_FreeBlocks(Transaction& transaction, off_t firstBlock,
	off_t& _freed)
{
	_freed = 0;

	while (true) {
		ext2_extent_stream *stream = fStream;
		if (_CheckHeader(stream, false, -1) != B_OK)
			return B_BAD_DATA;
		fsblock_t path[EXT2_EXTENT_MAX_DEPTH];

		// search for the last leaf
		CachedBlock cached(fVolume);
		int32 level = -1;
		while (stream->extent_header.Depth() != 0) {
			int32 depth = stream->extent_header.Depth();
			int32 lastIndex = stream->extent_header.NumEntries() - 1;
			TRACE("_FreeBlocks() getting index %" B_PRId32 " at %" B_PRIu64
				"\n", lastIndex,
				stream->extent_index[lastIndex].PhysicalBlock());
			path[++level] = stream->extent_index[lastIndex].PhysicalBlock();
			stream = (ext2_extent_stream *)cached.SetTo(path[level]);
			if (stream == NULL)
				return B_IO_ERROR;
			if (_CheckHeader(stream, true, depth - 1) != B_OK)
				return B_BAD_DATA;
		}

		int32 index = stream->extent_header.NumEntries() - 1;
		if (index < 0 && stream == fStream)
			return B_OK;
		if (index >= 0) {
			const ext2_extent_entry& last = stream->extent_entries[index];
			if ((off_t)last.LogicalBlock() + last.Length() <= firstBlock)
				return B_OK;
		}

		if (stream != fStream) {
			stream = (ext2_extent_stream *)cached.SetToWritable(transaction,
				path[level]);
			if (stream == NULL)
				return B_IO_ERROR;
		}

		for (; index >= 0; index--) {
			ext2_extent_entry& last = stream->extent_entries[index];
			const off_t start = last.LogicalBlock();
			const uint32 oldLength = last.Length();
			if (start + oldLength <= firstBlock)
				break;

			const uint32 newLength = start < firstBlock ? firstBlock - start : 0;
			TRACE("_FreeBlocks() free block %" B_PRIu64 " length %" B_PRIu32
				"\n", last.PhysicalBlock() + newLength, oldLength - newLength);
			status_t status = fVolume->FreeBlocks(transaction,
				last.PhysicalBlock() + newLength, oldLength - newLength);
			if (status != B_OK)
				return status;

			_freed += oldLength - newLength;
			if (newLength != 0) {
				last.SetLength(newLength, last.IsUnwritten());
				break;
			}
		}
		TRACE("_FreeBlocks() new entry count: %" B_PRId32 "\n", index + 1);
		stream->extent_header.SetNumEntries(index + 1);
		fInode->SetExtentChecksum(stream);

		while (stream != fStream && stream->extent_header.NumEntries() == 0) {
			TRACE("_FreeBlocks() empty leaf at depth %d\n",
				stream->extent_header.Depth());
			level--;
			if (level >= 0) {
				stream = (ext2_extent_stream *)cached.SetToWritable(
					transaction, path[level]);
				if (stream == NULL)
					return B_IO_ERROR;
			} else
				stream = fStream;
			if (!stream->extent_header.IsValid()
				|| stream->extent_header.NumEntries() == 0) {
				return B_BAD_DATA;
			}
			uint16 index = stream->extent_header.NumEntries() - 1;
			ext2_extent_index &last = stream->extent_index[index];
			if (last.PhysicalBlock() != path[level + 1])
				return B_BAD_DATA;
			status_t status = fVolume->FreeBlocks(transaction,
				last.PhysicalBlock(), 1);
			if (status != B_OK)
				return status;
			_freed++;
			stream->extent_header.SetNumEntries(index);
			fInode->SetExtentChecksum(stream);
			TRACE("_FreeBlocks() new entry count: %d\n", index);
		}
		if (stream == fStream && stream->extent_header.NumEntries() == 0)
			stream->extent_header.SetDepth(0);

		ASSERT(Check());
	}
}


/*!	Checks an extent tree node that was read from disk. \a inBlock is false
	for the root node stored in the inode, true for nodes that fill their
	own block. \a depth is the depth the node must have, or -1 for the root.
*/
status_t
ExtentStream::_CheckHeader(const ext2_extent_stream* stream, bool inBlock,
	int32 depth) const
{
	const ext2_extent_header& header = stream->extent_header;
	if (!header.IsValid())
		return B_BAD_DATA;

	// the depth must decrease by one at each level
	if (header.Depth() > EXT2_EXTENT_MAX_DEPTH
		|| (depth >= 0 && header.Depth() != depth)) {
		return B_BAD_DATA;
	}

	// all entries must fit into the space available for them, which leaves
	// room for the checksum tail in a block
	size_t size = inBlock
		? fVolume->BlockSize() - sizeof(ext2_extent_tail)
		: sizeof(ext2_extent_stream);
	if (header.NumEntries() > header.MaxEntries()
		|| sizeof(ext2_extent_header)
			+ (size_t)header.MaxEntries() * sizeof(ext2_extent_entry) > size) {
		return B_BAD_DATA;
	}

	// an index node must point to at least one child
	if (header.Depth() != 0 && header.NumEntries() == 0)
		return B_BAD_DATA;

	return B_OK;
}


void
ExtentStream::Init()
{
	fStream->extent_header.magic = EXT2_EXTENT_MAGIC;
	fStream->extent_header.SetNumEntries(0);
	fStream->extent_header.SetMaxEntries(4);
	fStream->extent_header.SetDepth(0);
	fStream->extent_header.SetGeneration(0);
	fInode->SetExtentChecksum(fStream);
}


status_t
ExtentStream::_Check(ext2_extent_stream *stream, fileblock_t &block)
{
	if (!stream->extent_header.IsValid()) {
		panic("_Check() invalid header\n");
		return B_BAD_VALUE;
	}
	if (stream->extent_header.Depth() == 0) {
		for (int32 i = 0; i < stream->extent_header.NumEntries(); i++) {
			ext2_extent_entry &entry = stream->extent_entries[i];
			if (entry.LogicalBlock() < block) {
				panic("_Check() entry %" B_PRId32 " %" B_PRIu64 " %" B_PRIu32
					"\n", i, block, entry.LogicalBlock());
				return B_BAD_VALUE;
			}
			block = entry.LogicalBlock() + entry.Length();
		}
		return B_OK;
	} 

	CachedBlock cached(fVolume);
	for (int32 i = 0; i < stream->extent_header.NumEntries(); i++) {
		ext2_extent_index &index = stream->extent_index[i];
		if (index.LogicalBlock() < block) {
			panic("_Check() index %" B_PRId32 " %" B_PRIu64 " %" B_PRIu32
				"\n", i, block, index.LogicalBlock());
			return B_BAD_VALUE;
		}
		ext2_extent_stream *child = (ext2_extent_stream *)cached.SetTo(
			index.PhysicalBlock());
		if (child->extent_header.Depth() != (stream->extent_header.Depth() - 1) 
			|| _Check(child, block) != B_OK)
			return B_BAD_VALUE;
	}
	return B_OK;
}


bool
ExtentStream::Check()
{
	fileblock_t block = 0;
	return _Check(fStream, block) == B_OK;
}


status_t
ExtentStream::_CheckBlock(ext2_extent_stream *stream, fsblock_t block)
{
	if (stream->extent_header.Depth() == 0) {
		for (int32 i = 0; i < stream->extent_header.NumEntries(); i++) {
			ext2_extent_entry &entry = stream->extent_entries[i];
			if (entry.PhysicalBlock() <= block
				&& (entry.PhysicalBlock() + entry.Length()) > block) {
				panic("_CheckBlock() entry %" B_PRId32 " %" B_PRIu64 " %"
					B_PRIu64 " %d\n", i, block, entry.PhysicalBlock(),
					entry.Length());
				return B_BAD_VALUE;
			}
		}
		return B_OK;
	}

	CachedBlock cached(fVolume);
	for (int32 i = 0; i < stream->extent_header.NumEntries(); i++) {
		ext2_extent_index &index = stream->extent_index[i];
		if (index.PhysicalBlock() == block) {
			panic("_CheckBlock() index %" B_PRId32 " %" B_PRIu64 "\n", i, block);
			return B_BAD_VALUE;
		}
		ext2_extent_stream *child = (ext2_extent_stream *)cached.SetTo(
			index.PhysicalBlock());
		if (child->extent_header.Depth() != (stream->extent_header.Depth() - 1)
			|| _CheckBlock(child, block) != B_OK)
			return B_BAD_VALUE;
	}
	return B_OK;
}

