/*
 * Distributed under the terms of the MIT License.
 */
#ifndef DEVICE_MANAGER_DRIVER_LIST_H
#define DEVICE_MANAGER_DRIVER_LIST_H


#include <device_manager.h>
#include <util/DoublyLinkedList.h>


struct DriverList;
struct DriverListEntry;


// Owned by one walk of the device tree, under the device manager lock.
class DriverListCache {
public:
								DriverListCache() = default;
								~DriverListCache();

private:
	friend class DriverIterator;

								DriverListCache(const DriverListCache&) = delete;
			DriverListCache&	operator=(const DriverListCache&) = delete;

			DoublyLinkedList<DriverList> fLists;
};


class DriverIterator {
public:
								DriverIterator(const char* path,
									DriverListCache* cache);
								~DriverIterator();

			status_t			GetNext(const char* skip,
									driver_module_info*& driver);

private:
								DriverIterator(const DriverIterator&) = delete;
			DriverIterator&		operator=(const DriverIterator&) = delete;

			status_t			_NextName(char* buffer, size_t size,
									DriverListEntry*& entry);

			DriverListCache*	fCache;
			DriverList*			fCached;
			int32				fIndex;
			void*				fCookie;
			DriverList*			fPending;
};


#endif	// DEVICE_MANAGER_DRIVER_LIST_H
