/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */
#ifndef LE_PASSKEY_WINDOW_H
#define LE_PASSKEY_WINDOW_H

#include <SupportDefs.h>

namespace Bluetooth {
class LESMPUserAgent;
}

bool RequestLEPasskey(const char* application, const char* device,
	Bluetooth::LESMPUserAgent& agent, bigtime_t deadline, uint32& passkey);

#endif
