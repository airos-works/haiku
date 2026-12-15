/*
 * Distributed under the terms of the MIT License.
 */


#include "DriverList.h"

#include <new>
#include <stdlib.h>
#include <string.h>

#include <util/Vector.h>


struct DriverListEntry {
	char*	name;
	bool	held;
};


struct DriverList : DoublyLinkedListLinkImpl<DriverList> {
	explicit DriverList(const char* prefix)
		:
		path(strdup(prefix))
	{
	}

	~DriverList()
	{
		for (int32 i = entries.Count() - 1; i >= 0; i--) {
			if (entries[i].held)
				put_module(entries[i].name);
			free(entries[i].name);
		}
		free(path);
	}

	DriverListEntry* Add(const char* name)
	{
		char* copy = strdup(name);
		if (copy == NULL || entries.Add({copy, false}) != B_OK) {
			free(copy);
			return NULL;
		}
		return &entries[entries.Count() - 1];
	}

	char*					path;
	Vector<DriverListEntry>	entries;
};


DriverListCache::~DriverListCache()
{
	while (DriverList* list = fLists.RemoveHead())
		delete list;
}


DriverIterator::DriverIterator(const char* path, DriverListCache* cache)
	:
	fCache(cache),
	fCached(NULL),
	fIndex(0),
	fCookie(NULL),
	fPending(NULL)
{
	if (cache != NULL) {
		DoublyLinkedList<DriverList>::Iterator it = cache->fLists.GetIterator();
		while (it.HasNext()) {
			DriverList* list = it.Next();
			if (strcmp(list->path, path) == 0) {
				fCached = list;
				return;
			}
		}
	}

	fCookie = open_module_list_etc(path, "driver_v1");
	if (fCookie != NULL && cache != NULL)
		fPending = new(std::nothrow) DriverList(path);
}


DriverIterator::~DriverIterator()
{
	if (fCookie != NULL)
		close_module_list(fCookie);
	delete fPending;
}


status_t
DriverIterator::GetNext(const char* skip, driver_module_info*& driver)
{
	while (true) {
		char buffer[B_FILE_NAME_LENGTH];
		DriverListEntry* entry;
		status_t status = _NextName(buffer, sizeof(buffer), entry);
		if (status != B_OK)
			return status;

		const char* name = entry != NULL ? entry->name : buffer;
		if (strcmp(skip, name) == 0)
			continue;

		// Retry failed lookups on later nodes. A dependency may have become
		// available in the meantime. The caller owns its usual reference.
		if (get_module(name, (module_info**)&driver) != B_OK)
			continue;

		// Keep a separate reference for the walk so we don't unload and
		// reload an unclaimed driver for every node on the bus.
		if (entry != NULL && !entry->held) {
			module_info* info;
			entry->held = get_module(name, &info) == B_OK;
		}

		if (driver->supports_device == NULL
			|| driver->register_device == NULL) {
			put_module(name);
			continue;
		}

		return B_OK;
	}
}


status_t
DriverIterator::_NextName(char* buffer, size_t size, DriverListEntry*& entry)
{
	if (fCached != NULL) {
		if (fIndex >= fCached->entries.Count())
			return B_ENTRY_NOT_FOUND;
		entry = &fCached->entries[fIndex++];
		return B_OK;
	}
	if (fCookie == NULL)
		return B_NO_MEMORY;

	// Record names in directory order, before filtering for this node. Only
	// publish a complete list. On allocation failure keep walking as usual.
	entry = NULL;
	size_t length = size;
	status_t status = read_next_module_name(fCookie, buffer, &length);
	if (fPending != NULL) {
		if (status == B_ENTRY_NOT_FOUND && fPending->path != NULL) {
			fCache->fLists.Add(fPending);
			fPending = NULL;
		} else if (status == B_OK) {
			if (length < size)
				entry = fPending->Add(buffer);
			if (entry == NULL) {
				delete fPending;
				fPending = NULL;
			}
		}
	}
	return status;
}
