/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Reading and writing the flat catalog format, for libbe and the build tools.
*/


#include <FlatCatalog.h>

#include <stdlib.h>
#include <string.h>

#include <new>

#include <ByteOrder.h>
#include <DataIO.h>

#include <AutoDeleter.h>
#include <HashMapCatalog.h>


namespace BPrivate {


static const char kMagic[8] = { 'F', 'l', 'a', 't', 'C', 'a', 't', '1' };
	// (the other format is a sequence of flattened messages, which start with
	// "1FMH")


// #pragma mark - FlatCatalogReader


FlatCatalogReader::FlatCatalogReader()
	:
	fHashes(NULL),
	fEntries(NULL),
	fStrings(NULL),
	fCount(0),
	fFingerprint(0),
	fSignature(""),
	fLanguage("")
{
}


/*static*/ bool
FlatCatalogReader::IsFlatCatalog(const void* data, size_t size)
{
	return size >= sizeof(kMagic) && memcmp(data, kMagic, sizeof(kMagic)) == 0;
}


/*!	Checks the catalog once, so that no lookup can leave it: every string
	starts within the strings, whose last byte is null, and the hashes are in
	order. Like the other format, this one doesn't notice a changed letter.
*/
status_t
FlatCatalogReader::SetTo(const void* data, size_t size)
{
	fCount = 0;

	const flat_catalog_header* header = (const flat_catalog_header*)data;
	if (!IsFlatCatalog(data, size) || size <= sizeof(*header)
		|| B_LENDIAN_TO_HOST_INT32(header->size) != size) {
		return B_BAD_DATA;
	}

	const size_t kEntrySize = sizeof(uint32) + sizeof(flat_catalog_entry);
	uint32 count = B_LENDIAN_TO_HOST_INT32(header->count);
	if (count > (size - sizeof(*header)) / kEntrySize || count > INT32_MAX)
		return B_BAD_DATA;

	size_t stringsSize = size - sizeof(*header) - count * kEntrySize;
	fHashes = (const uint32*)(header + 1);
	fEntries = (const flat_catalog_entry*)(fHashes + count);
	fStrings = (const char*)(fEntries + count);
	if (stringsSize == 0 || fStrings[stringsSize - 1] != '\0'
		|| B_LENDIAN_TO_HOST_INT32(header->signature) >= stringsSize
		|| B_LENDIAN_TO_HOST_INT32(header->language) >= stringsSize) {
		return B_BAD_DATA;
	}

	uint32 lastHash = 0;
	uint32 fingerprint = 0;
	for (uint32 i = 0; i < count; i++) {
		uint32 hash = B_LENDIAN_TO_HOST_INT32(fHashes[i]);
		const flat_catalog_entry& entry = fEntries[i];
		if (hash < lastHash
			|| B_LENDIAN_TO_HOST_INT32(entry.string) >= stringsSize
			|| B_LENDIAN_TO_HOST_INT32(entry.context) >= stringsSize
			|| B_LENDIAN_TO_HOST_INT32(entry.comment) >= stringsSize
			|| B_LENDIAN_TO_HOST_INT32(entry.translation) >= stringsSize) {
			return B_BAD_DATA;
		}
		lastHash = hash;
		fingerprint += hash;
	}
	fFingerprint = B_LENDIAN_TO_HOST_INT32(header->fingerprint);
	if (fingerprint != fFingerprint)
		return B_BAD_DATA;

	fSignature = _StringAt(header->signature);
	fLanguage = _StringAt(header->language);
	fCount = count;
	return B_OK;
}


const char*
FlatCatalogReader::Find(uint32 hash, const char* string, const char* context,
	const char* comment) const
{
	uint32 lower = 0;
	uint32 upper = fCount;
	while (lower < upper) {
		uint32 middle = lower + (upper - lower) / 2;
		if (B_LENDIAN_TO_HOST_INT32(fHashes[middle]) < hash)
			lower = middle + 1;
		else
			upper = middle;
	}

	for (; lower < fCount && B_LENDIAN_TO_HOST_INT32(fHashes[lower]) == hash;
			lower++) {
		const flat_catalog_entry& entry = fEntries[lower];
		if (strcmp(_StringAt(entry.string), string) == 0
			&& strcmp(_StringAt(entry.context), context) == 0
			&& strcmp(_StringAt(entry.comment), comment) == 0) {
			return _StringAt(entry.translation);
		}
	}
	return NULL;
}


void
FlatCatalogReader::GetItemAt(int32 index, uint32& _hash, const char*& _string,
	const char*& _context, const char*& _comment,
	const char*& _translation) const
{
	const flat_catalog_entry& entry = fEntries[index];
	_hash = B_LENDIAN_TO_HOST_INT32(fHashes[index]);
	_string = _StringAt(entry.string);
	_context = _StringAt(entry.context);
	_comment = _StringAt(entry.comment);
	_translation = _StringAt(entry.translation);
}


inline const char*
FlatCatalogReader::_StringAt(uint32 offset) const
{
	return fStrings + B_LENDIAN_TO_HOST_INT32(offset);
}


// #pragma mark - writing


namespace {


struct Item {
	CatKey	key;
	BString	translation;
};


struct StringKey {
	const char*	string;

	StringKey(const char* string = NULL)
		:
		string(string)
	{
	}

	uint32 GetHashCode() const
	{
		return CatKey::HashFun(string);
	}

	bool operator==(const StringKey& other) const
	{
		return strcmp(string, other.string) == 0;
	}
};


/*!	Collects the strings, each of them once. They have to stay where they are
	until the last one was added.
*/
class StringPool {
public:
	uint32 Add(const char* string)
	{
		if (fOffsets.ContainsKey(string))
			return B_HOST_TO_LENDIAN_INT32(fOffsets.Get(string));

		uint32 offset = fData.BufferLength();
		ssize_t length = strlen(string) + 1;
		if (fStatus == B_OK) {
			fStatus = fOffsets.Put(string, offset);
			if (fStatus == B_OK && fData.Write(string, length) != length)
				fStatus = B_NO_MEMORY;
		}
		return B_HOST_TO_LENDIAN_INT32(offset);
	}

	StringPool()
		:
		fStatus(B_OK)
	{
	}

	status_t Status() const	{ return fStatus; }
	BMallocIO& Data()		{ return fData; }

private:
	HashMap<StringKey, uint32>	fOffsets;
	BMallocIO					fData;
	status_t					fStatus;
};


/*!	By the hash first, as the format demands. The rest only makes sure that the
	same strings always give the same file.
*/
int
compare_items(const void* _a, const void* _b)
{
	const CatKey& a = (*(const Item* const*)_a)->key;
	const CatKey& b = (*(const Item* const*)_b)->key;
	if (a.fHashVal != b.fHashVal)
		return a.fHashVal < b.fHashVal ? -1 : 1;
	int result = strcmp(a.fString.String(), b.fString.String());
	if (result == 0)
		result = strcmp(a.fContext.String(), b.fContext.String());
	if (result == 0)
		result = strcmp(a.fComment.String(), b.fComment.String());
	return result;
}


}	// unnamed namespace


/*!	Appends the strings of \a catalog to \a target as a flat catalog. */
status_t
flatten_catalog(HashMapCatalog& catalog, const char* signature,
	const char* language, uint32 fingerprint, BMallocIO& target)
{
	const uint32 count = catalog.CountItems();
	ArrayDeleter<Item> items(new(std::nothrow) Item[count]);
	ArrayDeleter<Item*> order(new(std::nothrow) Item*[count]);
	ArrayDeleter<uint32> hashes(new(std::nothrow) uint32[count]);
	ArrayDeleter<flat_catalog_entry> entries(
		new(std::nothrow) flat_catalog_entry[count]);
	if (!items.IsSet() || !order.IsSet() || !hashes.IsSet()
		|| !entries.IsSet()) {
		return B_NO_MEMORY;
	}

	uint32 index = 0;
	HashMapCatalog::CatWalker walker(&catalog);
	for (; index < count && !walker.AtEnd(); index++) {
		items[index].key = walker.GetKey();
		items[index].translation = walker.GetValue();
		order[index] = &items[index];
		walker.Next();
	}
	if (index != count || !walker.AtEnd())
		return B_ERROR;
	qsort(order.Get(), count, sizeof(Item*), &compare_items);

	flat_catalog_header header;
	memset(&header, 0, sizeof(header));
	memcpy(header.magic, kMagic, sizeof(header.magic));

	// The strings of an entry are next to each other: they are used together.
	StringPool strings;
	header.signature = strings.Add(signature);
	header.language = strings.Add(language);
	for (index = 0; index < count; index++) {
		const Item& item = *order[index];
		flat_catalog_entry& entry = entries[index];
		hashes[index] = B_HOST_TO_LENDIAN_INT32(item.key.fHashVal);
		entry.context = strings.Add(item.key.fContext.String());
		entry.comment = strings.Add(item.key.fComment.String());
		entry.string = strings.Add(item.key.fString.String());
		entry.translation = strings.Add(item.translation.String());
	}
	if (strings.Status() != B_OK)
		return strings.Status();

	const size_t hashesSize = count * sizeof(uint32);
	const size_t entriesSize = count * sizeof(flat_catalog_entry);
	const size_t stringsSize = strings.Data().BufferLength();
	header.size = B_HOST_TO_LENDIAN_INT32(
		sizeof(header) + hashesSize + entriesSize + stringsSize);
	header.fingerprint = B_HOST_TO_LENDIAN_INT32(fingerprint);
	header.count = B_HOST_TO_LENDIAN_INT32(count);

	if (target.Write(&header, sizeof(header)) != (ssize_t)sizeof(header)
		|| target.Write(hashes.Get(), hashesSize) != (ssize_t)hashesSize
		|| target.Write(entries.Get(), entriesSize) != (ssize_t)entriesSize
		|| target.Write(strings.Data().Buffer(), stringsSize)
			!= (ssize_t)stringsSize) {
		return B_NO_MEMORY;
	}
	return B_OK;
}


}	// namespace BPrivate
