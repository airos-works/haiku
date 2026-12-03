/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef FINGERPRINT_TRACE_H
#define FINGERPRINT_TRACE_H


#include <syslog.h>


extern bool gTrace;
	// FINGERPRINT_TRACE in the environment, or the file
	// ~/config/settings/system/fingerprint/trace


#define TRACE(x...) \
	do { \
		if (gTrace) \
			syslog(LOG_DEBUG, "fingerprint_server: " x); \
	} while (false)
#define ERROR(x...)	syslog(LOG_ERR, "fingerprint_server: " x)
#define INFORM(x...)	syslog(LOG_INFO, "fingerprint_server: " x)


#endif	// FINGERPRINT_TRACE_H
