// SPDX-License-Identifier: MIT

#include <OS.h>

#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>


static bool
child_succeeded(pid_t child)
{
	int status;
	return child > 0 && waitpid(child, &status, 0) == child
		&& WIFEXITED(status) && WEXITSTATUS(status) == 0;
}


// The child keeps the lower cache alive until the parent changes access.
// With KDEBUG_LEVEL=2 the final mprotect used to assert (#693).
static bool
test_commitment()
{
	const size_t size = 256 * B_PAGE_SIZE;
	char* data = (char*)mmap(NULL, size, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int ends[2];
	if (data == MAP_FAILED || pipe(ends) != 0)
		return false;

	pid_t child = fork();
	if (child == 0) {
		close(ends[1]);
		char byte;
		_exit(read(ends[0], &byte, 1) == 0 ? 0 : 1);
	}

	close(ends[0]);
	int result = mprotect(data, size / 2, PROT_READ);
	close(ends[1]);
	if (!child_succeeded(child) || result != 0
		|| mprotect(data, size / 2, PROT_READ | PROT_WRITE) != 0) {
		return false;
	}

	for (size_t i = 0; i < size; i += B_PAGE_SIZE)
		data[i] = 1;
	return madvise(data, B_PAGE_SIZE, MADV_DONTNEED) == 0
		&& mprotect(data, B_PAGE_SIZE, PROT_NONE) == 0
		&& munmap(data, size) == 0;
}


static bool
test_locked_area()
{
	char* data = NULL;
	area_id id = create_area("locked fork", (void**)&data, B_ANY_ADDRESS,
		4 * B_PAGE_SIZE, B_FULL_LOCK, B_READ_AREA | B_WRITE_AREA);
	if (id < 0)
		return false;

	data[0] = 42;
	pid_t child = fork();
	if (child == 0) {
		if (data[0] != 42)
			_exit(1);
		data[0] = 43;
		_exit(0);
	}

	bool ok = child_succeeded(child) && data[0] == 42;
	return delete_area(id) == B_OK && ok;
}


int
main()
{
	alarm(30);
	bool commitment = test_commitment();
	bool locked = test_locked_area();
	printf("mprotect after fork: %s, locked area: %s\n",
		commitment ? "ok" : "failed", locked ? "ok" : "failed");
	return commitment && locked ? 0 : 1;
}
