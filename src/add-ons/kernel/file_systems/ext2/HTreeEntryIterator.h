/*
 * Copyright 2010, Haiku Inc. All rights reserved.
 * This file may be used under the terms of the MIT License.
 *
 * Authors:
 *		Janito V. Ferreira Filho
 */
#ifndef HTREE_ENTRY_ITERATOR_H
#define HTREE_ENTRY_ITERATOR_H


#include <AutoDeleter.h>

#include "DirectoryIterator.h"


class Volume;


class HTreeEntryIterator {
public:
								HTreeEntryIterator(off_t offset,
									Inode* directory);
								~HTreeEntryIterator();

			status_t			Init();
			
			status_t			Lookup(uint32 hash, int indirections,
									DirectoryIterator**	iterator,
									bool& detachRoot);

			status_t			GetNext(uint32& offset);
			void				Restart();

			bool				IsFull() const;
			status_t			Split(Transaction& transaction,
									uint32 logicalBlock);
			status_t			InsertEntry(Transaction& transaction,
									uint32 hash, uint32 block,
									bool hasCollision);
private:
								HTreeEntryIterator(fsblock_t block,
									uint32 blockSize, Inode* directory,
									HTreeEntryIterator* parent);

			ext2_htree_tail*	_HTreeEntryTail(uint8* block) const;
			uint32				_Checksum(uint8* block) const;
			void				_SetHTreeEntryChecksum(uint8* block);

private:
			Inode*				fDirectory;
			Volume*				fVolume;
			status_t			fInitStatus;

			uint32				fHash;
				// the one that was looked up
			uint16				fLimit, fCount;
			uint16				fFirstEntry;
			uint16				fCurrentEntry;

			uint32				fBlockSize;
			fsblock_t			fBlockNum;

			uint16				fStartEntry;
			fsblock_t			fStartBlockNum;
				// where Lookup() found the hash

			HTreeEntryIterator*	fParent;
			HTreeEntryIterator*	fChild;
};

#endif	// HTREE_ENTRY_ITERATOR_H
