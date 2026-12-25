/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FLAT_CATALOG_H_
#define _FLAT_CATALOG_H_


#include <CatalogData.h>


class BFile;
class BMallocIO;


namespace BPrivate {


class HashMapCatalog;


/*
 * The flat catalog format: a table that is searched where it is, so that all
 * programs can share the pages of a catalog. linkcatkeys -m writes it, and the
 * catalogs of the system are made that way.
 *
 * All numbers are 32 bit wide and little endian. A string is given by its
 * offset in the strings, which start after the entries, reach to the end of the
 * file, and end with a null byte each. Equal strings may be stored once.
 *
 *	header		flat_catalog_header
 *	hashes		uint32[count]				ascending
 *	entries		flat_catalog_entry[count]	in the order of the hashes
 *	strings		char[]
 */
struct flat_catalog_header {
	char	magic[8];
	uint32	size;
		// of the whole file
	uint32	fingerprint;
		// the sum of the hashes
	uint32	count;
	uint32	signature;
	uint32	language;
	uint32	reserved;
};

struct flat_catalog_entry {
	uint32	string;
	uint32	context;
	uint32	comment;
	uint32	translation;
};


/*
 * Reads a flat catalog in memory. The memory stays the caller's, has to be
 * aligned to 4 bytes, and must not change or go away in the meantime.
 */
class FlatCatalogReader {
	public:
		FlatCatalogReader();

		static bool IsFlatCatalog(const void* data, size_t size);

		status_t SetTo(const void* data, size_t size);
			// checks everything the other methods rely on

		int32 CountItems() const { return fCount; }
		uint32 Fingerprint() const { return fFingerprint; }
		const char* Signature() const { return fSignature; }
		const char* Language() const { return fLanguage; }

		const char* Find(uint32 hash, const char* string,
			const char* context, const char* comment) const;
			// returns NULL if there is no such entry

		void GetItemAt(int32 index, uint32& _hash, const char*& _string,
			const char*& _context, const char*& _comment,
			const char*& _translation) const;

	private:
		const char* _StringAt(uint32 offset) const;

		const uint32* fHashes;
		const flat_catalog_entry* fEntries;
		const char* fStrings;
		uint32 fCount;
		uint32 fFingerprint;
		const char* fSignature;
		const char* fLanguage;
};


status_t flatten_catalog(HashMapCatalog& catalog, const char* signature,
	const char* language, uint32 fingerprint, BMallocIO& target);


/*
 * A catalog in the flat format. It can only be read; use DefaultCatalog, which
 * reads this format as well, to walk over a catalog or to change it.
 */
class FlatCatalog : public BCatalogData {
	public:
		virtual ~FlatCatalog();

		static status_t Load(BFile& file, size_t size, uint32 fingerprint,
			BCatalogData*& _catalog);
			// A file in a package is mapped, others are copied.
		static status_t Load(const void* data, size_t size,
			uint32 fingerprint, BCatalogData*& _catalog);
			// makes a copy

		virtual const char* GetString(const char* string,
			const char* context = NULL, const char* comment = NULL);
		virtual const char* GetString(uint32 id);
		virtual int32 CountItems() const;

	private:
		FlatCatalog();

		static status_t _Finish(FlatCatalog* catalog, status_t status,
			const void* data, size_t size, uint32 fingerprint,
			BCatalogData*& _catalog);

		FlatCatalogReader fReader;
		void* fCopy;
			// NULL, if the file is mapped
};


}	// namespace BPrivate


#endif	/* _FLAT_CATALOG_H_ */
