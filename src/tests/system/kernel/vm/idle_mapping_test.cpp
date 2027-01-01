/*
 * Distributed under the terms of the MIT License.
 */

/*! Leave private memory untouched across several idle scans, then count the
    faults needed to read it again (airos-works/haiku#493). Run on an otherwise
    idle system with at least 256 MiB to spare.
*/

#include <stdio.h>
#include <sys/mman.h>

#include <OS.h>


int
main()
{
	const size_t size = 256 * 1024 * 1024;
	volatile uint8* data = (uint8*)mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (data == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	for (size_t i = 0; i < size; i += B_PAGE_SIZE)
		data[i] = (uint8)(i / B_PAGE_SIZE);

	system_info info;
	const bigtime_t end = system_time() + 35 * 60 * 1000000LL;
	do {
		get_system_info(&info);
		if (info.max_pages - info.used_pages < info.max_pages / 16) {
			fprintf(stderr, "Too little free memory to test idle aging\n");
			return 2;
		}
		snooze(1000000);
	} while (system_time() < end);

	get_system_info(&info);
	uint32 before = info.page_faults;
	bigtime_t start = system_time();
	for (size_t i = 0; i < size; i += B_PAGE_SIZE) {
		if (data[i] != (uint8)(i / B_PAGE_SIZE))
			return 1;
	}
	bigtime_t duration = system_time() - start;
	get_system_info(&info);
	uint32 faults = info.page_faults - before;
	printf("After 35 minutes: %" B_PRIu32 " faults, %" B_PRIdBIGTIME " us\n",
		faults, duration);
	// The counter is system wide. Allow some faults in other teams.
	return faults < size / B_PAGE_SIZE / 32 ? 0 : 1;
}
