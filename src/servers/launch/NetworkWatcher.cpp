/*
 * Copyright 2015, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


//!	The backbone of the NetworkAvailable event, and condition.


#include "NetworkWatcher.h"

#include <arpa/inet.h>

#include <Application.h>
#include <Autolock.h>
#include <Messenger.h>
#include <NetworkDevice.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>

#include <new>

#include "Utility.h"


static const bigtime_t kNetworkUpdateInterval = 1000000;
	// Update network availability every second

// From Beacon-OS: a link change (IFF_LINK) usually arrives while DHCP is
// still running (IFF_CONFIGURING), and on the Orange Pi RV's Wi-Fi no later
// notification made the network count as available, so "network_available"
// jobs (time sync, time zone setup) never ran. While the network is not
// available it is checked again every 5 seconds; once it is, the timer
// stops (a connected, idle machine is not woken for it).
static const uint32 kMsgRecheckNetwork = 'nwRc';
static const bigtime_t kRecheckInterval = 5000000;

static BLocker sLocker("network watcher");
static NetworkWatcher* sWatcher;

// The recheck runs on a thread of its own rather than a BMessageRunner: the
// system launch_daemon has no registrar (BRoster::Private()
// .SetWithoutRegistrar()), and a BMessageRunner, which the registrar runs,
// never fired there. A thread whose generation is no longer the current one
// ends after its next wait.
static int32 sRecheckGeneration;


struct recheck_data {
	BMessenger	target;
	int32		generation;
};


static status_t
recheck_network_thread(void* _data)
{
	recheck_data* data = (recheck_data*)_data;
	while (true) {
		snooze(kRecheckInterval);
		if (atomic_get(&sRecheckGeneration) != data->generation)
			break;
		BMessage recheck(kMsgRecheckNetwork);
		if (data->target.SendMessage(&recheck, (BHandler*)NULL, 0) != B_OK
			&& !data->target.IsValid()) {
			break;
		}
	}

	delete data;
	return B_OK;
}

static bool sLastNetworkAvailable;
static bigtime_t sLastNetworkUpdate;


/*!	Whether the interface has an address it can be reached at. net_server
	brings an interface up before DHCP has set its IFF_CONFIGURING flag, so
	the flags alone report the network as available before it has one.
	Link-local addresses (fe80::/10, which an interface gets as soon as it
	is up, and the 169.254/16 fallback of a failed DHCP) do not count: the
	jobs waiting for the network (time, updates) need a route.
*/
static bool
has_address(BNetworkInterface& interface)
{
	int32 count = interface.CountAddresses();
	for (int32 i = 0; i < count; i++) {
		BNetworkInterfaceAddress address;
		if (interface.GetAddressAt(i, address) != B_OK)
			continue;

		const BNetworkAddress& local = address.Address();
		if (local.IsEmpty() || local.IsWildcard() || local.IsLinkLocal())
			continue;
		if (local.Family() == AF_INET) {
			const sockaddr_in& in = (const sockaddr_in&)local.SockAddr();
			if ((ntohl(in.sin_addr.s_addr) & 0xffff0000) == 0xa9fe0000)
				continue;
		}
		return true;
	}

	return false;
}


NetworkListener::~NetworkListener()
{
}


// #pragma mark -


NetworkWatcher::NetworkWatcher()
	:
	BHandler("network watcher"),
	fAvailable(false),
	fRecheckThread(-1)
{
	if (be_app->Lock()) {
		be_app->AddHandler(this);

		start_watching_network(B_WATCH_NETWORK_INTERFACE_CHANGES
			| B_WATCH_NETWORK_LINK_CHANGES, this);
		be_app->Unlock();
	}
}


NetworkWatcher::~NetworkWatcher()
{
	atomic_add(&sRecheckGeneration, 1);
	if (be_app->Lock()) {
		stop_watching_network(this);

		be_app->RemoveHandler(this);
		be_app->Unlock();
	}
}


void
NetworkWatcher::AddListener(NetworkListener* listener)
{
	BAutolock lock(sLocker);
	fListeners.AddItem(listener);

	if (fListeners.CountItems() == 1)
		UpdateAvailability();
	else if (fAvailable) {
		// Beacon: a listener added after the network came up must hear
		// about it too.
		listener->NetworkAvailabilityChanged(true);
	}
}


void
NetworkWatcher::RemoveListener(NetworkListener* listener)
{
	BAutolock lock(sLocker);
	fListeners.RemoveItem(listener);
}


int32
NetworkWatcher::CountListeners() const
{
	BAutolock lock(sLocker);
	return fListeners.CountItems();
}


void
NetworkWatcher::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_NETWORK_MONITOR:
		case kMsgRecheckNetwork:
			UpdateAvailability();
			break;
	}
}


/*static*/ void
NetworkWatcher::Register(NetworkListener* listener)
{
	BAutolock lock(sLocker);
	if (sWatcher == NULL)
		sWatcher = new NetworkWatcher();

	sWatcher->AddListener(listener);
}


/*static*/ void
NetworkWatcher::Unregister(NetworkListener* listener)
{
	BAutolock lock(sLocker);
	sWatcher->RemoveListener(listener);

	if (sWatcher->CountListeners() == 0)
		delete sWatcher;
}


/*static*/ bool
NetworkWatcher::NetworkAvailable(bool immediate)
{
	if (!immediate
		&& system_time() - sLastNetworkUpdate < kNetworkUpdateInterval) {
		return sLastNetworkAvailable;
	}

	bool isAvailable = false;

	BNetworkRoster& roster = BNetworkRoster::Default();
	BNetworkInterface interface;
	uint32 cookie = 0;
	while (roster.GetNextInterface(&cookie, interface) == B_OK) {
		uint32 flags = interface.Flags();
		if ((flags & (IFF_LOOPBACK | IFF_CONFIGURING | IFF_UP | IFF_LINK))
				== (IFF_UP | IFF_LINK)
			&& has_address(interface)) {
			isAvailable = true;
			break;
		}
	}

	sLastNetworkAvailable = isAvailable;
	sLastNetworkUpdate = system_time();
	return isAvailable;
}


void
NetworkWatcher::UpdateAvailability()
{
	bool isAvailable = NetworkAvailable(true);
	// (the application's thread gets here, and so does the thread that adds
	// the first listener)
	BAutolock lock(sLocker);

	// the periodic check, only while there is no network
	if (isAvailable) {
		if (fRecheckThread >= 0) {
			atomic_add(&sRecheckGeneration, 1);
			fRecheckThread = -1;
		}
	} else if (fRecheckThread < 0) {
		recheck_data* data = new(std::nothrow) recheck_data;
		if (data != NULL) {
			data->target = BMessenger(this);
			data->generation = atomic_get(&sRecheckGeneration);
			fRecheckThread = spawn_thread(&recheck_network_thread,
				"network recheck", B_LOW_PRIORITY, data);
			if (fRecheckThread >= 0)
				resume_thread(fRecheckThread);
			else
				delete data;
		}
	}

	if (isAvailable != fAvailable) {
		fAvailable = isAvailable;

		for (int32 i = 0; i < fListeners.CountItems(); i++) {
			fListeners.ItemAt(i)->NetworkAvailabilityChanged(fAvailable);
		}
	}
}
