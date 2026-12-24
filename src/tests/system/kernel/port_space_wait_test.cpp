/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	port_space_wait_test [seconds]: writers that wait for port space

	All messages that are queued in ports together may take a certain amount
	of memory. A writer that finds it used up waits until a message is read.
	It looked at the space first and got ready to be woken up afterwards; when
	the last message was read between the two, it slept on, though there was
	space.

	The test uses up the space. Then, over and over, one thread writes a
	message while the other reads one at about the same time, and none after
	it until the first is done. A write that runs into its timeout has missed
	its wake-up.

	Exit code 0: passed, 1: failed.
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <OS.h>


static const size_t kMessageSize = 250 * 1024;
static const int32 kMaxMessages = 1024;
static const bigtime_t kWriteTimeout = 1000000;

static port_id sFullPort;
static port_id sPort;
static sem_id sStart;
static sem_id sDone;
static bigtime_t sDelay;
static char sBuffer[kMessageSize];
static char sReadBuffer[kMessageSize];


static void
wait_for(bigtime_t time)
{
	const bigtime_t end = system_time() + time;
	while (system_time() < end)
		;
}


static status_t
reader(void*)
{
	while (acquire_sem(sStart) == B_OK) {
		wait_for(sDelay);

		int32 code;
		read_port_etc(sFullPort, &code, sReadBuffer, sizeof(sReadBuffer),
			B_RELATIVE_TIMEOUT, 0);
		release_sem(sDone);
	}
	return B_OK;
}


int
main(int argc, char** argv)
{
	const int seconds = argc > 1 ? atoi(argv[1]) : 5;

	sFullPort = create_port(kMaxMessages, "full port");
	sPort = create_port(1, "test port");
	sStart = create_sem(0, "start");
	sDone = create_sem(0, "done");
	if (sFullPort < 0 || sPort < 0 || sStart < 0 || sDone < 0) {
		printf("FAIL: setup\n");
		return 1;
	}

	int32 count = 0;
	status_t status = B_OK;
	while (count < kMaxMessages && status == B_OK) {
		status = write_port_etc(sFullPort, 1, sBuffer, kMessageSize,
			B_RELATIVE_TIMEOUT, 0);
		if (status == B_OK)
			count++;
	}
	printf("%d messages of %d KiB use up the space (%s)\n", (int)count,
		(int)(kMessageSize / 1024), strerror(status));
	if (status != B_WOULD_BLOCK || count < 2 || count == kMaxMessages) {
		printf("FAIL: expected to run out of space\n");
		return 1;
	}

	thread_id thread = spawn_thread(&reader, "reader", B_NORMAL_PRIORITY,
		NULL);
	resume_thread(thread);

	int32 rounds = 0;
	int32 missed = 0;
	int32 errors = 0;
	const bigtime_t end = system_time() + seconds * 1000000LL;
	while (system_time() < end && missed < 5 && errors == 0) {
		sDelay = rand() % 40;
		release_sem(sStart);
		wait_for(rand() % 40);

		status = write_port_etc(sPort, 2, sBuffer, kMessageSize,
			B_RELATIVE_TIMEOUT, kWriteTimeout);
		acquire_sem(sDone);
		rounds++;

		if (status == B_TIMED_OUT) {
			// with the space there: the next one may have it
			missed++;
			status = write_port_etc(sPort, 2, sBuffer, kMessageSize,
				B_RELATIVE_TIMEOUT, 0);
		}
		if (status != B_OK) {
			printf("write_port_etc(): %s\n", strerror(status));
			errors++;
			break;
		}

		// the space is used up again: move the message to the full port
		int32 code;
		if (read_port_etc(sPort, &code, sReadBuffer, sizeof(sReadBuffer),
				B_RELATIVE_TIMEOUT, 0) != (ssize_t)kMessageSize || code != 2
			|| write_port_etc(sFullPort, 1, sBuffer, kMessageSize,
				B_RELATIVE_TIMEOUT, 0) != B_OK) {
			errors++;
		}
	}

	delete_sem(sStart);
	wait_for_thread(thread, &status);
	delete_port(sPort);
	delete_port(sFullPort);

	printf("%d rounds, %d writes slept on though there was space, %d errors\n",
		(int)rounds, (int)missed, (int)errors);
	if (missed > 0 || errors > 0 || rounds == 0) {
		printf("FAIL\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
