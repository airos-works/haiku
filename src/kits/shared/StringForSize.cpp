/*
 * Copyright 2010-2024 Haiku Inc. All rights reserved.
 * Copyright 2013, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */

#include "StringForSize.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include <NumberFormat.h>
#include <StringFormat.h>
#include <SystemCatalog.h>


using BPrivate::gSystemCatalog;


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "StringForSize"

static BNumberFormat* sNumberFormat0;
static BNumberFormat* sNumberFormat2;
static pthread_once_t sNumberFormatInit = PTHREAD_ONCE_INIT;


namespace BPrivate {


static void
InitializeNumberFormats()
{
	sNumberFormat0 = new BNumberFormat;
	sNumberFormat0->SetPrecision(0);

	sNumberFormat2 = new BNumberFormat;
	sNumberFormat2->SetPrecision(2);
}


const char*
string_for_size(double size, char* string, size_t stringSize)
{
	const char* kFormats[] = {
		B_TRANSLATE_MARK_COMMENT("{0, plural, one{%s byte} other{%s bytes}}", "size unit"),
		B_TRANSLATE_MARK_COMMENT("%s KiB", "size unit"),
		B_TRANSLATE_MARK_COMMENT("%s MiB", "size unit"),
		B_TRANSLATE_MARK_COMMENT("%s GiB", "size unit"),
		B_TRANSLATE_MARK_COMMENT("%s TiB", "size unit")
	};

	size_t index = 0;
	while (index < B_COUNT_OF(kFormats) - 1 && size >= 1000.0) {
		size /= 1024.0;
		index++;
	}

	BString format;
	BStringFormat formatter(
		gSystemCatalog.GetString(kFormats[index], B_TRANSLATION_CONTEXT, "size unit"));
	formatter.Format(format, size);

	// Initializing and changing the parameters of BNumberFormats is expensive,
	// so we cache the two we need globally.
	pthread_once(&sNumberFormatInit, InitializeNumberFormats);

	BString printedSize;
	BNumberFormat* numberFormat = (index == 0) ? sNumberFormat0 : sNumberFormat2;
	numberFormat->Format(printedSize, size);

	snprintf(string, stringSize, format.String(), printedSize.String());

	return string;
}


int64
parse_size(const char* sizeString)
{
	char* end;
	errno = 0;
	int64 size = strtoll(sizeString, &end, 0);
	if (errno == ERANGE || end == sizeString || size < 0)
		return -1;

	int shift;
	switch (tolower((unsigned char)*end)) {
		case 't':
			shift = 40;
			break;
		case 'g':
			shift = 30;
			break;
		case 'm':
			shift = 20;
			break;
		case 'k':
			shift = 10;
			break;
		case '\0':
			return size;
		default:
			return -1;
	}

	if (size > (INT64_MAX >> shift))
		return -1;
	return size << shift;
}


}	// namespace BPrivate

