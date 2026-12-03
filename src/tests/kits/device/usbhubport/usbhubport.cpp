/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Switches a hub's port power off and on, through usb_raw, and shows the
	port's status: for testing what a device that comes or goes does, without
	anyone at the machine (a suspended hub with remote wake-up on wakes its
	host when a device connects). Only on hubs that switch their ports one by
	one (wHubCharacteristics, bits 0 and 1: 01).

	usbhubport <hub> <port> status
	usbhubport <hub> <port> off|on
	usbhubport <hub> <port> on-wait      on, then how long until the device
	                                     connects (polled every 5 ms, 5 s)
	usbhubport <hub> <port> on-then <command ...>
	                                     on, then the command at once (a
	                                     sleep: the device connects while
	                                     the system goes to sleep)
	usbhubport <hub> <port> on-after <ms> <command ...>
	                                     the command at once, the power on
	                                     <ms> later
	<hub> is the hub's usb_raw device (listusb -v: /dev/bus/usb/...).
*/


#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <ByteOrder.h>
#include <OS.h>
#include <USBKit.h>


static const uint8 kClassOtherOut = 0x23;
static const uint8 kClassOtherIn = 0xa3;
static const uint8 kGetStatus = 0;
static const uint8 kClearFeature = 1;
static const uint8 kSetFeature = 3;
static const uint16 kPortPower = 8;


static status_t
port_status(BUSBDevice& hub, uint16 port, uint16* status, uint16* change)
{
	uint16 buffer[2];
	ssize_t length = hub.ControlTransfer(kClassOtherIn, kGetStatus, 0, port,
		sizeof(buffer), buffer);
	if (length != (ssize_t)sizeof(buffer))
		return length < 0 ? (status_t)length : B_ERROR;
	*status = B_LENDIAN_TO_HOST_INT16(buffer[0]);
	*change = B_LENDIAN_TO_HOST_INT16(buffer[1]);
	return B_OK;
}


static void
print_status(BUSBDevice& hub, uint16 port)
{
	uint16 status = 0, change = 0;
	status_t result = port_status(hub, port, &status, &change);
	if (result != B_OK) {
		printf("port %u: no status: %s\n", port, strerror(result));
		return;
	}
	printf("port %u: status %#06x (%s%s%s%s), change %#06x\n", port, status,
		(status & 0x0001) != 0 ? "connected" : "empty",
		(status & 0x0002) != 0 ? ", enabled" : "",
		(status & 0x0004) != 0 ? ", suspended" : "",
		(status & 0x0100) != 0 ? ", powered" : ", not powered", change);
}


static status_t
set_power(BUSBDevice& hub, uint16 port, bool on)
{
	// (usb_raw wants a buffer in user memory, also for no data)
	uint8 dummy;
	ssize_t result = hub.ControlTransfer(kClassOtherOut,
		on ? kSetFeature : kClearFeature, kPortPower, port, 0, &dummy);
	return result < 0 ? (status_t)result : B_OK;
}


int
main(int argc, char** argv)
{
	if (argc < 4) {
		fprintf(stderr, "usage: %s <hub> <port> status|off|on|on-wait"
			"|on-then <command ...>|on-after <ms> <command ...>\n", argv[0]);
		return 1;
	}

	BUSBDevice hub(argv[1]);
	if (hub.InitCheck() != B_OK) {
		fprintf(stderr, "%s: cannot open: %s\n", argv[1],
			strerror(hub.InitCheck()));
		return 1;
	}
	if (hub.Class() != 9) {
		fprintf(stderr, "%s: not a hub (class %u)\n", argv[1], hub.Class());
		return 1;
	}
	uint16 port = atoi(argv[2]);
	const char* action = argv[3];

	if (strcmp(action, "status") == 0) {
		print_status(hub, port);
		return 0;
	}
	if (strcmp(action, "off") == 0 || strcmp(action, "on") == 0) {
		status_t result = set_power(hub, port, strcmp(action, "on") == 0);
		if (result != B_OK) {
			fprintf(stderr, "port %u: %s\n", port, strerror(result));
			return 1;
		}
		print_status(hub, port);
		return 0;
	}
	if (strcmp(action, "on-wait") == 0) {
		bigtime_t start = system_time();
		status_t result = set_power(hub, port, true);
		if (result != B_OK) {
			fprintf(stderr, "port %u: %s\n", port, strerror(result));
			return 1;
		}
		while (system_time() - start < 5000000) {
			uint16 status = 0, change = 0;
			if (port_status(hub, port, &status, &change) == B_OK
				&& (status & 0x0001) != 0) {
				printf("port %u: connected %" B_PRIdBIGTIME " ms after the "
					"power came on\n", port, (system_time() - start) / 1000);
				print_status(hub, port);
				return 0;
			}
			snooze(5000);
		}
		printf("port %u: nothing connected within 5 s\n", port);
		return 1;
	}
	if (strcmp(action, "on-after") == 0 && argc > 5) {
		// the power comes on <ms> after the command started: from a child
		// (a request sent once the bus is suspended waits for the wake)
		bigtime_t delay = atoll(argv[4]) * 1000;
		pid_t child = fork();
		if (child < 0) {
			fprintf(stderr, "fork: %s\n", strerror(errno));
			return 1;
		}
		if (child == 0) {
			bigtime_t start = system_time();
			snooze(delay);
			status_t result = set_power(hub, port, true);
			fprintf(stderr, "usbhubport: port %u powered %" B_PRIdBIGTIME
				" ms after the start, %" B_PRIdBIGTIME " ms after that the "
				"request was done: %s\n", port, delay / 1000,
				(system_time() - start - delay) / 1000, strerror(result));
			return 0;
		}
		execvp(argv[5], argv + 5);
		fprintf(stderr, "%s: %s\n", argv[5], strerror(errno));
		return 1;
	}
	if (strcmp(action, "on-then") == 0 && argc > 4) {
		status_t result = set_power(hub, port, true);
		if (result != B_OK) {
			fprintf(stderr, "port %u: %s\n", port, strerror(result));
			return 1;
		}
		execvp(argv[4], argv + 4);
		fprintf(stderr, "%s: %s\n", argv[4], strerror(errno));
		return 1;
	}

	fprintf(stderr, "unknown action %s\n", action);
	return 1;
}
