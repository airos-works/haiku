/*
 * Copyright 2008-2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */
#ifndef ENTRY_CACHE_H
#define ENTRY_CACHE_H


#include <stdlib.h>

#include <util/AutoLock.h>
#include <util/AtomicsHashTable.h>
#include <util/DoublyLinkedList.h>
#include <util/StringHash.h>


struct EntryCacheKey {
	EntryCacheKey(ino_t dirID, const char* name, const uint32* _hash = NULL)
		:
		dir_id(dirID),
		name(name)
	{
		if (_hash == NULL) {
			// We cache the hash value, so we compute it before holding any locks.
			hash = Hash(dirID, name);
		} else {
			hash = *_hash;
		}
	}

	static uint32 Hash(ino_t dirID, const char* name)
	{
		return (uint32)dirID ^ (uint32)(dirID >> 32) ^ hash_hash_string(name);
	}

	ino_t		dir_id;
	const char*	name;
	uint32		hash;
};


static const ino_t kMissingNode = -1;


struct EntryCacheEntry {
	EntryCacheEntry*	hash_link;
	ino_t				node_id;
		// kMissingNode, if there is no such entry. Changed and read with only
		// a read lock held: use atomics.
	ino_t				dir_id;
	uint32				hash;
	int32				generation;
	int32				index;
	char				name[1];
};


struct EntryCacheGeneration {
			int32				next_index;
			int32				entries_size;
			EntryCacheEntry**	entries;

								EntryCacheGeneration();
								~EntryCacheGeneration();

			void				SetEntries(EntryCacheEntry** newEntries,
									int32 newSize);
};


struct EntryCacheHashDefinition {
	typedef EntryCacheKey	KeyType;
	typedef EntryCacheEntry	ValueType;

	uint32 HashKey(const EntryCacheKey& key) const
	{
		return key.hash;
	}

	uint32 Hash(const EntryCacheEntry* value) const
	{
		return value->hash;
	}

	EntryCacheKey Key(const EntryCacheEntry* value) const
	{
		return EntryCacheKey(value->dir_id, value->name, &value->hash);
	}

	bool Compare(const EntryCacheKey& key, const EntryCacheEntry* value) const
	{
		if (key.hash != value->hash)
			return false;
		return value->dir_id == key.dir_id
			&& strcmp(value->name, key.name) == 0;
	}

	EntryCacheEntry*& GetLink(EntryCacheEntry* value) const
	{
		return value->hash_link;
	}
};


/*!	Caches the entries of a volume's directories.

	The entries are kept in generations: an entry that is used goes to the
	current one, and when that is full, the oldest one makes room. A generation
	gets its array only when its turn comes, and the first ones are small, so
	that a volume with a handful of entries needs a few KiB.
*/
class EntryCache : public DoublyLinkedListLinkImpl<EntryCache> {
public:
								EntryCache();
								~EntryCache();

			status_t			Init();

			status_t			Add(ino_t dirID, const char* name,
									ino_t nodeID, bool missing);

			status_t			Remove(ino_t dirID, const char* name);

			bool				Lookup(ino_t dirID, const char* name,
									ino_t& nodeID, bool& missing);

			const char*			DebugReverseLookup(ino_t nodeID, ino_t& _dirID);

private:
			typedef AtomicsHashTable<EntryCacheHashDefinition> EntryTable;
			typedef DoublyLinkedList<EntryCacheEntry> EntryList;

private:
			bool				_AddEntryToCurrentGeneration(
									EntryCacheEntry* entry, bool move);
			EntryCacheEntry*	_ClearGeneration(int32 generation,
									EntryCacheEntry* entriesToFree);
			void				_FreeEntries(EntryCacheEntry* entries);
			void				_ResizeTableIfNeeded();

			void				_FreeOldGenerations(int32 level);
	static	void				_LowResourceHandler(void* data,
									uint32 resources, int32 level);

private:
			rw_lock				fLock;
			EntryTable			fEntries;
			int32				fGenerationCount;
			EntryCacheGeneration* fGenerations;
			int32				fCurrentGeneration;
			bool				fInList;
};


#endif	// ENTRY_CACHE_H
