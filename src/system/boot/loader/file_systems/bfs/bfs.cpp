/*
 * Copyright 2003-2013, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>

#include <boot/partitions.h>
#include <boot/platform.h>
#include <boot/vfs.h>

#include "Volume.h"
#include "Directory.h"
#include "Utility.h"


#define TRACE_BFS 0
#if TRACE_BFS
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif


using namespace BFS;
using std::nothrow;


Volume::Volume(boot::Partition *partition)
	:
	fRootNode(NULL),
	fBlocks()
{
	fDevice = open_node(partition, O_RDONLY);
	if (fDevice < B_OK) {
		dprintf("diag: bfs: open_node: %d\n", fDevice);
		return;
	}

	ssize_t bytesRead = read_pos(fDevice, 512, &fSuperBlock,
		sizeof(disk_super_block));
	if (bytesRead < B_OK) {
		dprintf("diag: bfs: reading the superblock: %#" B_PRIx32 "\n",
			(status_t)bytesRead);
		return;
	}

	if (!IsValidSuperBlock()) {
		dprintf("diag: bfs: no valid superblock (magic1 %#" B_PRIx32
			", block size %" B_PRIu32 ")\n", (uint32)fSuperBlock.magic1,
			(uint32)fSuperBlock.block_size);
#ifndef BFS_LITTLE_ENDIAN_ONLY
		// try block 0 again (can only happen on the big endian BFS)
		if (read_pos(fDevice, 0, &fSuperBlock, sizeof(disk_super_block)) < B_OK)
			return;

		if (!IsValidSuperBlock())
			return;
#else
		return;
#endif
	}
	dprintf("diag: bfs: superblock of \"%s\"\n", fSuperBlock.name);

	TRACE(("bfs: we do have a valid superblock (name = %s)!\n", fSuperBlock.name));

	fRootNode = new(nothrow) BFS::Directory(*this, Root());
	if (fRootNode == NULL)
		return;

	if (fRootNode->InitCheck() < B_OK) {
		dprintf("diag: bfs: init check for the root node failed: %#" B_PRIx32
			"\n", fRootNode->InitCheck());
		delete fRootNode;
		fRootNode = NULL;
		return;
	}
}


Volume::~Volume()
{
	for (size_t i = 0; i < B_COUNT_OF(fBlocks); i++)
		free(fBlocks[i].data);
	close(fDevice);
}


status_t
Volume::InitCheck()
{
	if (fDevice < B_OK)
		return B_ERROR;

	return fRootNode != NULL ? B_OK : B_ERROR;
}


// Directory lookups and partial file reads often revisit the same few blocks.
// The loader mounts BFS read-only. Keep a small cache local to this volume
// and leave bulk file reads going directly to the caller's buffer.
status_t
Volume::ReadBlock(off_t block, uint8* buffer)
{
	if (block < 0 || block >= NumBlocks())
		return B_BAD_VALUE;

	const size_t size = BlockSize();
	CachedBlock& entry = fBlocks[block % B_COUNT_OF(fBlocks)];
	if (entry.data != NULL && entry.number == block) {
		memcpy(buffer, entry.data, size);
		return B_OK;
	}

	if (read_pos(fDevice, ToOffset(block), buffer, size) != (ssize_t)size)
		return B_IO_ERROR;

	// The boot heap is limited. Cache only normal BFS block sizes and
	// allow reads to succeed even if there is no room for a copy.
	if (entry.data == NULL && size <= 8192)
		entry.data = (uint8*)malloc(size);
	if (entry.data != NULL) {
		memcpy(entry.data, buffer, size);
		entry.number = block;
	}
	return B_OK;
}


bool
Volume::IsValidSuperBlock()
{
	if (fSuperBlock.Magic1() != (int32)SUPER_BLOCK_MAGIC1
		|| fSuperBlock.Magic2() != (int32)SUPER_BLOCK_MAGIC2
		|| fSuperBlock.Magic3() != (int32)SUPER_BLOCK_MAGIC3
		|| (int32)fSuperBlock.block_size != fSuperBlock.inode_size
		|| fSuperBlock.ByteOrder() != SUPER_BLOCK_FS_LENDIAN
		|| (1UL << fSuperBlock.BlockShift()) != fSuperBlock.BlockSize()
		|| fSuperBlock.AllocationGroups() < 1
		|| fSuperBlock.AllocationGroupShift() < 1
		|| fSuperBlock.BlocksPerAllocationGroup() < 1
		|| fSuperBlock.NumBlocks() < 10
		|| fSuperBlock.AllocationGroups() != divide_roundup(fSuperBlock.NumBlocks(), 1L << fSuperBlock.AllocationGroupShift()))
		return false;

	return true;
}


status_t
Volume::ValidateBlockRun(block_run run)
{
	if (run.AllocationGroup() < 0 || run.AllocationGroup() > (int32)AllocationGroups()
		|| run.Start() > (1UL << AllocationGroupShift())
		|| run.length == 0
		|| uint32(run.Length() + run.Start()) > (1UL << AllocationGroupShift())) {
		dprintf("bfs: invalid run(%" B_PRId32 ",%d,%d)\n",
			run.AllocationGroup(), run.Start(), run.Length());
		return B_BAD_DATA;
	}
	return B_OK;
}


block_run
Volume::ToBlockRun(off_t block) const
{
	block_run run;
	run.allocation_group = HOST_ENDIAN_TO_BFS_INT32(block >> fSuperBlock.AllocationGroupShift());
	run.start = HOST_ENDIAN_TO_BFS_INT16(block & ~((1LL << fSuperBlock.AllocationGroupShift()) - 1));
	run.length = HOST_ENDIAN_TO_BFS_INT16(1);
	return run;
}


//	#pragma mark -


float
bfs_identify_file_system(boot::Partition *partition, off_t *_blockForChecksum)
{
	Volume volume(partition);

	if (volume.InitCheck() < B_OK)
		return 0;

	// Root inode has a unique be:volume_id attribute
	// within small_data plus some unique timestamps
	*_blockForChecksum = volume.BlockSize() * volume.ToBlock(volume.Root());
	return 0.8;
}


static status_t
bfs_get_file_system(boot::Partition *partition, ::Directory **_root)
{
	Volume *volume = new(nothrow) Volume(partition);
	if (volume == NULL)
		return B_NO_MEMORY;

	if (volume->InitCheck() < B_OK) {
		delete volume;
		return B_ERROR;
	}

	*_root = volume->RootNode();
	return B_OK;
}


file_system_module_info gBFSFileSystemModule = {
	"file_systems/bfs/v1",
	kPartitionTypeBFS,
	bfs_identify_file_system,
	bfs_get_file_system
};
