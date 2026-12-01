/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef FAT_VOLUME_H
#define FAT_VOLUME_H


#include <stdint.h>

#include <string>
#include <vector>

#include "ByteReader.h"


/*!	Reads files from a FAT12, FAT16 or FAT32 file system, with long names.
	It cannot write: the EFI system partition of a Mac holds its boot loader.
*/
class FatVolume {
public:
	struct Entry {
		std::string	name;
		bool		directory;
		uint32_t	cluster;
		uint32_t	size;
		uint16_t	time;
			// of the last change, as the directory has it
		uint16_t	date;
	};

public:
								FatVolume(ByteReader& partition);

			bool				Mount();
			int					Bits() const { return fBits; }
			uint32_t			BytesPerSector() const
									{ return fBytesPerSector; }

	/*!	The entry at \a path, components separated by '/'; names compare
		without regard to case, as on FAT.
	*/
			bool				Lookup(const char* path, Entry& entry);
			bool				ReadDirectory(const Entry* directory,
									std::vector<Entry>& entries);

	/*!	A reader for the file's contents, to be deleted by the caller; NULL
		if the file's chain of clusters is broken.
	*/
			ByteReader*			OpenFile(const Entry& entry);

private:
			class File;
			friend class File;

			bool				_NextCluster(uint32_t cluster,
									uint32_t& next);
			bool				_ClusterChain(uint32_t first,
									uint32_t maxClusters,
									std::vector<uint32_t>& chain);
			uint64_t			_ClusterOffset(uint32_t cluster) const;
			bool				_IsCluster(uint32_t cluster) const;

private:
			ByteReader&			fPartition;
			int					fBits;
			uint32_t			fBytesPerSector;
			uint32_t			fClusterSize;
			uint64_t			fFatOffset;
			uint64_t			fFatSize;
			uint64_t			fRootOffset;
				// FAT12 and FAT16: the root directory is outside the
				// clusters
			uint32_t			fRootEntries;
			uint32_t			fRootCluster;
			uint64_t			fDataOffset;
			uint32_t			fClusterCount;

			std::vector<uint8_t> fFatWindow;
			uint64_t			fFatWindowOffset;
};


#endif	// FAT_VOLUME_H
