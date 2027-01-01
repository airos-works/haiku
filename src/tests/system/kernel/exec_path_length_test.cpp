// SPDX-License-Identifier: MIT

#include <stdio.h>
#include <string.h>

#include <OS.h>
#include <syscalls.h>


int
main()
{
	// The path must be rejected before argument processing. A truncated
	// path would look like a valid directory, with a different error.
	char path[B_PATH_NAME_LENGTH + 1];
	memset(path, '/', sizeof(path) - 1);
	path[sizeof(path) - 1] = '\0';
	const char* args[] = { NULL, NULL };
	status_t status = _kern_exec(path, args, sizeof(args), 0, 0, 0);
	if (status != B_NAME_TOO_LONG) {
		fprintf(stderr, "expected B_NAME_TOO_LONG, got %s\n", strerror(status));
		return 1;
	}

	return 0;
}
