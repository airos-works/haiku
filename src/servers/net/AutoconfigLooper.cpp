/*
 * Copyright 2006-2012, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 *		Alexander von Gluck, kallisti5@unixzen.com
 */


#include "AutoconfigLooper.h"

#include <algorithm>
#include <errno.h>
#include <net/if_dl.h>
#include <net/if_media.h>
#include <net/if_types.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <syslog.h>

#include <MessageRunner.h>
#include <NetworkDevice.h>
#include <NetworkInterface.h>
#include <NetworkNotifications.h>

#include <device_manager_defs.h>
#include <syscalls.h>

#include "DHCPClient.h"
#include "DHCPv6Client.h"
#include "NetServer.h"
#include "SLAACClient.h"


static const uint32 kMsgReadyToRun = 'rdyr';
static const uint32 kMsgCheckConfiguration = 'ckcf';

static const bigtime_t kCheckConfigurationInterval = 10000000LL;
	// how often the lease's address and default route are verified

// A wireless interface that is up but stays without a lease after its link
// came, or without the link it had, is restarted (down and up: the driver
// resets the chip and joins again). After a sleep the M1 iMac's Wi-Fi once
// stayed joined without a DHCP answer for 7 minutes, and once in the middle
// of a join, and nothing else would have brought it back
// (airos-works/haiku#285). Each restart without a lease in between doubles
// the wait, up to 16 times.
static const bigtime_t kLeaseWait = 30000000LL;
static const bigtime_t kLinkWait = 60000000LL;
static const int32 kMaxWaitShift = 4;

// An auto-join attempt that has not produced a link after this long lets
// the next scan start another one. Each attempt that fails doubles the wait,
// so a network that cannot be joined (a wrong password, a supplicant asking
// for one) is not joined again every few seconds.
static const bigtime_t kMinAutoJoinTimeout = 60000000LL;
static const bigtime_t kMaxAutoJoinTimeout = 300000000LL;
// No auto-join while the user joins a network, for instance while they type
// its password.
static const bigtime_t kUserJoinTimeout = 120000000LL;


AutoconfigLooper::AutoconfigLooper(BMessenger target, const char* device,
	bool autoIPv4, bool autoIPv6)
	: BLooper(device),
	fTarget(target),
	fDevice(device),
	fCurrentClient(NULL),
	fCheckRunner(NULL),
	fSLAACClient(NULL),
	fDHCPv6Client(NULL),
	fLastMediaStatus(0),
	fJoiningNetwork(false),
	fJoinStarted(0),
	fJoinTimeout(kMinAutoJoinTimeout),
	fConfigured(false),
	fLeftNetwork(false),
	fLinkChanged(system_time()),
	fHadLink(false),
	fLastLinkCheck(0),
	fSuspendGeneration(0),
	fRestarts(0),
	fAutoIPv4(autoIPv4),
	fAutoIPv6(autoIPv6)
{
	BMessage ready(kMsgReadyToRun);
	PostMessage(&ready);
}


AutoconfigLooper::~AutoconfigLooper()
{
	delete fCheckRunner;
	_RemoveClient();
	_RemoveSLAAC();
	_RemoveDHCPv6();
}


void
AutoconfigLooper::_RemoveClient()
{
	if (fCurrentClient == NULL)
		return;

	delete fCurrentClient;
	fCurrentClient = NULL;
}


void
AutoconfigLooper::_RemoveSLAAC()
{
	if (fSLAACClient == NULL)
		return;

	delete fSLAACClient;
	fSLAACClient = NULL;
}


void
AutoconfigLooper::_RemoveDHCPv6()
{
	if (fDHCPv6Client == NULL)
		return;

	delete fDHCPv6Client;
	fDHCPv6Client = NULL;
}


void
AutoconfigLooper::_ConfigureIPv6()
{
	if (fSLAACClient == NULL) {
		fSLAACClient = new SLAACClient(fTarget, fDevice.String());
		AddHandler(fSLAACClient);
	}
	fSLAACClient->Start();

	if (fDHCPv6Client == NULL) {
		fDHCPv6Client = new DHCPv6Client(fTarget, fDevice.String());
		AddHandler(fDHCPv6Client);
	}
	fDHCPv6Client->Start();
}


void
AutoconfigLooper::_ConfigureIPv4()
{
	if (!fAutoIPv4) {
		// a looper that only configures IPv6 (static IPv4 address)
		return;
	}

	// start with DHCP

	if (fCurrentClient == NULL) {
		fCurrentClient = new DHCPClient(fTarget, fDevice.String());
		AddHandler(fCurrentClient);
	}

	// set IFF_CONFIGURING flag on interface

	BNetworkInterface interface(fDevice.String());
	int32 flags = interface.Flags() & ~IFF_AUTO_CONFIGURED;
	interface.SetFlags(flags | IFF_CONFIGURING);

	if (fCurrentClient->Start() == B_OK)
		return;

	_ConfigureIPv4Failed();
}


void
AutoconfigLooper::_ConfigureIPv4Failed()
{
	_RemoveClient();

	puts("DHCP failed miserably!");

	// DHCP obviously didn't work out, take some default values for now
	// TODO: have a look at zeroconf
	// TODO: this could also be done add-on based

	BNetworkInterface interface(fDevice.String());
	if ((interface.Flags() & IFF_CONFIGURING) == 0) {
		// Someone else configured the interface in the mean time
		return;
	}

	BMessage message(kMsgConfigureInterface);
	message.AddString("device", fDevice.String());
	message.AddBool("auto_configured", true);

	BNetworkAddress link;
	uint8 last = 56;
	if (interface.GetHardwareAddress(link) == B_OK) {
		// choose IP address depending on the MAC address, if available
		uint8* mac = link.LinkLevelAddress();
		last = mac[0] ^ mac[1] ^ mac[2] ^ mac[3] ^ mac[4] ^ mac[5];
		if (last > 253)
			last = 253;
		else if (last == 0)
			last = 1;
	}

	// IANA defined the default autoconfig network (for when a DHCP request
	// fails for some reason) as being 169.254.0.0/255.255.0.0. We are only
	// generating the last octet but we could also use the 2 last octets if
	// wanted.
	char string[64];
	snprintf(string, sizeof(string), "169.254.0.%u", last);

	BMessage address;
	address.AddInt32("family", AF_INET);
	address.AddString("address", string);
	message.AddMessage("address", &address);

	// Name ourselves as the reply target: the net_server only takes an
	// auto-configuration from the looper in charge of the device.
	fTarget.SendMessage(&message, this);
}


void
AutoconfigLooper::_ReadyToRun()
{
	start_watching_network(B_WATCH_NETWORK_INTERFACE_CHANGES
		| B_WATCH_NETWORK_LINK_CHANGES | B_WATCH_NETWORK_WLAN_CHANGES, this);

	BMessage check(kMsgCheckConfiguration);
	fCheckRunner = new BMessageRunner(this, &check,
		kCheckConfigurationInterval);

	BNetworkInterface interface(fDevice.String());
	if (interface.HasLink()) {
		if (fAutoIPv4)
			_ConfigureIPv4();
		if (fAutoIPv6)
			_ConfigureIPv6();

		// Also make sure we don't spuriously try to configure again from
		// a link changed notification that might race us.
		fLastMediaStatus |= IFM_ACTIVE;
		fHadLink = true;
		fLinkChanged = system_time();
	}
}


void
AutoconfigLooper::_NetworkMonitorNotification(BMessage* message)
{
	int32 opcode;
	BString device;
	if (message->FindString("device", &device) != B_OK) {
		if (message->FindString("interface", &device) != B_OK)
			return;

		// TODO: Clean this mess up. Wireless devices currently use their
		// "device_name" in the interface field. First of all the
		// joins/leaves/scans should be device, not interface specific, so
		// the field should be changed. Then the device_name as seen by the
		// driver is missing the "/dev" part, as it is a relative path within
		// "/dev". On the other hand the net stack uses names that include
		// "/dev" as it uses them to open the fds, hence a full absolute path.
		// Note that the wpa_supplicant does the same workaround as we do here
		// to build an interface name, so that has to be changed as well when
		// this is fixed.
		// Interfaces of devices in /dev use the full path as their name.
		if (!device.StartsWith("/"))
			device.Prepend("/dev/");
	}

	if (device != fDevice || message->FindInt32("opcode", &opcode) != B_OK)
		return;

	switch (opcode) {
		case B_NETWORK_INTERFACE_CHANGED:
		{
			int32 oldFlags;
			int32 newFlags;
			if (message->FindInt32("old flags", &oldFlags) != B_OK
				|| message->FindInt32("new flags", &newFlags) != B_OK
				|| (oldFlags & IFF_UP) != 0 || (newFlags & IFF_UP) == 0)
				break;

			// The interface was taken down and up again (ifconfig, the
			// Network preferences, a device reopened): that deleted all of
			// its routes, including the lease's default route.
			if (fCurrentClient != NULL)
				_CheckConfiguration();
			else if ((fLastMediaStatus & IFM_ACTIVE) != 0
				&& BNetworkInterface(fDevice.String()).HasLink())
				_ConfigureIPv4();
			break;
		}

		case B_NETWORK_DEVICE_LINK_CHANGED:
		{
			int32 media;
			if (message->FindInt32("media", &media) != B_OK)
				break;

			if (((fLastMediaStatus ^ media) & IFM_ACTIVE) != 0) {
				fLinkChanged = system_time();
				if ((media & IFM_ACTIVE) != 0)
					fHadLink = true;
			}

			if ((fLastMediaStatus & IFM_ACTIVE) != 0
				&& (media & IFM_ACTIVE) != 0) {
				// Still (or again, without us seeing it go) linked: make
				// sure the lease is still in place.
				_CheckConfiguration();
			} else if ((fLastMediaStatus & IFM_ACTIVE) == 0
				&& (media & IFM_ACTIVE) != 0) {
				// Someone joined a network: auto-join may follow it again
				fLeftNetwork = false;

				// Reconfigure the interface when we have a link again
				if (fAutoIPv4)
					_ConfigureIPv4();
				if (fAutoIPv6)
					_ConfigureIPv6();
			} else if ((media & IFM_ACTIVE) == 0) {
				if (fCurrentClient != NULL)
					fCurrentClient->KeepLease();
				_RemoveClient();
				_RemoveSLAAC();
				_RemoveDHCPv6();

				// The lease's name servers can't be reached any more: let
				// the net_server write resolv.conf without them. The next
				// lease brings them back.
				BMessage resolver(kMsgConfigureResolver);
				resolver.AddString("device", fDevice.String());
				fTarget.SendMessage(&resolver, this);

				if (fConfigured && (fLastMediaStatus & IFM_ACTIVE) != 0) {
					// A link that worked went: the supplicant looks for its
					// network again by itself. Give it the time of an
					// attempt before auto-join meddles. A link that never got
					// an address (the WPA handshake failed) keeps waiting for
					// the timeout of its attempt.
					fJoiningNetwork = true;
					fJoinStarted = system_time();
					fJoinTimeout = kMinAutoJoinTimeout;
				}
				fConfigured = false;
			}

			fLastMediaStatus = media;
			break;
		}

		case B_NETWORK_WLAN_SCANNED:
		{
			if ((fLastMediaStatus & IFM_ACTIVE) != 0 || fLeftNetwork
				|| (fJoiningNetwork
					&& system_time() - fJoinStarted < fJoinTimeout)) {
				// We already have a link, were told to stay off the
				// network, or are already joining.
				break;
			}

			// One attempt in flight. If it has not produced a link within
			// fJoinTimeout (the wrong network, the supplicant gave up, ...),
			// a later scan notification retries, after a longer wait.
			if (fJoiningNetwork) {
				fJoinTimeout = std::min(fJoinTimeout * 2,
					kMaxAutoJoinTimeout);
			}
			fJoiningNetwork = true;
			fJoinStarted = system_time();

			BMessage message(kMsgAutoJoinNetwork);
			message.AddString("device", fDevice);
			fTarget.SendMessage(&message);
			break;
		}
	}
}


/*!	The driver takes its interface down for sleep. A lid check can run
	this looper every 30 seconds, often enough to restart the interface
	while the devices are still suspended. Give it the full time to come
	back after resume even if no check ran during the sleep.
*/
bool
AutoconfigLooper::_DevicesSuspended()
{
	uint32 generation;
	if (_kern_generic_syscall(DEVICE_MANAGER_SYSCALLS, DM_GET_SUSPEND_GENERATION,
			&generation, sizeof(generation)) != B_OK) {
		return false;
	}

	if (generation != fSuspendGeneration) {
		fSuspendGeneration = generation;
		fLinkChanged = system_time();
	}
	return (generation & 1) != 0;
}


void
AutoconfigLooper::_CheckConfiguration()
{
	if (fCurrentClient != NULL)
		fCurrentClient->CheckConfiguration();
}


/*!	Restarts a wireless interface that is up and configured by us when it
	has a link but no lease \a kLeaseWait after the link came, or no link
	\a kLinkWait after it went (see kLeaseWait).
*/
void
AutoconfigLooper::_CheckWirelessLink()
{
	// Keep the gap check for an older kernel or a delayed looper.
	bigtime_t now = system_time();
	if (fLastLinkCheck != 0
		&& now - fLastLinkCheck > 3 * kCheckConfigurationInterval) {
		fLinkChanged = now;
	}
	fLastLinkCheck = now;

	BNetworkInterface interface(fDevice.String());
	if (!interface.Exists())
		return;

	uint32 flags = interface.Flags();
	if ((flags & IFF_UP) == 0
		|| (flags & (IFF_AUTO_CONFIGURED | IFF_CONFIGURING)) == 0
		|| !BNetworkDevice(fDevice.String()).IsWireless()) {
		// taken down or configured by hand: not ours to restart
		fRestarts = 0;
		return;
	}

	bigtime_t wait = (interface.HasLink() ? kLeaseWait : kLinkWait)
		<< std::min(fRestarts, kMaxWaitShift);
	bigtime_t since = now - fLinkChanged;

	if (interface.HasLink()) {
		if (fCurrentClient == NULL) {
			// linked, but the notification that would have started the
			// client got lost (or came while it was being restarted)
			if ((fLastMediaStatus & IFM_ACTIVE) == 0 && since > 5000000LL) {
				fLastMediaStatus |= IFM_ACTIVE;
				fHadLink = true;
				_ConfigureIPv4();
			}
			return;
		}
		if (fCurrentClient->HasLease()) {
			fRestarts = 0;
			return;
		}
		if (since > wait)
			_RestartWireless("no DHCP lease", since);
		return;
	}

	if (fHadLink && since > wait)
		_RestartWireless("the link did not come back", since);
}


void
AutoconfigLooper::_RestartWireless(const char* reason, bigtime_t since)
{
	// The interface queries may have spanned a sleep.
	uint32 generation = fSuspendGeneration;
	if (_DevicesSuspended() || generation != fSuspendGeneration)
		return;

	syslog(LOG_NOTICE, "%s: %s %" B_PRIdBIGTIME " s after the link %s: "
		"restarting the interface (restart %" B_PRId32 ")\n", fDevice.String(),
		reason, since / 1000000,
		BNetworkInterface(fDevice.String()).HasLink() ? "came" : "went",
		fRestarts + 1);

	// The lease stays ours: the next client asks for the same address.
	if (fCurrentClient != NULL)
		fCurrentClient->KeepLease();
	_RemoveClient();
	fLastMediaStatus &= ~IFM_ACTIVE;
	fLinkChanged = system_time();
	fRestarts++;

	// From the second restart on, net_server may also join a saved
	// network again after the next scan (the driver may have lost the
	// network it was told to join).
	if (fRestarts > 1)
		fJoiningNetwork = false;

	BNetworkInterface interface(fDevice.String());
	uint32 flags = interface.Flags();
	interface.SetFlags(flags & ~IFF_UP);
	status_t status = interface.SetFlags(flags | IFF_UP);
	if (status != B_OK) {
		syslog(LOG_ERR, "%s: could not take the interface up again: %s\n",
			fDevice.String(), strerror(status));
	}
}


void
AutoconfigLooper::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgReadyToRun:
			_ReadyToRun();
			break;

		case kMsgAutoConfigureFailed:
			_ConfigureIPv4Failed();
			break;

		case kMsgCheckConfiguration:
			if (_DevicesSuspended())
				break;
			_CheckConfiguration();
			_CheckWirelessLink();
			break;

		case kMsgLeftNetwork:
			fHadLink = false;
			fRestarts = 0;
			fJoiningNetwork = false;
			fLeftNetwork = true;
			break;

		case kMsgUserJoiningNetwork:
			fLeftNetwork = false;
			fJoiningNetwork = true;
			fJoinStarted = system_time();
			fJoinTimeout = std::max(fJoinTimeout, kUserJoinTimeout);
			break;

		case kMsgInterfaceConfigured:
			fConfigured = true;
			fJoinTimeout = kMinAutoJoinTimeout;
			break;

		case B_NETWORK_MONITOR:
			_NetworkMonitorNotification(message);
			break;

		default:
			BLooper::MessageReceived(message);
			break;
	}
}

