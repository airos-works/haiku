/*
 * Copyright 2008-2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */


#include "EntryCache.h"

#include <algorithm>
#include <new>

#include <low_resource_manager.h>
#include <slab/Slab.h>
#include <AutoDeleter.h>
#include <util/AutoLock.h>
#include <vm/vm.h>
#include <vm/vm_page.h>


static const int32 kEntryNotInArray = -1;
static const int32 kEntryRemoved = -2;

static const int32 kMinGenerationSize = 256;
static const int32 kMaxGenerationSize = 8192;
	// All entries of a generation are removed at once, with the cache locked:
	// more room comes from more generations instead of larger ones.
static const int32 kMinGenerationCount = 8;
static const int32 kMaxGenerationCount = 64;
static const uint64 kMemoryPerEntry = 16 * 1024;
	// one entry for that much RAM: with its name and its place in the tables
	// it takes about 100 bytes, so a full cache is well below 1 % of the RAM

// All caches, for the low resource handler. There is one for all of them, that
// is never removed: unregister_low_resource_handler() does not wait for a
// handler that is running, which may still use what is about to be deleted.
static mutex sCachesLock = MUTEX_INITIALIZER("entry caches");
static DoublyLinkedList<EntryCache> sCaches;
static bool sHandlerRegistered = false;


// #pragma mark - EntryCacheGeneration


EntryCacheGeneration::EntryCacheGeneration()
	:
	next_index(0),
	entries_size(0),
	entries(NULL)
{
}


EntryCacheGeneration::~EntryCacheGeneration()
{
	delete[] entries;
}


/*!	Replaces the array. The generation must be empty. */
void
EntryCacheGeneration::SetEntries(EntryCacheEntry** newEntries, int32 newSize)
{
	delete[] entries;
	entries = newEntries;
	entries_size = newSize;
}


static EntryCacheEntry**
allocate_generation_entries(int32 size)
{
	EntryCacheEntry** entries = new(std::nothrow) EntryCacheEntry*[size];
	if (entries != NULL)
		memset(entries, 0, sizeof(EntryCacheEntry*) * size);
	return entries;
}


// #pragma mark - EntryCache


EntryCache::EntryCache()
	:
	fGenerationCount(0),
	fGenerations(NULL),
	fCurrentGeneration(0),
	fInList(false)
{
	rw_lock_init(&fLock, "entry cache");

	new(&fEntries) EntryTable;
}


EntryCache::~EntryCache()
{
	if (fInList) {
		MutexLocker listLocker(sCachesLock);
		sCaches.Remove(this);
	}

	_FreeEntries(fEntries.Clear(true));
	delete[] fGenerations;

	rw_lock_destroy(&fLock);
}


status_t
EntryCache::Init()
{
	WriteLocker locker(fLock);
	ASSERT(fGenerationCount == 0);

	status_t error = fEntries.Init(kMinGenerationSize);
		// (it grows only when the generation is full)
	if (error != B_OK)
		return error;

	// As many entries as go with the RAM of the machine
	const uint64 maxEntries
		= (uint64)vm_page_num_pages() * B_PAGE_SIZE / kMemoryPerEntry;
	const int32 generationCount = (int32)std::max((uint64)kMinGenerationCount,
		std::min((uint64)kMaxGenerationCount,
			maxEntries / kMaxGenerationSize));

	fGenerations = new(std::nothrow) EntryCacheGeneration[generationCount];
	if (fGenerations == NULL)
		return B_NO_MEMORY;

	EntryCacheEntry** entries
		= allocate_generation_entries(kMinGenerationSize);
	if (entries == NULL)
		return B_NO_MEMORY;
	fGenerations[0].SetEntries(entries, kMinGenerationSize);

	fGenerationCount = generationCount;
	locker.Unlock();

	MutexLocker listLocker(sCachesLock);
	sCaches.Add(this);
	fInList = true;
	if (!sHandlerRegistered) {
		// (it does work without)
		sHandlerRegistered = register_low_resource_handler(
			&_LowResourceHandler, NULL,
			B_KERNEL_RESOURCE_PAGES | B_KERNEL_RESOURCE_MEMORY, 0) == B_OK;
	}

	return B_OK;
}


status_t
EntryCache::Add(ino_t dirID, const char* name, ino_t nodeID, bool missing)
{
	EntryCacheKey key(dirID, name);
	if (missing)
		nodeID = kMissingNode;

	const size_t nameLen = strlen(name);
	EntryCacheEntry* entry = (EntryCacheEntry*)malloc(sizeof(EntryCacheEntry) + nameLen);

	if (entry == NULL)
		return B_NO_MEMORY;

	entry->node_id = nodeID;
	entry->dir_id = dirID;
	entry->hash = key.hash;
	entry->index = kEntryNotInArray;
	entry->generation = -1;
	memcpy(entry->name, name, nameLen + 1);

	ReadLocker readLocker(fLock);

	if (fGenerationCount == 0) {
		free(entry);
		return B_NO_MEMORY;
	}

	EntryCacheEntry* existingEntry = fEntries.InsertAtomic(entry);
	if (existingEntry != NULL) {
		free(entry);
		entry = existingEntry;

		// Others may be looking at it: whether there is a file, and which one,
		// must change in one step.
		atomic_set64(&entry->node_id, nodeID);
	}

	readLocker.Detach();
	_AddEntryToCurrentGeneration(entry, entry == existingEntry);
	return B_OK;
}


status_t
EntryCache::Remove(ino_t dirID, const char* name)
{
	EntryCacheKey key(dirID, name);

	WriteLocker writeLocker(fLock);

	EntryCacheEntry* entry = fEntries.Lookup(key);
	if (entry == NULL)
		return B_ENTRY_NOT_FOUND;

	fEntries.RemoveUnchecked(entry);
		// (the table shrinks when a generation is cleared)

	if (entry->index >= 0) {
		// remove the entry from its generation and delete it
		fGenerations[entry->generation].entries[entry->index] = NULL;
		writeLocker.Unlock();
		free(entry);
	} else {
		// We can't free it, since another thread is waiting to try to move it
		// to another generation. We mark it removed and the other thread will
		// take care of deleting it.
		entry->index = kEntryRemoved;
	}

	return B_OK;
}


bool
EntryCache::Lookup(ino_t dirID, const char* name, ino_t& _nodeID,
	bool& _missing)
{
	EntryCacheKey key(dirID, name);

	ReadLocker readLocker(fLock);

	EntryCacheEntry* entry = fEntries.Lookup(key);
	if (entry == NULL)
		return false;

	_nodeID = atomic_get64(&entry->node_id);
	_missing = _nodeID == kMissingNode;

	readLocker.Detach();
	return _AddEntryToCurrentGeneration(entry, true);
}


const char*
EntryCache::DebugReverseLookup(ino_t nodeID, ino_t& _dirID)
{
	for (EntryTable::Iterator it = fEntries.GetIterator();
			EntryCacheEntry* entry = it.Next();) {
		if (nodeID == entry->node_id && strcmp(entry->name, ".") != 0
				&& strcmp(entry->name, "..") != 0) {
			_dirID = entry->dir_id;
			return entry->name;
		}
	}

	return NULL;
}


bool
EntryCache::_AddEntryToCurrentGeneration(EntryCacheEntry* entry, bool move)
{
	ReadLocker readLocker(fLock, true);

	if (move) {
		const int32 oldGeneration = atomic_get_and_set(&entry->generation,
			fCurrentGeneration);
		if (oldGeneration == fCurrentGeneration || oldGeneration == -1 || entry->index < 0) {
			// The entry is already in the current generation, hasn't yet been added
			// to any generation, or is being moved by another thread.
			return true;
		}

		// remove from old generation array
		fGenerations[oldGeneration].entries[entry->index] = NULL;
		entry->index = kEntryNotInArray;
	} else {
		// set the generation (no need for atomics)
		entry->generation = fCurrentGeneration;
	}

	// add to the current generation
	int32 index = atomic_add(&fGenerations[fCurrentGeneration].next_index, 1);
	if (index < fGenerations[fCurrentGeneration].entries_size) {
		fGenerations[fCurrentGeneration].entries[index] = entry;
		entry->index = index;
		return true;
	}

	// The current generation is full, so the oldest one needs to be cleared
	// in order to make room. The write lock is needed for that.
	const int32 fullGeneration = fCurrentGeneration;
	const int32 fullSize = fGenerations[fullGeneration].entries_size;
	const int32 oldSize = fGenerations[(fullGeneration + 1) % fGenerationCount]
		.entries_size;
	readLocker.Unlock();

	// It may not have its array yet, or a small one from when there were few
	// entries. (Not allocated with the lock held: everybody waits for that.)
	int32 newSize = std::min(fullSize * 2, kMaxGenerationSize);
	EntryCacheEntry** newEntries = NULL;
	if (oldSize < newSize)
		newEntries = allocate_generation_entries(newSize);
	ArrayDeleter<EntryCacheEntry*> newEntriesDeleter(newEntries);

	WriteLocker writeLocker(fLock);

	// Resize the table if needed, no matter what. (This is the only place where
	// it can grow.)
	_ResizeTableIfNeeded();

	if (entry->index == kEntryRemoved) {
		// The entry was removed while we were waiting. Nothing else has a
		// reference to it at this point besides us, so we free it.
		writeLocker.Unlock();
		free(entry);
		return false;
	}

	index = fGenerations[fCurrentGeneration].next_index++;
	if (index < fGenerations[fCurrentGeneration].entries_size) {
		// the current generation has already been changed
		fGenerations[fCurrentGeneration].entries[index] = entry;
		entry->generation = fCurrentGeneration;
		entry->index = index;
		return true;
	}

	// We have to clear the oldest generation.
	int32 newGeneration = (fCurrentGeneration + 1) % fGenerationCount;
	EntryCacheEntry* entriesToFree = _ClearGeneration(newGeneration, NULL);
	if (newEntries != NULL
		&& fGenerations[newGeneration].entries_size < newSize) {
		EntryCacheEntry** oldEntries = fGenerations[newGeneration].entries;
		fGenerations[newGeneration].entries = NULL;
		fGenerations[newGeneration].SetEntries(newEntriesDeleter.Detach(),
			newSize);
		newEntriesDeleter.SetTo(oldEntries);
	} else if (fGenerations[newGeneration].entries == NULL) {
		// No memory for it: do with the arrays there are. That may be the
		// current generation's only.
		do {
			newGeneration = (newGeneration + 1) % fGenerationCount;
		} while (fGenerations[newGeneration].entries == NULL);
		entriesToFree = _ClearGeneration(newGeneration, entriesToFree);
	}

	// set the new generation and add the entry
	fCurrentGeneration = newGeneration;
	fGenerations[newGeneration].entries[0] = entry;
	fGenerations[newGeneration].next_index = 1;
	entry->generation = newGeneration;
	entry->index = 0;

	// free the old entries
	writeLocker.Unlock();
	_FreeEntries(entriesToFree);

	return true;
}


/*!	Removes all entries of a generation from the cache, and puts them in front
	of the list \a entriesToFree, which is returned.
	The cache must be write locked.
*/
EntryCacheEntry*
EntryCache::_ClearGeneration(int32 index, EntryCacheEntry* entriesToFree)
{
	EntryCacheGeneration& generation = fGenerations[index];
	for (int32 i = 0; i < generation.entries_size; i++) {
		EntryCacheEntry* entry = generation.entries[i];
		if (entry == NULL)
			continue;

		generation.entries[i] = NULL;
		fEntries.RemoveUnchecked(entry);

		entry->hash_link = entriesToFree;
		entriesToFree = entry;
	}

	return entriesToFree;
}


void
EntryCache::_FreeEntries(EntryCacheEntry* entry)
{
	while (entry != NULL) {
		EntryCacheEntry* next = entry->hash_link;
		free(entry);
		entry = next;
	}
}


/*!	The cache must be write locked. The low resource handler waits for that
	lock, so memory must not be waited for: if there is none, the table is
	resized another time.
*/
void
EntryCache::_ResizeTableIfNeeded()
{
	const size_t size = fEntries.ResizeNeeded();
	if (size == 0)
		return;

	void* table = malloc_etc(size,
		HEAP_DONT_WAIT_FOR_MEMORY | HEAP_DONT_LOCK_KERNEL_SPACE);
	if (table != NULL)
		fEntries.Resize(table, size);
}


/*!	Gives memory back: more or less of the older generations, depending on how
	urgent it is. They get their arrays again when they are needed.
*/
void
EntryCache::_FreeOldGenerations(int32 level)
{
	ReadLocker readLocker(fLock);
	int32 used = 0;
	for (int32 i = 0; i < fGenerationCount; i++) {
		if (fGenerations[i].entries != NULL)
			used++;
	}
	readLocker.Unlock();

	int32 keep = 1;
	if (level == B_LOW_RESOURCE_NOTE)
		keep = std::max(used * 3 / 4, (int32)1);
	else if (level == B_LOW_RESOURCE_WARNING)
		keep = std::max(used / 2, (int32)1);

	// (one at a time, so that nobody has to wait for long)
	for (int32 age = fGenerationCount - 1; age >= keep; age--) {
		WriteLocker writeLocker(fLock);

		const int32 index = (fCurrentGeneration + fGenerationCount - age)
			% fGenerationCount;
		EntryCacheGeneration& generation = fGenerations[index];
		if (generation.entries == NULL)
			continue;

		EntryCacheEntry* entriesToFree = _ClearGeneration(index, NULL);
		EntryCacheEntry** entries = generation.entries;
		generation.entries = NULL;
		generation.entries_size = 0;
		generation.next_index = 0;
		_ResizeTableIfNeeded();

		writeLocker.Unlock();

		_FreeEntries(entriesToFree);
		delete[] entries;
	}
}


/*static*/ void
EntryCache::_LowResourceHandler(void* data, uint32 resources, int32 level)
{
	MutexLocker listLocker(sCachesLock);
	DoublyLinkedList<EntryCache>::Iterator it = sCaches.GetIterator();
	while (EntryCache* cache = it.Next())
		cache->_FreeOldGenerations(level);
}
