/*
 * Copyright 2006-2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef DOMAINS_H
#define DOMAINS_H


#include <KernelExport.h>
#include <lock.h>
#include <util/list.h>
#include <util/DoublyLinkedList.h>

#include "routes.h"


struct net_device_interface;


// A connected datagram send borrows one reference for its entire dispatch.
// Slots are bounded per domain, independent of the number of sockets.
struct datagram_route_slot {
	spinlock		lock;
	bool			in_use;
	int32			generation;
	sockaddr_storage destination;
	net_route*		route;

	datagram_route_slot()
		:
		in_use(false),
		route(NULL)
	{
		B_INITIALIZE_SPINLOCK(&lock);
	}
};


struct net_domain_private : net_domain,
		DoublyLinkedListLinkImpl<net_domain_private> {
	recursive_lock		lock;

	RouteList			routes;
	RouteInfoList		route_infos;
	datagram_route_slot	datagram_routes[32];
};


net_domain* get_domain(int family);
status_t register_domain(int family, const char* name,
	struct net_protocol_module_info* module,
	struct net_address_module_info* addressModule, net_domain* *_domain);
status_t unregister_domain(net_domain* domain);

status_t init_domains();
status_t uninit_domains();


#endif	// DOMAINS_H
