/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _MEDIA_RECORD_H
#define _MEDIA_RECORD_H


#include <SupportDefs.h>


/*!	Records from the system's audio input; with \a path, into that WAV
	file. */
int media_record(bigtime_t duration, const char* path = NULL);


#endif	// _MEDIA_RECORD_H
