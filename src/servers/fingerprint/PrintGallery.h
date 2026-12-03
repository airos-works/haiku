/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef PRINT_GALLERY_H
#define PRINT_GALLERY_H


#include <vector>

#include <String.h>


struct Print {
	BString		id;
		// what the reader stores it under
	int32		finger;
	BString		name;
	int64		created;
	BString		reader;
		// the serial number of the reader that holds it
};


/*!	The prints enrolled here. The readers keep the prints themselves; this
	only says which of the IDs a reader may report are ours, and for which
	finger. Kept in ~/config/settings/system/fingerprint/prints.
*/
class PrintGallery {
public:
			status_t			Load();
			status_t			Save() const;

			int32				CountPrints(const char* reader) const;
			const Print*		Find(const char* reader, const char* id) const;
			const Print*		FindFinger(const char* reader,
									int32 finger) const;
			void				GetPrints(const char* reader,
									std::vector<Print>& prints) const;

			void				Add(const Print& print);
			bool				Remove(const char* reader, const char* id);
			bool				Rename(const char* reader, const char* id,
									const char* name);
			int32				RemoveAll(const char* reader);

private:
			std::vector<Print>	fPrints;
};


#endif	// PRINT_GALLERY_H
