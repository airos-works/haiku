/*
 * Distributed under the terms of the MIT License.
 */
#ifndef FONT_METADATA_CACHE_H
#define FONT_METADATA_CACHE_H


#include "FontStyle.h"

#include <DataIO.h>


class BEntry;


// Lives for one directory scan. Keep looking up each real file in the usual
// order so that IDs, duplicate styles and node monitoring work as before.
class FontMetadataCache {
public:
	struct Key {
		char		path[B_FILE_NAME_LENGTH];
		char		package[B_FILE_NAME_LENGTH];
		ino_t		inode;
		off_t		size;
		timespec	modified;
		timespec	changed;
		off_t		fontSize;
		timespec	fontModified;
	};

							FontMetadataCache(FT_Library library,
								const BPath& cachePath);
							~FontMetadataCache();

			bool			GetKey(const BEntry& file, const char* path,
								const struct stat& font, Key& key) const;
			const FontStyleInfo* Find(const Key& key);
			void			Add(const Key& key, const FontStyleInfo& info);
			void			Save();

private:
	struct Entry {
		Key				key;
		FontStyleInfo	info;
	};

	struct Header {
		uint32		version;
		FT_Int		major;
		FT_Int		minor;
		FT_Int		patch;
		uint32		checksum;
	};

	static	int				_Compare(const void* a, const void* b);

			Header			fHeader;
			BPath			fPath;
			BPath			fFonts;
			BPath			fPackages;
			Entry*			fEntries;
			size_t			fCount;
			size_t			fHits;
			BMallocIO		fNext;
};


#endif	// FONT_METADATA_CACHE_H
