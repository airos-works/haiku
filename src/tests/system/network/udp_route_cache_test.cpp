/*
 * Distributed under the terms of the MIT License.
 */


/*! A connected socket must immediately see a new, more specific route,
    a change of peer, and removal of the route (#411). Uses only loopback.
*/


#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <net/if.h>
#include <net/route.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <NetworkInterface.h>
#include <NetworkRoute.h>


static bool
connect_to(int fd, sockaddr_in& address, const char* host)
{
	address.sin_addr.s_addr = inet_addr(host);
	return connect(fd, (sockaddr*)&address, sizeof(address)) == 0;
}


static bool
rejected(int fd)
{
	return send(fd, "X", 1, 0) < 0 && errno == ENETUNREACH;
}


int
main()
{
	int receiver = socket(AF_INET, SOCK_DGRAM, 0);
	int sender = socket(AF_INET, SOCK_DGRAM, 0);
	sockaddr_in address = {};
	address.sin_len = sizeof(address);
	address.sin_family = AF_INET;
	socklen_t length = sizeof(address);
	if (sender < 0 || receiver < 0
		|| bind(receiver, (sockaddr*)&address, length) != 0
		|| getsockname(receiver, (sockaddr*)&address, &length) != 0
		|| !connect_to(sender, address, "127.124.3.4")
		|| send(sender, "A", 1, 0) != 1) {
		perror("sending on loopback");
		return 1;
	}

	BNetworkInterface loop("loop");
	BNetworkRoute reject;
	sockaddr_in host = address;
	host.sin_port = 0;
	if (reject.SetDestination(*(sockaddr*)&host) != B_OK)
		return 1;
	reject.SetFlags(RTF_HOST | RTF_REJECT);
	status_t status = loop.AddRoute(reject);
	if (status != B_OK) {
		fprintf(stderr, "adding loopback route: %s\n", strerror(status));
		return 1;
	}

	bool ok = rejected(sender)
		&& connect_to(sender, address, "127.0.0.1")
		&& send(sender, "B", 1, 0) == 1
		&& connect_to(sender, address, "127.124.3.4")
		&& rejected(sender);
	status = loop.RemoveRoute(reject);
	if (status != B_OK) {
		fprintf(stderr, "removing loopback route: %s\n", strerror(status));
		return 1;
	}

	ok = ok && send(sender, "C", 1, 0) == 1;
	close(sender);
	close(receiver);
	printf("UDP route changes and reconnect: %s\n", ok ? "passed" : "failed");
	return ok ? 0 : 1;
}
