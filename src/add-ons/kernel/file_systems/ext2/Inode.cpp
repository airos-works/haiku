/*
 * Copyright 2011, Jérôme Duval, korli@users.berlios.de.
 * Copyright 2008-2014, Axel Dörfler, axeld@pinc-software.de.
 * This file may be used under the terms of the MIT License.
 */


#include "Inode.h"

#include <errno.h>
#include <string.h>
#include <AutoDeleter.h>
#include <util/AutoLock.h>
#include <NodeMonitor.h>

#include "CachedBlock.h"
#include "CRCTable.h"
#include "DataStream.h"
#include "DirectoryIterator.h"
#include "ExtentStream.h"
#include "HTree.h"
#include "Utility.h"


#undef ASSERT
//#define TRACE_EXT2
#ifdef TRACE_EXT2
#	define TRACE(x...) dprintf("\33[34mext2:\33[0m " x)
#	define ASSERT(x) { if (!(x)) kernel_debugger("ext2: assert failed: " #x "\n"); }
#else
#	define TRACE(x...) ;
#	define ASSERT(x) ;
#endif
#define ERROR(x...) dprintf("\33[34mext2:\33[0m " x)


#define EXT2_EA_CHECKSUM_SIZE (offsetof(ext2_inode, checksum_high) \
	+ sizeof(uint16) - EXT2_INODE_NORMAL_SIZE)


Inode::Inode(Volume* volume, ino_t id)
	:
	fFillStart(INT64_MAX),
	fVolume(volume),
	fID(id),
	fCache(NULL),
	fMap(NULL),
	fUnlinked(false),
	fHasExtraAttributes(false)
{
	rw_lock_init(&fLock, "ext2 inode");
	recursive_lock_init(&fSmallDataLock, "ext2 inode small data");
	memset(&fNode, 0, sizeof(fNode));

	TRACE("Inode::Inode(): ext2_inode: %lu, disk inode: %" B_PRIu32
		"\n", sizeof(ext2_inode), fVolume->InodeSize());
	fNodeSize = sizeof(ext2_inode) > fVolume->InodeSize()
		? fVolume->InodeSize() : sizeof(ext2_inode);

	fInitStatus = UpdateNodeFromDisk();
	if (fInitStatus == B_OK) {
		fHasExtraAttributes = (fNodeSize == sizeof(ext2_inode)
			&& fNode.ExtraInodeSize() + EXT2_INODE_NORMAL_SIZE
				== sizeof(ext2_inode));

		if (IsDirectory() || (IsSymLink() && Size() < 60)) {
			TRACE("Inode::Inode(): Not creating the file cache\n");
			fInitStatus = B_OK;
		} else
			fInitStatus = CreateFileCache();
	} else
		TRACE("Inode: Failed initialization\n");
}


Inode::Inode(Volume* volume)
	:
	fFillStart(INT64_MAX),
	fVolume(volume),
	fID(0),
	fCache(NULL),
	fMap(NULL),
	fUnlinked(false),
	fInitStatus(B_NO_INIT)
{
	rw_lock_init(&fLock, "ext2 inode");
	recursive_lock_init(&fSmallDataLock, "ext2 inode small data");
	memset(&fNode, 0, sizeof(fNode));

	TRACE("Inode::Inode(): ext2_inode: %lu, disk inode: %" B_PRIu32 "\n",
		sizeof(ext2_inode), fVolume->InodeSize());
	fNodeSize = sizeof(ext2_inode) > fVolume->InodeSize()
		? fVolume->InodeSize() : sizeof(ext2_inode);
}


Inode::~Inode()
{
	TRACE("Inode destructor\n");

	DeleteFileCache();

	TRACE("Inode destructor: Done\n");
}


status_t
Inode::InitCheck()
{
	return fInitStatus;
}


void
Inode::WriteLockInTransaction(Transaction& transaction)
{
	acquire_vnode(fVolume->FSVolume(), ID());

	TRACE("Inode::WriteLockInTransaction(): Locking\n");
	rw_lock_write_lock(&fLock);

	transaction.AddListener(this);
}


status_t
Inode::WriteBack(Transaction& transaction)
{
	off_t blockNum;

	status_t status = fVolume->GetInodeBlock(fID, blockNum);
	if (status != B_OK)
		return status;

 	if (Node().Size() > 0x7fffffffLL) {
		status = fVolume->ActivateLargeFiles(transaction);
		 if (status != B_OK)
			  return status;
	}

	CachedBlock cached(fVolume);
	uint8* inodeBlockData = cached.SetToWritable(transaction, blockNum);
	if (inodeBlockData == NULL)
		return B_IO_ERROR;

	TRACE("Inode::WriteBack(): Inode ID: %" B_PRIdINO ", inode block: %"
		B_PRIdOFF ", data: %p, index: %" B_PRIu32 ", inode size: %" B_PRIu32
		", node size: %" B_PRIu32 ", this: %p, node: %p\n",
		fID, blockNum, inodeBlockData, fVolume->InodeBlockIndex(fID),
		fVolume->InodeSize(), fNodeSize, this, &fNode);
	ext2_inode* inode = (ext2_inode*)(inodeBlockData +
			fVolume->InodeBlockIndex(fID) * fVolume->InodeSize());
	memcpy(inode, (uint8*)&fNode, fNodeSize);

	if (fVolume->HasMetaGroupChecksumFeature()) {
		uint32 checksum = _InodeChecksum(inode);
		inode->checksum = checksum & 0xffff;
		if (fNodeSize > EXT2_INODE_NORMAL_SIZE
			&& fNode.ExtraInodeSize() >= EXT2_EA_CHECKSUM_SIZE) {
			inode->checksum_high = checksum >> 16;
		}
	}
	TRACE("Inode::WriteBack() finished %" B_PRId32 "\n", Node().stream.direct[0]);

	return B_OK;
}


status_t
Inode::UpdateNodeFromDisk()
{
	off_t blockNum;

	status_t status = fVolume->GetInodeBlock(fID, blockNum);
	if (status != B_OK)
		return status;

	TRACE("inode %" B_PRIdINO " at block %" B_PRIdOFF "\n", fID, blockNum);

	CachedBlock cached(fVolume);
	const uint8* inodeBlock = cached.SetTo(blockNum);

	if (inodeBlock == NULL)
		return B_IO_ERROR;

	TRACE("Inode size: %" B_PRIu32 ", inode index: %" B_PRIu32 "\n",
		fVolume->InodeSize(), fVolume->InodeBlockIndex(fID));
	ext2_inode* inode = (ext2_inode*)(inodeBlock
		+ fVolume->InodeBlockIndex(fID) * fVolume->InodeSize());

	TRACE("Attempting to copy inode data from %p to %p, ext2_inode "
		"size: %" B_PRIu32 "\n", inode, &fNode, fNodeSize);

	memcpy(&fNode, inode, fNodeSize);

	if (fVolume->HasMetaGroupChecksumFeature()) {
		uint32 checksum = _InodeChecksum(inode);
		uint32 provided = fNode.checksum;
		if (fNodeSize > EXT2_INODE_NORMAL_SIZE
			&& fNode.ExtraInodeSize() >= EXT2_EA_CHECKSUM_SIZE) {
			provided |= ((uint32)fNode.checksum_high << 16);
		} else
			checksum &= 0xffff;
		if (provided != checksum) {
			ERROR("Inode::UpdateNodeFromDisk(%" B_PRIdOFF "): "
			"verification failed\n", blockNum);
			return B_BAD_DATA;
		}
	}

	fUnlinked = fNode.NumLinks() == 0;
		// (one link is a directory with too many others in it to be counted)

	return B_OK;
}


status_t
Inode::CheckPermissions(int accessMode) const
{
	// you never have write access to a read-only volume
	if ((accessMode & W_OK) != 0 && fVolume->IsReadOnly())
		return B_READ_ONLY_DEVICE;

	return check_access_permissions(accessMode, Mode(), (gid_t)fNode.GroupID(),
		(uid_t)fNode.UserID());
}


status_t
Inode::FindBlock(off_t offset, fsblock_t& block, uint32 *_count)
{
	if (Flags() & EXT2_INODE_EXTENTS) {
		ExtentStream stream(fVolume, this, &fNode.extent_stream, Size());
		return stream.FindBlock(offset, block, _count);
	}
	DataStream stream(fVolume, &fNode.stream, Size());
	return stream.FindBlock(offset, block, _count);
}


/*!	The size of the file for those who read it, or ask for its size. While a
	write or ftruncate() makes it longer, it keeps its old size, until everything
	it has got is there. Needs no lock.
*/
off_t
Inode::VisibleSize() const
{
	while (true) {
		const off_t size = Size();
		__atomic_thread_fence(__ATOMIC_ACQUIRE);
			// If this is the new size already, then either fFillStart is set, or
			// the file has been filled
		const off_t fillStart = atomic_get64(&fFillStart);
		__atomic_thread_fence(__ATOMIC_ACQUIRE);

		// A write that fails takes the size back: that could be over since we
		// looked at it. (This also reads both halves of the size again.)
		if (size == Size())
			return min_c(size, fillStart);
	}
}


/*!	To be called before the file gets longer than \a oldSize, with the journal and
	fLock locked. The new blocks still hold what was there before. Until
	StopFilling() is called the file has its old size for everybody else: see
	VisibleSize() for reading it and for its size, and file_cache_set_valid_end()
	for page faults and what is read in advance. The caller fills the new part
	from its beginning to its end meanwhile, and keeps the journal locked: every
	write does, so no other one can come in between.
*/
void
Inode::StartFilling(off_t oldSize)
{
	file_cache_set_valid_end(FileCache(), oldSize);
	atomic_set64(&fFillStart, oldSize);
	__atomic_thread_fence(__ATOMIC_RELEASE);
		// who sees the new size must see this
}


/*!	The new part of the file has its contents up to \a filledEnd. If the file is
	longer than that, because a write failed and the size could not be set back,
	the rest stays hidden. The next write that gets there has to fill it.
	The journal must still be locked.
*/
void
Inode::StopFilling(off_t filledEnd)
{
	if (Size() <= filledEnd) {
		file_cache_set_valid_end(FileCache(), INT64_MAX);
		atomic_set64(&fFillStart, INT64_MAX);
	} else
		atomic_set64(&fFillStart, filledEnd);
}


status_t
Inode::ReadAt(off_t pos, uint8* buffer, size_t* _length)
{
	// Don't return a part of what a write is just adding. (The file cache only
	// knows how far the write got.)
	const off_t size = VisibleSize();
	if (pos >= size) {
		*_length = 0;
		return B_OK;
	}
	if (pos >= 0 && (uint64)*_length > (uint64)(size - pos))
		*_length = size - pos;

	return file_cache_read(FileCache(), pos, buffer, _length);
}


/*!	With \a append, the data goes to the end of the file, whatever \a pos is. No
	other write can get in between then.
*/
status_t
Inode::WriteAt(Transaction& transaction, off_t pos, const uint8* buffer,
	size_t* _length, bool append)
{
	TRACE("Inode::WriteAt(%" B_PRIdOFF ", %p, *(%p) = %" B_PRIuSIZE ")\n", pos,
		buffer, _length, *_length);
	ReadLocker readLocker(fLock);

	if (!HasFileCache())
		return B_BAD_VALUE;

	if (pos < 0)
		return B_BAD_VALUE;

	readLocker.Unlock();

	TRACE("Inode::WriteAt(): Starting transaction\n");
	status_t status = transaction.Start(fVolume->GetJournal());
	if (status != B_OK) {
		*_length = 0;
		return status;
	}

	WriteLocker writeLocker(fLock);

	TRACE("Inode::WriteAt(): Updating modification time\n");
	struct timespec timespec;
	_BigtimeToTimespec(real_time_clock_usecs(), &timespec);
	SetModificationTime(&timespec);

	const size_t length = *_length;
	const off_t oldSize = VisibleSize();
	if (append) {
		// The journal is locked: this is where the file ends until we are done
		pos = oldSize;
	}
	const off_t end = pos + (off_t)length;
	const bool filling = end > oldSize;

	status = PrepareWrite(transaction, min_c(pos, oldSize), min_c(end, oldSize));
	if (status != B_OK) {
		*_length = 0;
		writeLocker.Unlock();
		WriteLockInTransaction(transaction);
			// reverts the modification time
		return status;
	}

	TRACE("Inode::WriteAt(): Old size: %" B_PRIdOFF ", new size: %" B_PRIdOFF
		"\n", oldSize, end);

	if (filling) {
		// The file keeps its old size for everybody else, until the data is
		// there. (It may already be long enough, if a write failed that could
		// not be undone.)
		StartFilling(oldSize);
		if (end > Size())
			status = Resize(transaction, end);
		if (status == B_OK)
			status = WriteBack(transaction);
	}

	writeLocker.Unlock();

	if (status == B_OK && oldSize < pos)
		status = FillGapWithZeros(oldSize, pos);

	// (if length is 0, just the file size has been changed with the pos
	// parameter)
	if (status == B_OK && length != 0) {
		TRACE("Inode::WriteAt(): Performing write: %p, %" B_PRIdOFF ", %p, %"
			B_PRIuSIZE "\n", FileCache(), pos, buffer, *_length);
		status = file_cache_write(FileCache(), pos, buffer, _length);
	}
	if (status != B_OK)
		*_length = 0;

	WriteLockInTransaction(transaction);

	if (filling) {
		const off_t filledEnd = status == B_OK
			? pos + (off_t)*_length : oldSize;
		if (filledEnd < end && filledEnd < Size()) {
			// Take back what holds no data. This also adjusts the file cache,
			// which aborting the transaction does not.
			status_t undoStatus = Resize(transaction, filledEnd);
			if (status == B_OK)
				status = undoStatus;
		}
		StopFilling(filledEnd);
	}

	TRACE("Inode::WriteAt(): Done\n");

	return status;
}


/*!	Prepare the part of a write within the old file. When growing a file,
	also cover its last partial block. Resize() handles all later blocks.
	The caller holds the inode write lock and the journal lock.
*/
status_t
Inode::PrepareWrite(Transaction& transaction, off_t start, off_t end)
{
	const off_t blockSize = fVolume->BlockSize();
	start -= start % blockSize;
	end = min_c(end, Size());

	off_t added = 0;
	bool changed = false;
	while (start < end) {
		fsblock_t block;
		uint32 count;
		status_t status = FindBlock(start, block, &count);
		if (status != B_OK)
			return status;
		if (count == 0)
			return B_BAD_DATA;
		if (block != 0) {
			start += count * blockSize;
			continue;
		}

		const off_t first = start / blockSize;
		count = min_c(count, (end - start - 1) / blockSize + 1);
		if (first + count > UINT32_MAX)
			return B_FILE_TOO_LARGE;

		off_t used;
		if ((Flags() & EXT2_INODE_EXTENTS) != 0) {
			ExtentStream stream(fVolume, this, &fNode.extent_stream, Size());
			status = stream.FillHole(transaction, first, count, used);
		} else {
			// The direct and indirect allocator starts at the supplied
			// size. Stop before the next existing block.
			DataStream stream(fVolume, &fNode.stream, start);
			used = first + count;
			status = stream.Enlarge(transaction, used);
		}
		if (status != B_OK)
			return status;
		if (count == 0)
			return B_BAD_DATA;
		added += used;

		// The first read into the file cache may cover more than the
		// write, even with no reader around. Initialize the blocks before
		// making the new mapping visible, including on a short write.
		status = _ZeroBlocks(start, count);
		if (status != B_OK)
			return status;
		if (!changed) {
			file_map_invalidate(Map(), start, Size() - start);
			changed = true;
		}
		start += count * blockSize;
	}

	if (!changed)
		return B_OK;
	status_t status = _SetNumBlocks(NumBlocks() + added * (blockSize / 512));
	if (status != B_OK)
		return status;
	return WriteBack(transaction);
}


status_t
Inode::_ZeroBlocks(off_t pos, uint32 count)
{
	const uint32 blockSize = fVolume->BlockSize();
	const uint32 batch = min_c(count, max_c(1, 65536 / blockSize));
	void* zeros = calloc(batch, blockSize);
	if (zeros == NULL)
		return B_NO_MEMORY;
	MemoryDeleter deleter(zeros);

	while (count > 0) {
		fsblock_t block;
		uint32 run;
		status_t status = FindBlock(pos, block, &run);
		if (status != B_OK)
			return status;
		run = min_c(run, min_c(batch, count));
		if (block == 0 || run == 0 || block >= fVolume->NumBlocks()
			|| run > fVolume->NumBlocks() - block) {
			return B_BAD_DATA;
		}
		ssize_t bytes = run * blockSize;
		ssize_t written = write_pos(fVolume->Device(), block * blockSize,
			zeros, bytes);
		if (written != bytes)
			return written < 0 ? written : B_IO_ERROR;
		pos += bytes;
		count -= run;
	}
	return B_OK;
}


status_t
Inode::FillGapWithZeros(off_t start, off_t end)
{
	TRACE("Inode::FileGapWithZeros(%" B_PRIdOFF " - %" B_PRIdOFF ")\n", start,
		end);

	while (start < end) {
		size_t size;

		if (end > start + 1024 * 1024 * 1024)
			size = 1024 * 1024 * 1024;
		else
			size = end - start;

		TRACE("Inode::FillGapWithZeros(): Calling file_cache_write(%p, NULL, "
			"%" B_PRIdOFF ", NULL, &(%" B_PRIuSIZE ") = %p)\n", fCache, start,
			size, &size);
		status_t status = file_cache_write(fCache, start, NULL, &size);
		if (status != B_OK)
			return status;
		if (size == 0)
			return B_IO_ERROR;

		start += size;
	}

	return B_OK;
}


status_t
Inode::Resize(Transaction& transaction, off_t size)
{
	TRACE("Inode::Resize() ID:%" B_PRIdINO " size: %" B_PRIdOFF "\n", ID(),
		size);
	if (size < 0)
		return B_BAD_VALUE;

	off_t oldSize = Size();

	// (a file that is removed can have blocks without having a size)
	if (size == oldSize && (!fUnlinked || size != 0 || NumBlocks() == 0
			|| (Flags() & EXT2_INODE_EXTENTS) == 0)) {
		return B_OK;
	}

	TRACE("Inode::Resize(): old size: %" B_PRIdOFF ", new size: %" B_PRIdOFF
		"\n", oldSize, size);

	status_t status;
	if (size > oldSize) {
		status = _EnlargeDataStream(transaction, size);
			// If this fails, the size is still the old one, and aborting the
			// transaction takes back the blocks that could be allocated
	} else
		status = _ShrinkDataStream(transaction, size);

	TRACE("Inode::Resize(): Updating file map and cache\n");

	if (status != B_OK)
		return status;

	file_cache_set_size(FileCache(), size);
	file_map_set_size(Map(), size);

	TRACE("Inode::Resize(): Writing back inode changes. Size: %" B_PRIdOFF
		"\n", Size());

	return WriteBack(transaction);
}


status_t
Inode::InitDirectory(Transaction& transaction, Inode* parent)
{
	TRACE("Inode::InitDirectory()\n");
	uint32 blockSize = fVolume->BlockSize();

	status_t status = Resize(transaction, blockSize);
	if (status != B_OK)
		return status;

	fsblock_t blockNum;
	if (Flags() & EXT2_INODE_EXTENTS) {
		ExtentStream stream(fVolume, this, &fNode.extent_stream, Size());
		status = stream.FindBlock(0, blockNum);
	} else {
		DataStream stream(fVolume, &fNode.stream, Size());
		status = stream.FindBlock(0, blockNum);
	}
	if (status != B_OK)
		return status;

	CachedBlock cached(fVolume);
	uint8* block = cached.SetToWritable(transaction, blockNum, true);

	HTreeRoot* root = (HTreeRoot*)block;
	root->dot.inode_id = fID;
	root->dot.entry_length = 12;
	root->dot.name_length = 1;
	root->dot.file_type = EXT2_TYPE_DIRECTORY;
	root->dot_entry_name[0] = '.';

	root->dotdot.inode_id = parent == NULL ? fID : parent->ID();
	uint32 dotdotlength = blockSize - 12;
	if (fVolume->HasMetaGroupChecksumFeature())
		dotdotlength -= sizeof(ext2_dir_entry_tail);
	root->dotdot.entry_length = dotdotlength;
	root->dotdot.name_length = 2;
	root->dotdot.file_type = EXT2_TYPE_DIRECTORY;
	root->dotdot_entry_name[0] = '.';
	root->dotdot_entry_name[1] = '.';

	parent->IncrementNumLinks(transaction);

	SetDirEntryChecksum((uint8*)root);

	return parent->WriteBack(transaction);
}


/*!	Sets the target of a new symbolic link. One that does not fit into the inode
	gets a block of its own, that must have zeros behind the target. Writing it
	through the file cache would leave there what the block had before.
	The caller creates the file cache afterwards, and writes back the inode.
*/
status_t
Inode::WriteSymLink(Transaction& transaction, const char* path)
{
	const size_t length = strlen(path);
	if (length < EXT2_SHORT_SYMLINK_LENGTH) {
		strcpy(fNode.symlink, path);
		fNode.SetSize(length);
		return B_OK;
	}

	const size_t blockSize = fVolume->BlockSize();
	if (length >= blockSize)
		return B_NAME_TOO_LONG;

	status_t status = Resize(transaction, length);
	if (status != B_OK)
		return status;

	fsblock_t blockNumber;
	status = FindBlock(0, blockNumber);
	if (status != B_OK)
		return status;
	if (blockNumber == 0)
		return B_BAD_DATA;

	char* block = (char*)calloc(1, blockSize);
	if (block == NULL)
		return B_NO_MEMORY;
	MemoryDeleter deleter(block);
	memcpy(block, path, length);

	// As with the data of files, this has to be on the disk before the inode is
	ssize_t written = write_pos(fVolume->Device(),
		(off_t)blockNumber << fVolume->BlockShift(), block, blockSize);
	if (written < 0)
		return errno;
	return written == (ssize_t)blockSize ? B_OK : B_IO_ERROR;
}


/*!	Returns B_DIRECTORY_NOT_EMPTY if there are any names but "." and ".." in the
	directory.
*/
status_t
Inode::CheckEmptyDirectory()
{
	DirectoryIterator iterator(this);
	status_t status = iterator.InitCheck();

	while (status == B_OK) {
		char name[EXT2_NAME_LENGTH + 1];
		size_t length = sizeof(name);
		ino_t id;
		status = iterator.GetNext(name, &length, &id);
		if (status == B_OK) {
			if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
				return B_DIRECTORY_NOT_EMPTY;

			status = iterator.Next();
		}
	}

	return status == B_ENTRY_NOT_FOUND ? B_OK : status;
}


/*!	Takes away one name of the inode; the only one of a directory. If there is no
	other, the inode will be removed.
*/
status_t
Inode::Unlink(Transaction& transaction)
{
	uint32 numLinks = fNode.NumLinks();
	TRACE("Inode::Unlink(): Current links: %" B_PRIu32 "\n", numLinks);

	if (numLinks == 0) {
		ERROR("Inode::Unlink(): no links\n");
		return B_BAD_VALUE;
	}

	if (IsDirectory() || numLinks == 1)  {
		fUnlinked = true;

		fNode.num_links = 0;

		status_t status = remove_vnode(fVolume->FSVolume(), fID);
		if (status != B_OK)
			return status;
	} else
		fNode.SetNumLinks(--numLinks);

	return WriteBack(transaction);
}


/*!	To be called when a directory in this one is gone. A directory with more of
	them than can be counted has one link, and keeps it.
*/
status_t
Inode::DecrementNumLinks(Transaction& transaction)
{
	if (fNode.NumLinks() > 2)
		fNode.SetNumLinks(fNode.NumLinks() - 1);

	return WriteBack(transaction);
}


/*!	To be called if anything fails after the vnode of a new inode was published:
	aborts the transaction, and lets the vnode go away without touching the
	disk, where the inode does not exist now. The caller still has to put it.
*/
void
Inode::CreationFailed(Transaction& transaction)
{
	transaction.Done(false);

	fUnlinked = false;
		// see ext2_remove_vnode()
	remove_vnode(fVolume->FSVolume(), fID);
}


/*static*/ status_t
Inode::Create(Transaction& transaction, Inode* parent, const char* name,
	int32 mode, int openMode, uint8 type, bool* _created, ino_t* _id,
	Inode** _inode, fs_vnode_ops* vnodeOps, uint32 publishFlags)
{
	TRACE("Inode::Create()\n");
	Volume* volume = transaction.GetVolume();

	DirectoryIterator* entries = NULL;
	ObjectDeleter<DirectoryIterator> entriesDeleter;

	if (parent != NULL) {
		parent->WriteLockInTransaction(transaction);

		// don't create anything in removed directories
		bool removed;
		if (get_vnode_removed(volume->FSVolume(), parent->ID(), &removed)
				== B_OK && removed) {
			return B_ENTRY_NOT_FOUND;
		}

		TRACE("Inode::Create(): Looking up entry destination\n");
		HTree htree(volume, parent);

		status_t status = htree.Lookup(name, &entries);
		if (status == B_ENTRY_NOT_FOUND) {
			panic("We need to add the first node.\n");
			return B_ERROR;
		}
		if (status != B_OK)
			return status;
		entriesDeleter.SetTo(entries);

		TRACE("Inode::Create(): Looking up to see if file already exists\n");
		ino_t entryID;

		status = entries->FindEntry(name, &entryID);
		if (status == B_OK) {
			// File already exists
			TRACE("Inode::Create(): File already exists\n");
			if (S_ISDIR(mode) || S_ISLNK(mode) || (openMode & O_EXCL) != 0)
				return B_FILE_EXISTS;

			Vnode vnode(volume, entryID);
			Inode* inode;

			status = vnode.Get(&inode);
			if (status != B_OK) {
				TRACE("Inode::Create() Failed to get the inode from the "
					"vnode\n");
				return B_ENTRY_NOT_FOUND;
			}

			if (inode->IsDirectory() && (openMode & O_RWMASK) != O_RDONLY)
				return B_IS_A_DIRECTORY;

			if (inode->CheckPermissions(open_mode_to_access(openMode)) != B_OK)
				return B_NOT_ALLOWED;

			if ((openMode & O_TRUNC) != 0) {
				// Truncate requested
				TRACE("Inode::Create(): Truncating file\n");
				inode->WriteLockInTransaction(transaction);

				status = inode->Resize(transaction, 0);
				if (status != B_OK)
					return status;
			}

			if (_created != NULL)
				*_created = false;
			if (_id != NULL)
				*_id = inode->ID();
			if (_inode != NULL)
				*_inode = inode;

			if (_id != NULL || _inode != NULL)
				vnode.Keep();

			TRACE("Inode::Create(): Done opening file\n");
			return B_OK;
		/*} else if ((mode & S_ATTR_DIR) == 0) {
			TRACE("Inode::Create(): (mode & S_ATTR_DIR) == 0\n");
			return B_BAD_VALUE;*/
		} else if ((openMode & O_DIRECTORY) != 0) {
			TRACE("Inode::Create(): (openMode & O_DIRECTORY) != 0\n");
			return B_ENTRY_NOT_FOUND;
		}

		// Return to initial position
		TRACE("Inode::Create(): Restarting iterator\n");
		entries->Restart();
	}

	status_t status;
	if (parent != NULL) {
		status = parent->CheckPermissions(W_OK);
		if (status != B_OK)
			return status;
	}

	TRACE("Inode::Create(): Allocating inode\n");
	ino_t id;
	status = volume->AllocateInode(transaction, parent, mode, id);
	if (status != B_OK) {
		ERROR("Inode::Create(): AllocateInode() failed\n");
		return status;
	}

	if (entries != NULL) {
		size_t nameLength = strlen(name);
		status = entries->AddEntry(transaction, name, nameLength, id, type);
		if (status != B_OK) {
			ERROR("Inode::Create(): AddEntry() failed\n");
			return status;
		}
	}

	TRACE("Inode::Create(): Creating inode\n");
	Inode* inode = new(std::nothrow) Inode(volume);
	if (inode == NULL)
		return B_NO_MEMORY;

	TRACE("Inode::Create(): Getting node structure\n");
	ext2_inode& node = inode->Node();
	TRACE("Inode::Create(): Initializing inode data\n");
	memset(&node, 0, sizeof(ext2_inode));
	node.SetMode(mode);
	node.SetUserID(geteuid());
	node.SetGroupID(parent != NULL ? parent->Node().GroupID() : getegid());
	node.SetNumLinks(inode->IsDirectory() ? 2 : 1);
	TRACE("Inode::Create(): Updating time\n");
	struct timespec timespec;
	_BigtimeToTimespec(real_time_clock_usecs(), &timespec);
	inode->SetAccessTime(&timespec);
	inode->SetCreationTime(&timespec);
	inode->SetModificationTime(&timespec);
	if (parent != NULL)
		node.SetFlags(parent->Flags() & EXT2_INODE_INHERITED);
	if (volume->HasExtentsFeature()
		&& (inode->IsDirectory() || inode->IsFile())) {
		node.SetFlag(EXT2_INODE_EXTENTS);
		ExtentStream stream(volume, inode, &node.extent_stream, 0);
		stream.Init();
		ASSERT(stream.Check());
	}

	if (sizeof(ext2_inode) < volume->InodeSize())
		node.SetExtraInodeSize(sizeof(ext2_inode) - EXT2_INODE_NORMAL_SIZE);

	TRACE("Inode::Create(): Updating ID\n");
	inode->fID = id;

	status = inode->_ClearOnDisk(transaction);
	if (status != B_OK) {
		delete inode;
		return status;
	}

	if (inode->IsDirectory()) {
		TRACE("Inode::Create(): Initializing directory\n");
		status = inode->InitDirectory(transaction, parent);
		if (status != B_OK) {
			ERROR("Inode::Create(): InitDirectory() failed\n");
			delete inode;
			return status;
		}
	}

	// TODO: Maybe it can be better
	/*if (volume->HasExtendedAttributes()) {
		TRACE("Inode::Create(): Initializing extended attributes\n");
		uint32 blockGroup = 0;
		uint32 pos = 0;
		uint32 allocated;

		status = volume->AllocateBlocks(transaction, 1, 1, blockGroup, pos,
			allocated);
		if (status != B_OK)
			return status;

		// Clear the new block
		uint32 blockNum = volume->FirstDataBlock() + pos +
			volume->BlocksPerGroup() * blockGroup;
		CachedBlock cached(volume);
		cached.SetToWritable(transaction, blockNum, true);

		node.SetExtendedAttributesBlock(blockNum);
	}*/

	TRACE("Inode::Create(): Saving inode\n");
	status = inode->WriteBack(transaction);
	if (status != B_OK) {
		delete inode;
		return status;
	}

	TRACE("Inode::Create(): Creating vnode\n");

	Vnode vnode;
	status = vnode.Publish(transaction, inode, vnodeOps, publishFlags);
	if (status != B_OK) {
		delete inode;
		return status;
	}

	if (!inode->IsSymLink()) {
		// Vnode::Publish doesn't publish symlinks
		if (!inode->IsDirectory()) {
			status = inode->CreateFileCache();
			if (status != B_OK) {
				inode->CreationFailed(transaction);
				return status;
			}
		}

		inode->WriteLockInTransaction(transaction);
	}

	if (_created)
		*_created = true;
	if (_id != NULL)
		*_id = id;
	if (_inode != NULL)
		*_inode = inode;

	if (_id != NULL || _inode != NULL)
		vnode.Keep();

	TRACE("Inode::Create(): Deleting entries iterator\n");
	DirectoryIterator* iterator = entriesDeleter.Detach();
	TRACE("Inode::Create(): Entries iterator: %p\n", entries);
	delete iterator;
	TRACE("Inode::Create(): Done\n");

	return B_OK;
}


status_t
Inode::CreateFileCache()
{
	TRACE("Inode::CreateFileCache()\n");

	if (fCache != NULL)
		return B_OK;

	TRACE("Inode::CreateFileCache(): Creating file cache: %" B_PRIu32 ", %"
		B_PRIdINO ", %" B_PRIdOFF "\n", fVolume->ID(), ID(), Size());

	fCache = file_cache_create(fVolume->ID(), ID(), Size());
	if (fCache == NULL) {
		ERROR("Inode::CreateFileCache(): Failed to create file cache\n");
		return B_ERROR;
	}

	fMap = file_map_create(fVolume->ID(), ID(), Size());
	if (fMap == NULL) {
		ERROR("Inode::CreateFileCache(): Failed to create file map\n");
		file_cache_delete(fCache);
		fCache = NULL;
		return B_ERROR;
	}

	TRACE("Inode::CreateFileCache(): Done\n");

	return B_OK;
}


void
Inode::DeleteFileCache()
{
	TRACE("Inode::DeleteFileCache()\n");

	if (fCache == NULL)
		return;

	file_cache_delete(fCache);
	file_map_delete(fMap);

	fCache = NULL;
	fMap = NULL;
}


status_t
Inode::EnableFileCache()
{
	if (fCache == NULL)
		return B_BAD_VALUE;

	file_cache_enable(fCache);
	return B_OK;
}


status_t
Inode::DisableFileCache()
{
	status_t error = file_cache_disable(fCache);
	if (error != B_OK)
		return error;

	return B_OK;
}


status_t
Inode::Sync()
{
	if (HasFileCache())
		return file_cache_sync(fCache);

	return B_OK;
}


void
Inode::TransactionDone(bool success)
{
	if (!success) {
		// The file cache may have looked up blocks since a hole was filled.
		file_map_invalidate(Map(), 0, Size());

		// Revert any changes to the inode
		if (UpdateNodeFromDisk() != B_OK) {
			// An inode that was just created may never have been used before,
			// and has no valid checksum then.
			ERROR("Failed to reload inode %" B_PRIdINO " from disk!\n", fID);
		}
	}
}


void
Inode::RemovedFromTransaction()
{
	TRACE("Inode::RemovedFromTransaction(): Unlocking\n");
	rw_lock_write_unlock(&fLock);

	put_vnode(fVolume->FSVolume(), ID());
}


status_t
Inode::_EnlargeDataStream(Transaction& transaction, off_t size)
{
	if (size < 0)
		return B_BAD_VALUE;

	TRACE("Inode::_EnlargeDataStream()\n");

	uint32 blockSize = fVolume->BlockSize();
	off_t oldSize = Size();
	off_t maxSize = oldSize;
	if (maxSize % blockSize != 0)
		maxSize += blockSize - maxSize % blockSize;

	if (size <= maxSize) {
		// No need to allocate more blocks
		TRACE("Inode::_EnlargeDataStream(): No need to allocate more blocks\n");
		TRACE("Inode::_EnlargeDataStream(): Setting size to %" B_PRIdOFF "\n",
			size);
		fNode.SetSize(size);
		return B_OK;
	}

	off_t end = size == 0 ? 0 : (size - 1) / fVolume->BlockSize() + 1;
	status_t status;
	if (Flags() & EXT2_INODE_EXTENTS) {
		ExtentStream stream(fVolume, this, &fNode.extent_stream, Size());
		status = stream.Enlarge(transaction, end);
		ASSERT(status != B_OK || stream.Check());
	} else {
		DataStream stream(fVolume, &fNode.stream, oldSize);
		status = stream.Enlarge(transaction, end);
	}
	if (status != B_OK)
		return status;

	TRACE("Inode::_EnlargeDataStream(): Setting size to %" B_PRIdOFF "\n",
		size);
	fNode.SetSize(size);
	TRACE("Inode::_EnlargeDataStream(): Allocated %" B_PRIdOFF " blocks\n",
		end);
	return _SetNumBlocks(NumBlocks() + end * (fVolume->BlockSize() / 512));
}


status_t
Inode::_ShrinkDataStream(Transaction& transaction, off_t size)
{
	TRACE("Inode::_ShrinkDataStream()\n");

	if (size < 0)
		return B_BAD_VALUE;

	uint32 blockSize = fVolume->BlockSize();
	off_t oldSize = Size();
	off_t lastByte = oldSize == 0 ? 0 : oldSize - 1;
	off_t minSize = (lastByte / blockSize + 1) * blockSize;
		// Minimum size that doesn't require freeing blocks

	if (size > minSize) {
		// No need to free more blocks
		TRACE("Inode::_ShrinkDataStream(): No need to free more blocks\n");
		TRACE("Inode::_ShrinkDataStream(): Setting size to %" B_PRIdOFF "\n",
			size);
		fNode.SetSize(size);
		return B_OK;
	}

	off_t end = size == 0 ? 0 : (size - 1) / fVolume->BlockSize() + 1;
	status_t status;
	if (Flags() & EXT2_INODE_EXTENTS) {
		ExtentStream stream(fVolume, this, &fNode.extent_stream, Size());
		status = stream.Shrink(transaction, end);
		ASSERT(status != B_OK || stream.Check());
	} else {
		DataStream stream(fVolume, &fNode.stream, oldSize);
		status = stream.Shrink(transaction, end);
	}
	if (status != B_OK)
		return status;

	fNode.SetSize(size);
	TRACE("Inode::_ShrinkDataStream(): Freed %" B_PRIdOFF " blocks\n", end);

	// ("end" is the number of blocks that were freed, including those that held
	// the block numbers. The count of an inode may be too low already.)
	const uint64 freed = end * (fVolume->BlockSize() / 512);
	const uint64 numBlocks = NumBlocks();
	return _SetNumBlocks(numBlocks > freed ? numBlocks - freed : 0);
}


uint64
Inode::NumBlocks()
{
	if (fVolume->HugeFiles()) {
		if (fNode.Flags() & EXT2_INODE_HUGE_FILE)
			return fNode.NumBlocks64() * (fVolume->BlockSize() / 512);
		else
			return fNode.NumBlocks64();
	} else
		return fNode.NumBlocks();
}


status_t
Inode::_SetNumBlocks(uint64 numBlocks)
{
	if (numBlocks <= 0xffffffff) {
		fNode.SetNumBlocks(numBlocks);
		fNode.ClearFlag(EXT2_INODE_HUGE_FILE);
		return B_OK;
	}
	if (!fVolume->HugeFiles())
		return E2BIG;

	if (numBlocks > 0xffffffffffffULL) {
		fNode.SetFlag(EXT2_INODE_HUGE_FILE);
		numBlocks /= (fVolume->BlockSize() / 512);
	} else
		fNode.ClearFlag(EXT2_INODE_HUGE_FILE);

	fNode.SetNumBlocks64(numBlocks);
	return B_OK;
}


/*!	Clears the whole inode on the disk, before it is written the first time. There
	may be the attributes of a file that was removed behind the part of it that we
	use, or anything, if the disk was in use before the volume was made.
*/
status_t
Inode::_ClearOnDisk(Transaction& transaction)
{
	off_t blockNum;
	status_t status = fVolume->GetInodeBlock(fID, blockNum);
	if (status != B_OK)
		return status;

	CachedBlock cached(fVolume);
	uint8* block = cached.SetToWritable(transaction, blockNum);
	if (block == NULL)
		return B_IO_ERROR;

	memset(block + fVolume->InodeBlockIndex(fID) * fVolume->InodeSize(), 0,
		fVolume->InodeSize());
	return B_OK;
}


void
Inode::IncrementNumLinks(Transaction& transaction)
{
	fNode.SetNumLinks(fNode.NumLinks() + 1);
	if (IsIndexed() && (fNode.NumLinks() >= EXT2_INODE_MAX_LINKS
		|| fNode.NumLinks() == 2)) {
		fNode.SetNumLinks(1);
		fVolume->ActivateDirNLink(transaction);
	}
}


uint32
Inode::_InodeChecksum(ext2_inode* inode)
{
	size_t offset = offsetof(ext2_inode, checksum);
	uint32 number = fID;
	uint32 checksum = calculate_crc32c(fVolume->ChecksumSeed(),
		(uint8*)&number, sizeof(number));
	uint32 gen = fNode.generation;
	checksum = calculate_crc32c(checksum, (uint8*)&gen, sizeof(gen));
	checksum = calculate_crc32c(checksum, (uint8*)inode, offset);
	uint16 dummy = 0;
	checksum = calculate_crc32c(checksum, (uint8*)&dummy, sizeof(dummy));
	offset += sizeof(dummy);
	checksum = calculate_crc32c(checksum, (uint8*)inode + offset,
		EXT2_INODE_NORMAL_SIZE - offset);
	if (fNodeSize > EXT2_INODE_NORMAL_SIZE) {
		offset = offsetof(ext2_inode, checksum_high);
		checksum = calculate_crc32c(checksum, (uint8*)inode
			+ EXT2_INODE_NORMAL_SIZE, offset - EXT2_INODE_NORMAL_SIZE);
		if (fNode.ExtraInodeSize() >= EXT2_EA_CHECKSUM_SIZE) {
			checksum = calculate_crc32c(checksum, (uint8*)&dummy,
				sizeof(dummy));
			offset += sizeof(dummy);
		}
		checksum = calculate_crc32c(checksum, (uint8*)inode + offset,
			fVolume->InodeSize() - offset);
	}
	return checksum;
}


ext2_dir_entry_tail*
Inode::_DirEntryTail(uint8* block) const
{
	return (ext2_dir_entry_tail*)(block + fVolume->BlockSize()
		- sizeof(ext2_dir_entry_tail));
}


uint32
Inode::_DirEntryChecksum(uint8* block, uint32 id, uint32 gen) const
{
	uint32 number = id;
	uint32 checksum = calculate_crc32c(fVolume->ChecksumSeed(),
		(uint8*)&number, sizeof(number));
	checksum = calculate_crc32c(checksum, (uint8*)&gen, sizeof(gen));
	checksum = calculate_crc32c(checksum, block,
		fVolume->BlockSize() - sizeof(ext2_dir_entry_tail));
	return checksum;
}


void
Inode::SetDirEntryChecksum(uint8* block, uint32 id, uint32 gen)
{
	if (fVolume->HasMetaGroupChecksumFeature()) {
		ext2_dir_entry_tail* tail = _DirEntryTail(block);
		tail->zero1 = 0;
		tail->twelve = 12;
		tail->zero2 = 0;
		tail->hexade = 0xde;
		tail->checksum = _DirEntryChecksum(block, id, gen);
	}
}


void
Inode::SetDirEntryChecksum(uint8* block)
{
	SetDirEntryChecksum(block, fID, fNode.generation);
}


uint32
Inode::_ExtentLength(ext2_extent_stream* stream) const
{
	return sizeof(struct ext2_extent_header)
		+ stream->extent_header.MaxEntries()
			* sizeof(struct ext2_extent_entry);
}


uint32
Inode::_ExtentChecksum(ext2_extent_stream* stream) const
{
	uint32 number = fID;
	uint32 checksum = calculate_crc32c(fVolume->ChecksumSeed(),
		(uint8*)&number, sizeof(number));
	checksum = calculate_crc32c(checksum, (uint8*)&fNode.generation,
		sizeof(fNode.generation));
	checksum = calculate_crc32c(checksum, (uint8*)stream,
		_ExtentLength(stream));
	return checksum;
}


void
Inode::SetExtentChecksum(ext2_extent_stream* stream)
{
	if (stream == &fNode.extent_stream) {
		// The root is part of the inode, and covered by its checksum. Behind it
		// is no space for one of its own, but the generation of the inode.
		return;
	}

	if (fVolume->HasMetaGroupChecksumFeature()) {
		uint32 checksum = _ExtentChecksum(stream);
		struct ext2_extent_tail *tail = (struct ext2_extent_tail *)
			((uint8*)stream + _ExtentLength(stream));
		tail->checksum = checksum;
	}
}


bool
Inode::VerifyExtentChecksum(ext2_extent_stream* stream)
{
	if (fVolume->HasMetaGroupChecksumFeature()) {
		// MaxEntries() comes from the disk: the checksummed entries and the
		// tail must stay within the block
		if (_ExtentLength(stream) + sizeof(struct ext2_extent_tail)
				> fVolume->BlockSize()) {
			return false;
		}
		uint32 checksum = _ExtentChecksum(stream);
		struct ext2_extent_tail *tail = (struct ext2_extent_tail *)
			((uint8*)stream + _ExtentLength(stream));
		return tail->checksum == checksum;
	}
	return true;
}

