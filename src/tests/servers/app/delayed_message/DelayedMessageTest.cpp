/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */

#include <stdio.h>

#include <LinkReceiver.h>

#include "DelayedMessage.h"


static bool
check_order(port_id port)
{
	// A later deadline is already queued when two urgent requests arrive.
	const bigtime_t start = system_time();
	const bigtime_t delays[] = {300000, 40000, 120000};
	for (int32 i = 0; i < 3; i++) {
		DelayedMessage message(100 + i, start + delays[i], true);
		if (!message.AddTarget(port) || message.Flush() != B_OK)
			return false;
	}

	BPrivate::LinkReceiver receiver(port);
	const int32 expected[] = {101, 102, 100};
	for (int32 code : expected) {
		int32 received = -1;
		if (receiver.GetNextMessage(received, 2000000) != B_OK || received != code) {
			printf("Expected %" B_PRId32 ", received %" B_PRId32 "\n", code, received);
			return false;
		}
	}
	return true;
}


int
main()
{
	port_id port = create_port(4, "delayed message test");
	if (port < 0)
		return 1;
	bool ok = check_order(port);
	delete_port(port);
	printf("%s delayed messages in deadline order\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
