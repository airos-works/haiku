/*
 * Copyright 2006-2009, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 *		Hugo Santos, hugosantos@gmail.com
 */


#include "EndpointManager.h"

#include <new>
#include <stdlib.h>
#include <unistd.h>

#include <KernelExport.h>
#include <util/Random.h>

#include <NetSecret.h>
#include <NetUtilities.h>
#include <net_stat.h>
#include <tracing.h>

#include "TCPEndpoint.h"


//#define TRACE_ENDPOINT_MANAGER
#ifdef TRACE_ENDPOINT_MANAGER
#	define TRACE(x) dprintf x
#else
#	define TRACE(x)
#endif

#if TCP_TRACING
#	define ENDPOINT_TRACING
#endif
#ifdef ENDPOINT_TRACING
namespace EndpointTracing {

class Bind : public AbstractTraceEntry {
public:
	Bind(TCPEndpoint* endpoint, ConstSocketAddress& address, bool ephemeral)
		:
		fEndpoint(endpoint),
		fEphemeral(ephemeral)
	{
		address.AsString(fAddress, sizeof(fAddress), true);
		Initialized();
	}

	Bind(TCPEndpoint* endpoint, SocketAddress& address, bool ephemeral)
		:
		fEndpoint(endpoint),
		fEphemeral(ephemeral)
	{
		address.AsString(fAddress, sizeof(fAddress), true);
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:e:%p bind%s address %s", fEndpoint,
			fEphemeral ? " ephemeral" : "", fAddress);
	}

protected:
	TCPEndpoint*	fEndpoint;
	char			fAddress[32];
	bool			fEphemeral;
};

class Connect : public AbstractTraceEntry {
public:
	Connect(TCPEndpoint* endpoint)
		:
		fEndpoint(endpoint)
	{
		endpoint->LocalAddress().AsString(fLocal, sizeof(fLocal), true);
		endpoint->PeerAddress().AsString(fPeer, sizeof(fPeer), true);
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:e:%p connect local %s, peer %s", fEndpoint, fLocal,
			fPeer);
	}

protected:
	TCPEndpoint*	fEndpoint;
	char			fLocal[32];
	char			fPeer[32];
};

class Unbind : public AbstractTraceEntry {
public:
	Unbind(TCPEndpoint* endpoint)
		:
		fEndpoint(endpoint)
	{
		//fStackTrace = capture_tracing_stack_trace(10, 0, false);

		endpoint->LocalAddress().AsString(fLocal, sizeof(fLocal), true);
		endpoint->PeerAddress().AsString(fPeer, sizeof(fPeer), true);
		Initialized();
	}

#if 0
	virtual void DumpStackTrace(TraceOutput& out)
	{
		out.PrintStackTrace(fStackTrace);
	}
#endif

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("tcp:e:%p unbind, local %s, peer %s", fEndpoint, fLocal,
			fPeer);
	}

protected:
	TCPEndpoint*	fEndpoint;
	//tracing_stack_trace* fStackTrace;
	char			fLocal[32];
	char			fPeer[32];
};

}	// namespace EndpointTracing

#	define T(x)	new(std::nothrow) EndpointTracing::x
#else
#	define T(x)
#endif	// ENDPOINT_TRACING


static const uint16 kLastReservedPort = 1023;
static const uint16 kFirstEphemeralPort = 10000;
static const uint16 kLastEphemeralPort = 65535;


/*!	A keyed hash of all of both addresses and ports. The table uses its low
	bits, and those have to depend on what differs between the connections of a
	server: its peers' ports and the low half of their addresses. The address
	module's hash only has them in the high bits, so that all connections of a
	server on IPv4 shared one bucket, and each segment received walked the
	whole list. The key keeps the peers from choosing the bucket.
*/
static size_t
hash_connection(const sockaddr* local, const sockaddr* peer)
{
	uint8 data[2 * (16 + 2)];
	size_t length = append_address(data, local);
	length += append_address(data + length, peer);

	return (size_t)net_secret_hash(gTCPSecret, data, length);
}


ConnectionHashDefinition::ConnectionHashDefinition(EndpointManager* manager)
	:
	fManager(manager)
{
}


size_t
ConnectionHashDefinition::HashKey(const KeyType& key) const
{
	return hash_connection(key.first, key.second);
}


size_t
ConnectionHashDefinition::Hash(TCPEndpoint* endpoint) const
{
	return hash_connection(*endpoint->LocalAddress(),
		*endpoint->PeerAddress());
}


bool
ConnectionHashDefinition::Compare(const KeyType& key,
	TCPEndpoint* endpoint) const
{
	return endpoint->LocalAddress().EqualTo(key.first, true)
		&& endpoint->PeerAddress().EqualTo(key.second, true);
}


TCPEndpoint*&
ConnectionHashDefinition::GetLink(TCPEndpoint* endpoint) const
{
	return endpoint->fConnectionHashLink;
}


//	#pragma mark -


size_t
EndpointHashDefinition::HashKey(uint16 port) const
{
	return port;
}


size_t
EndpointHashDefinition::Hash(TCPEndpoint* endpoint) const
{
	return endpoint->LocalAddress().Port();
}


bool
EndpointHashDefinition::Compare(uint16 port, TCPEndpoint* endpoint) const
{
	return endpoint->LocalAddress().Port() == port;
}


bool
EndpointHashDefinition::CompareValues(TCPEndpoint* first,
	TCPEndpoint* second) const
{
	return first->LocalAddress().Port() == second->LocalAddress().Port();
}


TCPEndpoint*&
EndpointHashDefinition::GetLink(TCPEndpoint* endpoint) const
{
	return endpoint->fEndpointHashLink;
}


//	#pragma mark -


EndpointManager::EndpointManager(net_domain* domain)
	:
	fDomain(domain),
	fConnectionHash(this),
	fLastPort(0)
{
	rw_lock_init(&fLock, "TCP endpoint manager");
}


EndpointManager::~EndpointManager()
{
	rw_lock_destroy(&fLock);
}


status_t
EndpointManager::Init()
{
	status_t status = fConnectionHash.Init();
	if (status == B_OK)
		status = fEndpointHash.Init();

	return status;
}


//	#pragma mark - connections


/*!	Whether \a endpoint may use the address and port of \a user, too: both
	have to agree to that with SO_REUSEPORT before they are bound, and belong
	to the same user, so that nobody can take connections from someone else's
	server. The server's connections inherit the option, a new process can join
	at any time.
*/
bool
EndpointManager::_CanSharePort(TCPEndpoint* endpoint, TCPEndpoint* user) const
{
	return (endpoint->socket->options & SO_REUSEPORT) != 0
		&& (user->socket->options & SO_REUSEPORT) != 0
		&& endpoint->fPortOwner == user->fPortOwner;
}


/*!	Spreads the connections to an address that several sockets listen on
	(SO_REUSEPORT) over them. \a first is the one the hash table has found, all
	others with the same key follow in its bucket. You must hold the fLock.
*/
TCPEndpoint*
EndpointManager::_SelectListener(TCPEndpoint* first, const sockaddr* local,
	const sockaddr* peer)
{
	if (first == NULL || (first->socket->options & SO_REUSEPORT) == 0)
		return first;

	uint32 selected = 0;
	for (int32 pass = 0; pass < 2; pass++) {
		uint32 count = 0;
		for (TCPEndpoint* endpoint = first; endpoint != NULL;
				endpoint = endpoint->fConnectionHashLink) {
			if (endpoint->State() != LISTEN
				|| !endpoint->LocalAddress().EqualTo(*first->LocalAddress(),
					true)
				|| !endpoint->PeerAddress().EqualTo(*first->PeerAddress(),
					true))
				continue;

			if (pass == 1 && count == selected)
				return endpoint;
			count++;
		}
		if (count <= 1)
			break;

		// (the table uses the low bits)
		selected = (hash_connection(local, peer) >> 16) % count;
	}

	return first;
}


/*!	Returns the endpoint matching the connection.
	You must hold the manager's lock when calling this method (either read or
	write).
*/
TCPEndpoint*
EndpointManager::_LookupConnection(const sockaddr* local, const sockaddr* peer)
{
	return fConnectionHash.Lookup(std::make_pair(local, peer));
}


status_t
EndpointManager::SetConnection(TCPEndpoint* endpoint, const sockaddr* _local,
	const sockaddr* peer, const sockaddr* interfaceLocal)
{
	TRACE(("EndpointManager::SetConnection(%p)\n", endpoint));

	WriteLocker _(fLock);

	SocketAddressStorage local(AddressModule());
	local.SetTo(_local);

	// (the address an earlier connection of the socket was given does not
	// have to fit this one)
	const bool selectLocal = local.IsEmpty(false)
		|| endpoint->fLocalAddressSelected;
	if (selectLocal) {
		uint16 port = local.Port();
		local.SetTo(interfaceLocal);
		local.SetPort(port);
	}

	// We want to create a connection for (local, peer), so check to make sure
	// that this pair is not already in use by an existing connection.
	if (_LookupConnection(*local, peer) != NULL)
		return EADDRINUSE;

	// BOpenHashTable doesn't support inserting duplicate objects. Since
	// BOpenHashTable is a chained hash table where the items are required to
	// be intrusive linked list nodes, inserting the same object twice will
	// create a cycle in the linked list, which is not handled currently.
	//
	// We need to makes sure to remove any existing copy of this endpoint
	// object from the table in order to handle calling connect() on a closed
	// socket to connect to a different remote (address, port) than it was
	// originally used for.
	//
	// We use RemoveUnchecked here because we don't want the hash table to
	// resize itself after this removal when we are planning to just add
	// another. Remove with the old addresses: the hash table uses them to
	// locate the bucket that currently contains this endpoint.
	fConnectionHash.RemoveUnchecked(endpoint);

	endpoint->LocalAddress().SetTo(*local);
	endpoint->fLocalAddressSelected = selectLocal;
	endpoint->PeerAddress().SetTo(peer);
	T(Connect(endpoint));

	fConnectionHash.Insert(endpoint);
	return B_OK;
}


/*!	Takes \a endpoint out of the connection table, so that its addresses can
	be used by another connection. It stays bound to its port.
*/
void
EndpointManager::RemoveConnection(TCPEndpoint* endpoint)
{
	WriteLocker _(fLock);
	fConnectionHash.Remove(endpoint);
}


status_t
EndpointManager::SetPassive(TCPEndpoint* endpoint)
{
	WriteLocker _(fLock);

	if (!endpoint->IsBound()) {
		// if the socket is unbound first bind it to ephemeral
		SocketAddressStorage local(AddressModule());
		local.SetToEmpty();

		endpoint->fPortOwner = geteuid();
		status_t status = _BindToEphemeral(endpoint, *local);
		if (status < B_OK)
			return status;
	}

	SocketAddressStorage passive(AddressModule());
	passive.SetToEmpty();

	TCPEndpoint* user = _LookupConnection(*endpoint->LocalAddress(), *passive);
	if (user != NULL && !_CanSharePort(endpoint, user))
		return EADDRINUSE;

	// it is still in there if connect() failed, see SetConnection()
	fConnectionHash.RemoveUnchecked(endpoint);

	endpoint->PeerAddress().SetTo(*passive);
	fConnectionHash.Insert(endpoint);
	return B_OK;
}


TCPEndpoint*
EndpointManager::FindConnection(sockaddr* local, sockaddr* peer)
{
	ReadLocker _(fLock);

	TCPEndpoint *endpoint = _LookupConnection(local, peer);
	if (endpoint != NULL) {
		TRACE(("TCP: Received packet corresponds to explicit endpoint %p\n",
			endpoint));
		if (gSocketModule->acquire_socket(endpoint->socket))
			return endpoint;
	}

	// no explicit endpoint exists, check for wildcard endpoints

	SocketAddressStorage wildcard(AddressModule());
	wildcard.SetToEmpty();

	endpoint = _SelectListener(_LookupConnection(local, *wildcard), local,
		peer);
	if (endpoint != NULL) {
		TRACE(("TCP: Received packet corresponds to wildcard endpoint %p\n",
			endpoint));
		if (gSocketModule->acquire_socket(endpoint->socket))
			return endpoint;
	}

	SocketAddressStorage localWildcard(AddressModule());
	localWildcard.SetToEmpty();
	localWildcard.SetPort(AddressModule()->get_port(local));

	endpoint = _SelectListener(_LookupConnection(*localWildcard, *wildcard),
		local, peer);
	if (endpoint != NULL) {
		TRACE(("TCP: Received packet corresponds to local wildcard endpoint "
			"%p\n", endpoint));
		if (gSocketModule->acquire_socket(endpoint->socket))
			return endpoint;
	}

	// no matching endpoint exists
	TRACE(("TCP: no matching endpoint!\n"));

	return NULL;
}


//	#pragma mark - endpoints


status_t
EndpointManager::Bind(TCPEndpoint* endpoint, const sockaddr* address)
{
	// check the family
	if (!AddressModule()->is_same_family(address))
		return EAFNOSUPPORT;

	WriteLocker locker(fLock);

	endpoint->fPortOwner = geteuid();
	endpoint->fLocalAddressSelected = false;

	if (AddressModule()->get_port(address) == 0)
		return _BindToEphemeral(endpoint, address);

	return _BindToAddress(locker, endpoint, address);
}


status_t
EndpointManager::BindChild(TCPEndpoint* endpoint, const sockaddr* address)
{
	WriteLocker _(fLock);
	return _Bind(endpoint, address);
}


/*! You must have fLock write locked when calling this method. */
status_t
EndpointManager::_BindToAddress(WriteLocker& locker, TCPEndpoint* endpoint,
	const sockaddr* _address)
{
	ConstSocketAddress address(AddressModule(), _address);
	uint16 port = address.Port();

	TRACE(("EndpointManager::BindToAddress(%p)\n", endpoint));
	T(Bind(endpoint, address, false));

	// TODO: this check follows very typical UNIX semantics
	// and generally should be improved.
	if (ntohs(port) <= kLastReservedPort && geteuid() != 0)
		return B_PERMISSION_DENIED;

	const bool reuse = (endpoint->socket->options & SO_REUSEADDR) != 0;
	int32 waited = 0;
	bool retry;
	do {
		EndpointTable::ValueIterator portUsers = fEndpointHash.Lookup(port);
		retry = false;

		while (portUsers.HasNext()) {
			TCPEndpoint* user = portUsers.Next();

			if (!address.IsEmpty(false) && !user->LocalAddress().IsEmpty(false)
				&& !address.EqualTo(*user->LocalAddress(), false))
				continue;
			if (_CanSharePort(endpoint, user))
				continue;

			// Note, while we hold our lock, the endpoint cannot go away,
			// it can only change its state - IsLocal() is safe to be used
			// without having the endpoint locked.
			tcp_state userState = user->State();

			// Connections do not keep a server from being started again,
			// as long as nobody listens. Those of its predecessor have
			// inherited the option; a connection without it has to be over.
			if (reuse && userState != LISTEN
				&& (userState == TIME_WAIT || userState == CLOSED
					|| (user->socket->options & SO_REUSEADDR) != 0))
				continue;

			// Check if this belongs to a local connection
			if (user->IsLocal()
				&& (userState > ESTABLISHED || userState == CLOSED)) {
				// This is a closing local connection - give it some time
				// to go away for real, but don't insist on it
				if (waited == 2)
					continue;

				locker.Unlock();
				snooze(10000);
				locker.Lock();
					// TODO: make this better
				waited++;
				retry = true;
				break;
			}

			return EADDRINUSE;
		}
	} while (retry);

	return _Bind(endpoint, *address);
}


/*! You must have fLock write locked when calling this method. */
status_t
EndpointManager::_BindToEphemeral(TCPEndpoint* endpoint,
	const sockaddr* address)
{
	TRACE(("EndpointManager::BindToEphemeral(%p)\n", endpoint));

	// RFC 6056 algorithm 1: start at a random port each time, so that the
	// next port cannot be told from the last one (airos-works/haiku#127).
	// The range is FreeBSD's: ports stay bound while their connections are
	// in TIME_WAIT, so IANA's 16384 dynamic ports would run out at about
	// 140 connections a second.
	const uint32 count = (uint32)kLastEphemeralPort - kFirstEphemeralPort + 1;
	uint32 offset = secure_get_random<uint32>() % count;

	for (uint32 i = 0; i < count; i++) {
		uint16 port = htons(kFirstEphemeralPort + (offset + i) % count);

		if (!fEndpointHash.Lookup(port).HasNext()) {
			// found a port
			SocketAddressStorage newAddress(AddressModule());
			newAddress.SetTo(address);
			newAddress.SetPort(port);

			TRACE(("   EndpointManager::BindToEphemeral(%p) -> %s\n",
				endpoint, AddressString(Domain(), *newAddress,
				true).Data()));
			T(Bind(endpoint, newAddress, true));

			return _Bind(endpoint, *newAddress);
		}
	}

	// could not find a port!
	return EADDRINUSE;
}


status_t
EndpointManager::_Bind(TCPEndpoint* endpoint, const sockaddr* address)
{
	// Thus far we have checked if the Bind() is allowed

	status_t status = endpoint->next->module->bind(endpoint->next, address);
	if (status < B_OK)
		return status;

	fEndpointHash.Insert(endpoint);

	return B_OK;
}


status_t
EndpointManager::Unbind(TCPEndpoint* endpoint)
{
	TRACE(("EndpointManager::Unbind(%p)\n", endpoint));
	T(Unbind(endpoint));

	WriteLocker _(fLock);

	if (endpoint == NULL || !endpoint->IsBound()) {
		TRACE(("  endpoint is unbound.\n"));
		return B_BAD_VALUE;
	}

	if (!fEndpointHash.Remove(endpoint))
		panic("bound endpoint %p not in hash!", endpoint);

	fConnectionHash.Remove(endpoint);

	(*endpoint->LocalAddress())->sa_len = 0;

	return B_OK;
}


/*!	Aborts the connections whose local address is no longer assigned to an
	interface (see TCPEndpoint::AbortIfLocalAddressRemoved()).
	Endpoints are locked before the manager in other paths, so they are
	collected (with a reference) first and checked without fLock held.
*/
void
EndpointManager::AbortConnectionsWithoutLocalAddress()
{
	ReadLocker locker(fLock);

	size_t count = fConnectionHash.CountElements();
	if (count == 0)
		return;

	TCPEndpoint** endpoints
		= (TCPEndpoint**)malloc(count * sizeof(TCPEndpoint*));
	if (endpoints == NULL) {
		dprintf("tcp: no memory to check %" B_PRIuSIZE " connections for "
			"removed local addresses\n", count);
		return;
	}

	size_t found = 0;
	ConnectionTable::Iterator iterator = fConnectionHash.GetIterator();
	while (found < count && iterator.HasNext()) {
		TCPEndpoint* endpoint = iterator.Next();
		if (gSocketModule->acquire_socket(endpoint->socket))
			endpoints[found++] = endpoint;
	}

	locker.Unlock();

	for (size_t i = 0; i < found; i++) {
		endpoints[i]->AbortIfLocalAddressRemoved();
		gSocketModule->release_socket(endpoints[i]->socket);
	}

	free(endpoints);
}


/*!	Answers a SYN with a SYN-ACK whose sequence number is a SYN cookie, and
	keeps nothing: the listener's queue is full.
*/
status_t
EndpointManager::ReplyWithSynCookie(tcp_segment_header& segment,
	net_buffer* buffer, uint32 cookie, uint16 maxSegmentSize)
{
	net_buffer* reply = gBufferModule->create(512);
	if (reply == NULL)
		return B_NO_MEMORY;

	AddressModule()->set_to(reply->source, buffer->destination);
	AddressModule()->set_to(reply->destination, buffer->source);

	tcp_segment_header outSegment(TCP_FLAG_SYNCHRONIZE | TCP_FLAG_ACKNOWLEDGE);
	outSegment.sequence = cookie;
	outSegment.acknowledge = segment.sequence + 1;
	outSegment.advertised_window = 65535;
	outSegment.urgent_offset = 0;
	outSegment.max_segment_size = maxSegmentSize;
		// no window scaling, timestamps or SACK: the cookie cannot keep them

	status_t status = add_tcp_header(AddressModule(), outSegment, reply);
	if (status == B_OK)
		status = Domain()->module->send_data(NULL, reply);
	if (status == B_OK)
		NET_STAT_INC(gStackModule, tcp_syn_cookies_sent);
	else
		gBufferModule->free(reply);

	return status;
}


status_t
EndpointManager::ReplyWithReset(tcp_segment_header& segment, net_buffer* buffer)
{
	TRACE(("TCP: Sending RST...\n"));

	net_buffer* reply = gBufferModule->create(512);
	if (reply == NULL)
		return B_NO_MEMORY;

	AddressModule()->set_to(reply->source, buffer->destination);
	AddressModule()->set_to(reply->destination, buffer->source);

	tcp_segment_header outSegment(TCP_FLAG_RESET);
	outSegment.sequence = 0;
	outSegment.acknowledge = 0;
	outSegment.advertised_window = 0;
	outSegment.urgent_offset = 0;

	if ((segment.flags & TCP_FLAG_ACKNOWLEDGE) == 0) {
		outSegment.flags |= TCP_FLAG_ACKNOWLEDGE;
		outSegment.acknowledge = segment.sequence + buffer->size;
		// TODO: Confirm:
		if ((segment.flags & (TCP_FLAG_SYNCHRONIZE | TCP_FLAG_FINISH)) != 0)
			outSegment.acknowledge++;
	} else
		outSegment.sequence = segment.acknowledge;

	status_t status = add_tcp_header(AddressModule(), outSegment, reply);
	if (status == B_OK)
		status = Domain()->module->send_data(NULL, reply);
	if (status == B_OK)
		NET_STAT_INC(gStackModule, tcp_resets_sent);

	if (status != B_OK)
		gBufferModule->free(reply);

	return status;
}


void
EndpointManager::Dump() const
{
	kprintf("-------- TCP Domain %p ---------\n", this);
	kprintf("%10s %21s %21s %8s %8s %12s\n", "address", "local", "peer",
		"recv-q", "send-q", "state");

	ConnectionTable::Iterator iterator = fConnectionHash.GetIterator();

	while (iterator.HasNext()) {
		TCPEndpoint *endpoint = iterator.Next();

		char localBuf[64], peerBuf[64];
		endpoint->LocalAddress().AsString(localBuf, sizeof(localBuf), true);
		endpoint->PeerAddress().AsString(peerBuf, sizeof(peerBuf), true);

		kprintf("%p %21s %21s %8lu %8lu %12s\n", endpoint, localBuf, peerBuf,
			endpoint->fReceiveQueue.Available(), endpoint->fSendQueue.Used(),
			name_for_state(endpoint->State()));
	}
}

