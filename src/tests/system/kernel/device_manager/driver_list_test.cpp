/*
 * Distributed under the terms of the MIT License.
 */


// Exercise the kernel's driver iterator with a small module directory. Count
// both the directory walks and the references the real module loader would own.
#include "DriverList.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s\n", __LINE__, #condition); \
		exit(1); \
	} \
} while (0)


enum { kFirst, kMissing, kInvalid, kLast, kCount };
static driver_module_info sDrivers[kCount];
static int sReferences[kCount];
static bool sAvailable;
static bool sFailOpen;
static int sFailAt = -1;
static int sIndex;
static int sLimit;
static int sOpens;
static int sCloses;


void*
open_module_list_etc(const char* path, const char* suffix)
{
	CHECK(strcmp(suffix, "driver_v1") == 0);
	if (sFailOpen)
		return NULL;
	sOpens++;
	sIndex = 0;
	sLimit = strcmp(path, "drivers") == 0 ? kCount : 0;
	return &sIndex;
}


status_t
read_next_module_name(void* cookie, char* buffer, size_t* size)
{
	CHECK(cookie == &sIndex);
	if (sIndex == sFailAt)
		return B_IO_ERROR;
	if (sIndex == sLimit)
		return B_ENTRY_NOT_FOUND;
	*size = strlcpy(buffer, sDrivers[sIndex++].info.name, *size);
	return B_OK;
}


status_t
close_module_list(void* cookie)
{
	CHECK(cookie == &sIndex);
	sCloses++;
	return B_OK;
}


status_t
get_module(const char* path, module_info** info)
{
	for (int i = 0; i < kCount; i++) {
		if (strcmp(path, sDrivers[i].info.name) != 0)
			continue;
		if (i == kMissing && !sAvailable)
			return B_ENTRY_NOT_FOUND;
		sReferences[i]++;
		*info = &sDrivers[i].info;
		return B_OK;
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
put_module(const char* path)
{
	for (int i = 0; i < kCount; i++) {
		if (strcmp(path, sDrivers[i].info.name) == 0) {
			CHECK(sReferences[i] > 0);
			sReferences[i]--;
			return B_OK;
		}
	}
	return B_ENTRY_NOT_FOUND;
}


static void
expect_driver(DriverIterator& it, const char* skip, int index)
{
	driver_module_info* driver;
	CHECK(it.GetNext(skip, driver) == B_OK);
	CHECK(driver == &sDrivers[index]);
	CHECK(put_module(driver->info.name) == B_OK);
}


static void
check_reuse()
{
	driver_module_info* driver;
	const char* first = sDrivers[kFirst].info.name;
	const char* last = sDrivers[kLast].info.name;
	{
		DriverListCache cache;
		{
			DriverIterator it("drivers", &cache);
			expect_driver(it, first, kLast);
			CHECK(it.GetNext(first, driver) == B_ENTRY_NOT_FOUND);
		}
		CHECK(sReferences[kFirst] == 0 && sReferences[kMissing] == 0);
		CHECK(sReferences[kLast] == 1);

		// The node's own driver and the availability of dependencies can
		// change between nodes. Preserve the original directory order.
		sAvailable = true;
		{
			DriverIterator it("drivers", &cache);
			expect_driver(it, last, kFirst);
			expect_driver(it, last, kMissing);
			CHECK(it.GetNext(last, driver) == B_ENTRY_NOT_FOUND);
		}
		CHECK(sOpens == 1 && sCloses == 1);

		for (int i = 0; i < 2; i++) {
			DriverIterator it("empty", &cache);
			CHECK(it.GetNext("", driver) == B_ENTRY_NOT_FOUND);
		}
		CHECK(sOpens == 2 && sCloses == 2);

		DriverIterator it("drivers", &cache);
		CHECK(it.GetNext("", driver) == B_OK && driver == &sDrivers[kFirst]);
		CHECK(sReferences[kFirst] == 2);
	}

	// A selected driver can outlive the walk.
	CHECK(sReferences[kFirst] == 1);
	CHECK(put_module(driver->info.name) == B_OK);
}


static void
check_incomplete_walks()
{
	DriverListCache cache;
	driver_module_info* driver;
	int opens = sOpens;
	{
		sFailOpen = true;
		DriverIterator it("drivers", &cache);
		CHECK(it.GetNext("", driver) == B_NO_MEMORY);
		sFailOpen = false;
	}
	{
		DriverIterator it("drivers", &cache);
		expect_driver(it, "", kFirst);
		// Abandon the list before reaching the end.
	}
	CHECK(sReferences[kFirst] == 0);
	{
		sFailAt = 1;
		DriverIterator it("drivers", &cache);
		expect_driver(it, "", kFirst);
		CHECK(it.GetNext("", driver) == B_IO_ERROR);
		sFailAt = -1;
	}
	CHECK(sReferences[kFirst] == 0);
	{
		DriverIterator it("drivers", &cache);
		expect_driver(it, "", kFirst);
		expect_driver(it, "", kMissing);
		expect_driver(it, "", kLast);
		CHECK(it.GetNext("", driver) == B_ENTRY_NOT_FOUND);
	}
	CHECK(sOpens == opens + 3);
}


int
main()
{
	const char* names[] = { "drivers/a/driver_v1", "drivers/b/driver_v1",
		"drivers/c/driver_v1", "drivers/d/driver_v1" };
	for (int i = 0; i < kCount; i++) {
		sDrivers[i].info.name = names[i];
		sDrivers[i].supports_device = [](device_node*) { return 1.0f; };
		if (i != kInvalid)
			sDrivers[i].register_device = [](device_node*) { return B_OK; };
	}

	check_reuse();
	check_incomplete_walks();

	// Ordinary probes always open the directory and hold no extra reference.
	int opens = sOpens;
	for (int i = 0; i < 2; i++) {
		DriverIterator it("drivers", NULL);
		expect_driver(it, "", kFirst);
		CHECK(sReferences[kFirst] == 0);
	}
	CHECK(sOpens == opens + 2 && sCloses == sOpens);
	for (int i = 0; i < kCount; i++)
		CHECK(sReferences[i] == 0);

	puts("driver_list_test: directory reuse, retries and references passed");
	return 0;
}
