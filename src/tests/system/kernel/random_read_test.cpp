/*
 * Distributed under the terms of the MIT License.
 */

/*! Check the interfaces sharing the random driver and time a reseed with
    runnable threads competing for every CPU (airos-works/haiku#710).
    The load stops on its own even on an affected kernel.
*/

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <OS.h>


static bigtime_t sEnd;


static int32
busy(void*)
{
	while (system_time() < sEnd)
		;
	return 0;
}


int
main()
{
	unsigned char buffer[4099];
	const size_t sizes[] = {1, 2, 3, 4, 7, 8, 31, 32, 255, 256, 257, 4097};
	int fd = open("/dev/urandom", O_RDWR);
	if (fd < 0) {
		perror("open");
		return 1;
	}

	for (size_t i = 0; i < sizeof(sizes) / sizeof(size_t); i++) {
		const size_t size = sizes[i];
		memset(buffer, 0x55, sizeof(buffer));
		if (read(fd, buffer + 1, size) != (ssize_t)size
			|| buffer[0] != 0x55 || buffer[size + 1] != 0x55
			|| write(fd, buffer + 1, size) != (ssize_t)size) {
			fprintf(stderr, "random device transfer failed at %zu bytes\n", size);
			return 1;
		}
	}
	close(fd);

	system_info info;
	get_system_info(&info);
	thread_id threads[128];
	int count = min_c(info.cpu_count * 6, 128);
	sEnd = system_time() + 8000000;
	for (int i = 0; i < count; i++) {
		threads[i] = spawn_thread(busy, "busy", B_NORMAL_PRIORITY, NULL);
		if (threads[i] < 0 || resume_thread(threads[i]) != B_OK)
			return 1;
	}

	snooze(200000);
	bigtime_t start = system_time();
	if (start >= sEnd || getentropy(buffer, 32) != 0)
		return 1;
	bigtime_t duration = system_time() - start;
	printf("getentropy with %d busy threads: %" B_PRIdBIGTIME " us\n",
		count, duration);

	for (int i = 0; i < count; i++) {
		status_t result;
		wait_for_thread(threads[i], &result);
	}
	return duration < 2000000 ? 0 : 1;
}
