// SPDX-License-Identifier: MIT

// Exercise a dual-address interface, e.g. under QEMU user networking:
// ipv6_source_test fe80::5054:ff:fe12:3456 fec0::5054:ff:fe12:3456
// A UDP connect needs a route but sends no packets.

#include <stdio.h>
#include <sys/socket.h>
#include <unistd.h>

#include <NetworkAddress.h>


static bool
check(const char* peer, const BNetworkAddress& expected,
	const BNetworkAddress* bound = NULL)
{
	BNetworkAddress destination(AF_INET6, peer, 12345, B_NO_ADDRESS_RESOLUTION);
	int fd = socket(AF_INET6, SOCK_DGRAM, 0);
	if (fd < 0)
		return false;

	sockaddr_in6 local;
	socklen_t length = sizeof(local);
	if ((bound != NULL && bind(fd, *bound, bound->Length()) != 0)
		|| connect(fd, destination, destination.Length()) != 0
		|| getsockname(fd, (sockaddr*)&local, &length) != 0) {
		perror(peer);
		close(fd);
		return false;
	}
	close(fd);

	BNetworkAddress actual(local);
	printf("%s -> %s (expected %s)\n", actual.ToString().String(), peer,
		expected.ToString(false).String());
	if (!actual.Equals(expected, false))
		return false;

	if (bound == NULL) {
		BNetworkAddress source;
		source.SetToWildcard(AF_INET6);
		if (source.ResolveForDestination(destination) != B_OK
			|| !source.Equals(expected, false)) {
			printf("route query returned %s\n", source.ToString().String());
			return false;
		}
	}
	return true;
}


int
main(int argc, char** argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: %s <link-local address> <SLAAC address>\n", argv[0]);
		return 2;
	}
	BNetworkAddress link(AF_INET6, argv[1], (uint16)0, B_NO_ADDRESS_RESOLUTION);
	BNetworkAddress slaac(AF_INET6, argv[2], (uint16)0, B_NO_ADDRESS_RESOLUTION);
	if (link.InitCheck() != B_OK || slaac.InitCheck() != B_OK)
		return 2;

	bool ok = check("fe80::2", link);
	ok &= check("ff02::1", link);
	ok &= check("fec0::2", slaac);
	ok &= check("2001:db8::1", slaac);
	ok &= check("fec0::2", link, &link);
	return ok ? 0 : 1;
}
