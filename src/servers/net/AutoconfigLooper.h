/*
 * Copyright 2006-2008, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 */
#ifndef AUTOCONFIG_LOOPER_H
#define AUTOCONFIG_LOOPER_H


#include <Looper.h>
#include <Messenger.h>
#include <String.h>
#include <netinet6/in6.h>

class AutoconfigClient;
class BMessageRunner;
class DHCPv6Client;
class SLAACClient;

static const uint32 kMsgLeftNetwork = 'lfnw';
	// to the looper of a wireless device that was told to leave its network:
	// it is not restarted for having lost its link

class AutoconfigLooper : public BLooper {
public:
								AutoconfigLooper(BMessenger target,
									const char* device,
									bool autoIPv4 = true,
									bool autoIPv6 = true);
	virtual						~AutoconfigLooper();

	virtual	void				MessageReceived(BMessage* message);

			BMessenger			Target() const { return fTarget; }

private:
			void				_RemoveClient();
			void				_RemoveSLAAC();
			void				_RemoveDHCPv6();
			void				_ConfigureIPv4();
			void				_ConfigureIPv6();
			void				_ConfigureIPv4Failed();
			void				_ReadyToRun();
			void				_NetworkMonitorNotification(BMessage* message);
			bool				_DevicesSuspended();
			void				_CheckConfiguration();
			void				_CheckWirelessLink();
			void				_RestartWireless(const char* reason,
									bigtime_t since);

			BMessenger			fTarget;
			BString				fDevice;
			AutoconfigClient*	fCurrentClient;
			BMessageRunner*		fCheckRunner;
			SLAACClient*		fSLAACClient;
			DHCPv6Client*		fDHCPv6Client;
			int32				fLastMediaStatus;
			bool				fJoiningNetwork;
			bigtime_t			fLinkChanged;
				// when the link last came or went
			bool				fHadLink;
			bigtime_t			fLastLinkCheck;
			uint32				fSuspendGeneration;
			int32				fRestarts;
				// restarts of a wireless interface since it last had a
				// lease
			bool				fAutoIPv4;
			bool				fAutoIPv6;
};

#endif	// AUTOCONFIG_LOOPER_H
