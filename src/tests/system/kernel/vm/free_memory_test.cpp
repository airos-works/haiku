/*
 * Distributed under the terms of the MIT License.
 */


#include <OS.h>

#include <stdio.h>
#include <stdlib.h>


// Compare the counters from the same snapshot. Other teams can change the
// system-wide totals between samples, so print the deltas for a quiet run.
static bool
sample(const char* phase, uint64& available)
{
	system_info info;
	if (get_system_info(&info) != B_OK)
		return false;

	available = info.free_memory;
	printf("%s: %" B_PRIu64 " bytes available, %" B_PRIu64 " pages used\n",
		phase, available, info.used_pages);
	return info.max_pages >= info.used_pages
		&& available == (info.max_pages - info.used_pages) * B_PAGE_SIZE;
}


int
main()
{
	const size_t size = 64 * 1024 * 1024;
	uint64 before, resident, after;
	if (!sample("before", before))
		return 1;

	char* buffer = (char*)malloc(size);
	if (buffer == NULL)
		return 1;

	volatile char* pages = buffer;
	for (size_t offset = 0; offset < size; offset += B_PAGE_SIZE)
		pages[offset] = 1;

	bool valid = sample("resident", resident);
	free(buffer);
	if (!valid || !sample("released", after))
		return 1;

	printf("consumed %" B_PRId64 " bytes, recovered %" B_PRId64 " bytes\n",
		(int64)before - (int64)resident, (int64)after - (int64)resident);
	return 0;
}
