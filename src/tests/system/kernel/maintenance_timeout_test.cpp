/*
 * Distributed under the terms of the MIT License.
 */

#include <stdio.h>

#include <util/MaintenanceTimeout.h>


int
main()
{
	if (maintenance_deadline(42, 0) != 42
		|| maintenance_deadline(42, 999999) != 1000041
		|| maintenance_deadline(42, B_INFINITE_TIMEOUT) != B_INFINITE_TIMEOUT
		|| maintenance_deadline(B_INFINITE_TIMEOUT - 1, 1000000)
			!= B_INFINITE_TIMEOUT
		|| maintenance_deadline(B_INFINITE_TIMEOUT - 1000001, 1000000)
			!= B_INFINITE_TIMEOUT - 1) {
		fprintf(stderr, "short or infinite timeout changed or overflowed\n");
		return 1;
	}

	// The link checker and page daemon should get the same deadline even
	// when started at different points within a quantum.
	for (bigtime_t offset = 1; offset <= 50000; offset++) {
		if (maintenance_deadline(offset, 1000000) != 1050000
			|| maintenance_deadline(offset, 10000000) != 10050000) {
			fprintf(stderr, "unexpected deadline at %" B_PRIdBIGTIME "\n", offset);
			return 1;
		}
	}
	return 0;
}
