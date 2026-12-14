/*
 * Copyright 2026, air/OS.
 * Copyright 2026 Renku Mobile contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef SYSTEM_STATUS_H
#define SYSTEM_STATUS_H

/*	SystemStatus: what the status bar and the quick settings show about the
	device.
*/

#include <FormattingConventions.h>
#include <String.h>

#include <time.h>


enum NetworkState {
	kNetworkOffline,
	kNetworkWired,
	kNetworkWireless
};


struct SystemStatus {
	NetworkState	network;
	BString			networkName;	// interface, or the Wi-Fi network
	int32			wirelessBars;
	bool			charging;
	bool			hasBattery;
	float			batteryLevel;	// 0..1, when hasBattery

	void			Refresh();
};


// the time and the day as the user's locale writes them
BString clock_text(time_t now = time(NULL));
BString date_text(time_t now = time(NULL),
	BDateFormatStyle style = B_FULL_DATE_FORMAT);


#endif	// SYSTEM_STATUS_H
