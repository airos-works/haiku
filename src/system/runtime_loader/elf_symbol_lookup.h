/*
 * Copyright 2009-2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */
#ifndef ELF_SYMBOL_LOOKUP_H
#define ELF_SYMBOL_LOOKUP_H


#include <stdlib.h>
#include <string.h>

#include <runtime_loader.h>


// values for SymbolLookupInfo::flags
#define LOOKUP_FLAG_DEFAULT_VERSION	0x01


uint32 elf_hash(const char* name);
uint32 elf_gnuhash(const char* name);


struct SymbolLookupInfo {
	const char*				name;
	int32					type;
	uint32					hash, gnuhash;
	uint32					flags;
	const elf_version_info*	version;
	elf_sym*				requestingSymbol;

	SymbolLookupInfo(const char* name, int32 type,
		const elf_version_info* version = NULL, uint32 flags = 0,
		elf_sym* requestingSymbol = NULL)
		:
		name(name),
		type(type),
		hash(0),
		gnuhash(0),
		flags(flags),
		version(version),
		requestingSymbol(requestingSymbol)
	{
	}
};


struct SymbolLookupCache {
	explicit SymbolLookupCache(image_t* image);
	~SymbolLookupCache();

	bool IsSymbolValueCached(size_t index) const
	{
		return index < fTableSize
			&& (fValuesResolved[index / 32] & (1 << (index % 32))) != 0;
	}

	addr_t SymbolValueAt(size_t index) const
	{
		return fValues[index];
	}

	addr_t SymbolValueAt(size_t index, image_t** image) const
	{
		if (image)
			*image = fDSOs[index];
		return fValues[index];
	}

	void SetSymbolValueAt(size_t index, addr_t value, image_t* image)
	{
		if (index < fTableSize) {
			fValues[index] = value;
			fDSOs[index] = image;
			fValuesResolved[index / 32] |= 1 << (index % 32);
		}
	}

private:
	area_id		fArea;
	size_t		fTableSize;
	addr_t*		fValues;
	image_t**	fDSOs;
	uint32*		fValuesResolved;
};


/*!	Says which of the loaded images may define a symbol, for the searches that
	go through all of them (find_undefined_symbol_global(), ..._add_on()).

	Such a search passes many images that don't have the symbol, and each one
	costs a look at its Bloom filter or, with only a SysV hash table, a walk
	through a chain with string comparisons. The table is indexed by the
	symbol name's GNU hash. An entry has one bit per image, so a single look
	leaves the few images that are worth searching.

	It is made when enough searches have failed to make up for the work, so not
	for a program with a few libraries. It exists only while images are being
	relocated, with the loader lock held: the list of images must not change
	in its lifetime.
*/
struct SymbolScopeTable {
	SymbolScopeTable();
	~SymbolScopeTable();

	static void NoteMiss()
	{
		if (sCurrent != NULL && ++sCurrent->fMisses == sCurrent->fNextCheck)
			sCurrent->_Check();
	}

private:
	friend struct SymbolScopeIterator;

	static const uint32 kMaxImages = 63;
		// with a bit of their own, all others share the last one
	static const uint64 kRemainingImages = (uint64)1 << kMaxImages;
	static const uint32 kMaxImageSymbols = 16 * 1024;
		// an image with more would fill the table, it is always searched
	static const uint32 kMaxEntries = 64 * 1024;

	void		_Check();
	void		_Create(uint32 symbolCount);

	static SymbolScopeTable* sCurrent;

	SymbolScopeTable*	fPrevious;
	uint32		fMisses;
	uint32		fNextCheck;
	area_id		fArea;
	uint64*		fEntries;
	uint32		fMask;
	uint32		fImageCount;
	uint64		fAlwaysSearched;
	image_t*	fImages[kMaxImages];
	image_t*	fRemaining;
		// the first image without a bit of its own
};


/*!	Returns the loaded images that may define a symbol, in load order. */
struct SymbolScopeIterator {
	explicit SymbolScopeIterator(const SymbolLookupInfo& lookupInfo);

	image_t* Next()
	{
		if (fCandidates != 0) {
#if __GNUC__ > 2
			uint32 index = __builtin_ctzll(fCandidates);
#else
			uint32 index = 0;
			while ((fCandidates & ((uint64)1 << index)) == 0)
				index++;
#endif
			fCandidates &= fCandidates - 1;
			return fTable->fImages[index];
		}

		image_t* image = fNext;
		if (image != NULL)
			fNext = image->next;
		return image;
	}

private:
	SymbolScopeTable*	fTable;
	uint64				fCandidates;
	image_t*			fNext;
};


void		patch_defined_symbol(image_t* image, const char* name,
				void** symbol, int32* type);
void		patch_undefined_symbol(image_t* rootImage, image_t* image,
				const char* name, image_t** foundInImage, void** symbol,
				int32* type);

elf_sym*	find_symbol(image_t* image, const SymbolLookupInfo& lookupInfo);
status_t	find_symbol(image_t* image, const SymbolLookupInfo& lookupInfo,
				void** _location);
status_t	find_symbol_breadth_first(image_t* image,
				const SymbolLookupInfo& lookupInfo, image_t** _foundInImage,
				void** _location);
elf_sym*	find_undefined_symbol_dependencies_only(image_t* rootImage, image_t* image,
				const SymbolLookupInfo& lookupInfo, image_t** foundInImage);
elf_sym*	find_undefined_symbol_global(image_t* rootImage, image_t* image,
				const SymbolLookupInfo& lookupInfo, image_t** foundInImage);
elf_sym*	find_undefined_symbol_add_on(image_t* rootImage, image_t* image,
				const SymbolLookupInfo& lookupInfo, image_t** foundInImage);


#endif	// ELF_SYMBOL_LOOKUP_H
