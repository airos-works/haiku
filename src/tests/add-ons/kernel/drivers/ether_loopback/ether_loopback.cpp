/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	ether_loopback: frames through a network device's own loopback, compared
	when they come back (ETHER_LOOPBACK_TEST, see ether_driver.h). Needs no
	cable and no partner; the device's normal link is back when each run
	ends. Runs several frame sizes, with and without checksum offload, and a
	throughput run.
*/


#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <unistd.h>

#include <OS.h>

#include <ether_driver.h>


static_assert(sizeof(((ether_loopback_test*)NULL)->name) == IF_NAMESIZE,
	"the name is an ifreq's");


static const char* sDevice;
static int sDeviceFD = -1;
static int sSocket = -1;


static status_t
run(ether_loopback_test& test)
{
	strlcpy(test.name, sDevice, sizeof(test.name));
	int result;
	if (sDeviceFD >= 0)
		result = ioctl(sDeviceFD, ETHER_LOOPBACK_TEST, &test, sizeof(test));
	else
		result = ioctl(sSocket, ETHER_LOOPBACK_TEST, &test, sizeof(test));
	return result < 0 ? errno : B_OK;
}


static int
get_mtu()
{
	ifreq request;
	memset(&request, 0, sizeof(request));
	strlcpy(request.ifr_name, sDevice, IF_NAMESIZE);
	if (sSocket < 0 || ioctl(sSocket, SIOCGIFMTU, &request, sizeof(request)) < 0)
		return 1500;
	return request.ifr_mtu;
}


static status_t
set_mtu(int mtu)
{
	ifreq request;
	memset(&request, 0, sizeof(request));
	strlcpy(request.ifr_name, sDevice, IF_NAMESIZE);
	request.ifr_mtu = mtu;
	if (ioctl(sSocket, SIOCSIFMTU, &request, sizeof(request)) < 0)
		return errno;
	return B_OK;
}


/*!	One run; prints a line and returns whether it passed. */
static bool
test_run(uint32 mode, uint32 size, uint32 flags, uint32 count, uint32 window,
	bool quiet = false)
{
	ether_loopback_test test;
	memset(&test, 0, sizeof(test));
	test.mode = mode;
	test.flags = flags;
	test.frame_size = size;
	test.count = count;
	test.window = window;
	test.timeout = 1000;

	status_t status = run(test);
	const bool bad = (flags & ETHER_LOOPBACK_BAD_CHECKSUM) != 0;
	const char* kind = (flags & ETHER_LOOPBACK_TX_CHECKSUM) != 0
		? (bad ? "tx bad" : "tx sum") : (bad ? "sw bad" : "sw sum");
	if (status != B_OK) {
		printf("%5" B_PRIu32 " %-7s: %s\n", size, kind, strerror(status));
		return false;
	}

	bool ip = size >= 66;
	bool pass = test.received == count && test.mismatched == 0
		&& test.duplicates == 0 && test.send_errors == 0;
	if (ip && (flags & ETHER_LOOPBACK_BAD_CHECKSUM) != 0)
		pass = pass && test.l4_checksum_valid == 0;

	double seconds = test.elapsed / 1000000.0;
	double mbits = seconds > 0
		? (double)test.received * size * 8 / seconds / 1000000 : 0;
	double frames = seconds > 0 ? test.received / seconds : 0;

	if (!quiet || !pass) {
		printf("%5" B_PRIu32 " %-7s: sent %" B_PRIu32 ", back %" B_PRIu32
			", differ %" B_PRIu32 ", dup %" B_PRIu32 ", order %" B_PRIu32
			", other %" B_PRIu32 "; device: ip ok %" B_PRIu32 ", tcp ok %"
			B_PRIu32 "/%" B_PRIu32 "; %.0f frames/s, %.1f Mbit/s%s\n",
			size, kind, test.sent, test.received, test.mismatched,
			test.duplicates, test.out_of_order, test.foreign,
			test.ip_checksum_valid, test.l4_checksum_valid,
			test.l4_checksum_reported, frames, mbits,
			pass ? "" : "  FAIL");
		if (test.mismatched > 0) {
			printf("        first difference: frame %" B_PRId32 " at byte %"
				B_PRId32 "\n", test.first_mismatch,
				test.first_mismatch_offset);
		}
		if (test.send_errors > 0)
			printf("        %" B_PRIu32 " not sent\n", test.send_errors);
	}

	static bool sShown;
	if (!sShown) {
		sShown = true;
		printf("        PHY in the loopback: BMCR 0x%04" B_PRIx32 ", BMSR 0x%04"
			B_PRIx32 "; after it: BMCR 0x%04" B_PRIx32 ", ANAR 0x%04" B_PRIx32
			", 1000BASE-T control 0x%04" B_PRIx32 "; link events %" B_PRIu32
			"\n", test.phy_control, test.phy_status, test.phy_control_after,
			test.phy_advertise_after, test.phy_gigabit_after,
			test.link_events);
	}
	return pass;
}


static void
usage(int exitCode)
{
	fprintf(stderr, "usage: ether_loopback [options] <device>\n"
		"  -m mac|phy  the loopback (default phy)\n"
		"  -s <sizes>  frame sizes, comma separated (default 60, 61, 64, 66,\n"
		"              67, 128, 256, 512, 1000, 1513, 1514 and the largest)\n"
		"  -n <count>  frames per size (default 200)\n"
		"  -w <frames> on the way at most (default 16)\n"
		"  -j <mtu>    also with this MTU (jumbo frames), restored after\n"
		"  -t <count>  throughput: frames of the largest size (default 100000)\n"
		"  -r <runs>   all of it this many times\n"
		"The device is asked directly when nothing has it open, else through\n"
		"the stack. Nothing reaches the network; its link is back after each\n"
		"run.\n");
	exit(exitCode);
}


int
main(int argc, char** argv)
{
	uint32 mode = ETHER_LOOPBACK_PHY;
	uint32 count = 200;
	uint32 window = 16;
	uint32 throughput = 100000;
	int jumboMTU = 0;
	int runs = 1;
	char* sizes = NULL;

	int option;
	while ((option = getopt(argc, argv, "m:s:n:w:j:t:r:h")) != -1) {
		switch (option) {
			case 'm':
				if (strcmp(optarg, "mac") == 0)
					mode = ETHER_LOOPBACK_MAC;
				else if (strcmp(optarg, "phy") == 0)
					mode = ETHER_LOOPBACK_PHY;
				else
					usage(1);
				break;
			case 's':
				sizes = optarg;
				break;
			case 'n':
				count = strtoul(optarg, NULL, 0);
				break;
			case 'w':
				window = strtoul(optarg, NULL, 0);
				break;
			case 'j':
				jumboMTU = atoi(optarg);
				break;
			case 't':
				throughput = strtoul(optarg, NULL, 0);
				break;
			case 'r':
				runs = atoi(optarg);
				break;
			case 'h':
				usage(0);
			default:
				usage(1);
		}
	}
	if (optind != argc - 1)
		usage(1);
	sDevice = argv[optind];

	sSocket = socket(AF_INET, SOCK_DGRAM, 0);
	sDeviceFD = open(sDevice, O_RDWR);
	if (sDeviceFD < 0 && errno != B_BUSY) {
		fprintf(stderr, "%s: %s\n", sDevice, strerror(errno));
		return 1;
	}
	printf("%s, %s loopback, through %s\n", sDevice,
		mode == ETHER_LOOPBACK_MAC ? "MAC" : "PHY",
		sDeviceFD >= 0 ? "the device" : "the stack");

	const int originalMTU = get_mtu();
	int failed = 0, passed = 0;

	for (int round = 0; round < runs; round++) {
		int mtus[2] = { originalMTU, jumboMTU };
		for (int m = 0; m < (jumboMTU > 0 ? 2 : 1); m++) {
			int mtu = mtus[m];
			if (mtu != get_mtu()) {
				status_t status = set_mtu(mtu);
				if (status != B_OK) {
					printf("MTU %d: %s\n", mtu, strerror(status));
					failed++;
					continue;
				}
				snooze(500000);
			}
			uint32 largest = mtu + 14;
			printf("MTU %d, round %d\n", mtu, round + 1);

			uint32 list[64];
			int listCount = 0;
			if (sizes != NULL) {
				char* copy = strdup(sizes);
				for (char* item = strtok(copy, ","); item != NULL
						&& listCount < 64; item = strtok(NULL, ","))
					list[listCount++] = strtoul(item, NULL, 0);
				free(copy);
			} else {
				const uint32 defaults[] = { 60, 61, 64, 66, 67, 128, 256, 512,
					1000, 1513, 1514 };
				for (uint32 size : defaults) {
					if (size <= largest)
						list[listCount++] = size;
				}
				if (largest > 1514) {
					list[listCount++] = 4096;
					list[listCount++] = 8000;
					list[listCount++] = largest - 1;
					list[listCount++] = largest;
				}
			}

			for (int i = 0; i < listCount; i++) {
				uint32 size = list[i];
				if (size > largest)
					continue;
				const uint32 variants[] = { 0, ETHER_LOOPBACK_TX_CHECKSUM,
					ETHER_LOOPBACK_BAD_CHECKSUM,
					ETHER_LOOPBACK_BAD_CHECKSUM | ETHER_LOOPBACK_TX_CHECKSUM };
				for (uint32 flags : variants) {
					if (flags != 0 && size < 66)
						continue;
					if (test_run(mode, size, flags, count, window))
						passed++;
					else
						failed++;
				}
			}

			if (throughput > 0) {
				printf("throughput, %" B_PRIu32 " frames of %" B_PRIu32
					" bytes:\n", throughput, largest);
				const uint32 variants[] = { 0, ETHER_LOOPBACK_TX_CHECKSUM };
				for (uint32 flags : variants) {
					if (test_run(mode, largest, flags, throughput, 64))
						passed++;
					else
						failed++;
				}
			}
		}
	}

	if (get_mtu() != originalMTU)
		set_mtu(originalMTU);
	if (sDeviceFD >= 0)
		close(sDeviceFD);
	close(sSocket);

	printf("%d runs passed, %d failed\n", passed, failed);
	return failed == 0 ? 0 : 1;
}
