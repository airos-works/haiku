/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

#include <OS.h>

#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>


static bool
has_contents(const uint8* address, size_t size, uint8 value)
{
	for (size_t i = 0; i < size; i++) {
		if (address[i] != value) {
			fprintf(stderr, "offset %zu: expected %u, got %u\n",
				i, value, address[i]);
			return false;
		}
	}
	return true;
}


static bool
child_succeeded(pid_t child)
{
	int status;
	return child > 0 && waitpid(child, &status, 0) == child
		&& WIFEXITED(status) && WEXITSTATUS(status) == 0;
}


// Shrink a pair of mappings before growing them so both have room.
// The clone alone has per-page access rights. Its last page is writable.
static bool
test_clone_protections()
{
	const size_t size = 256 * B_PAGE_SIZE;
	const uint32 access = B_READ_AREA | B_WRITE_AREA;
	uint8* data = NULL;
	area_id area = create_area("resize original", (void**)&data, B_ANY_ADDRESS,
		size, B_NO_LOCK, access | B_CLONEABLE_AREA);
	if (area < 0)
		return false;

	uint8* alias = NULL;
	area_id clone = clone_area("resize alias", (void**)&alias, B_ANY_ADDRESS,
		access, area);
	if (clone < 0 || resize_area(area, 3 * B_PAGE_SIZE) != B_OK
		|| mprotect(alias, B_PAGE_SIZE, PROT_READ) != 0
		|| resize_area(area, size) != B_OK) {
		return false;
	}

	for (size_t i = 3 * B_PAGE_SIZE; i < size; i += B_PAGE_SIZE) {
		alias[i] = 42;
		if (data[i] != 42)
			return false;
	}
	delete_area(clone);
	delete_area(area);
	return true;
}


int
main()
{
	if (!test_clone_protections()) {
		fprintf(stderr, "clone protections after resize failed\n");
		return 1;
	}

	uint8* address = NULL;
	const size_t half = 16 * B_PAGE_SIZE;
	const size_t size = half * 2;
	area_id area = create_area("fork resize", (void**)&address, B_ANY_ADDRESS,
		size, B_NO_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (area < B_OK)
		return 1;
	memset(address, 0xa5, size);

	pid_t child = fork();
	if (child == 0) {
		area_id childArea = area_for(address);
		if (resize_area(childArea, half) != B_OK
			|| resize_area(childArea, size) != B_OK) {
			_exit(1);
		}

		// Check the inherited bounds in another child, then after its
		// cache can be merged back into this team's cache.
		pid_t grandchild = fork();
		if (grandchild == 0) {
			bool valid = has_contents(address, half, 0xa5)
				&& has_contents(address + half, half, 0);
			memset(address + half, 0x5a, half);
			_exit(valid ? 0 : 1);
		}
		_exit(child_succeeded(grandchild) && has_contents(address, half, 0xa5)
			&& has_contents(address + half, half, 0) ? 0 : 1);
	}

	bool valid = child_succeeded(child) && has_contents(address, size, 0xa5);
	delete_area(area);
	return valid ? 0 : 1;
}
