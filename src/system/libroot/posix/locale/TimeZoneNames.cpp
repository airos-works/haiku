/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "TimeZoneNames.h"

#include <string.h>

#include "TimeZoneTables.h"


namespace BPrivate {
namespace Libroot {


const char kTimeZoneDataFile[] = "/boot/system/data/icu/" TIME_ZONE_ICU_VERSION
	"/" TIME_ZONE_ICU_DATA ".dat";
const char kTimeZoneResource[] = TIME_ZONE_ICU_DATA "/zoneinfo64.res";
const char kTimeZoneDataVersion[] = TIME_ZONE_DATA_VERSION;


TimeZoneNames::TimeZoneNames(const char* locale, int64 now)
	:
	fFormat(-1),
	fNameSet(-1)
{
	// ICU's names are those of today: before that date, which is what a
	// computer without a clock has at first, a few zones had others.
	if (now < kTimeZoneNamesSince)
		return;

	const size_t length = strcspn(locale, ".");
	size_t lower = 0;
	size_t upper = B_COUNT_OF(kTimeZoneLocales);
	while (lower < upper) {
		size_t middle = (lower + upper) / 2;
		const TimeZoneLocale& entry = kTimeZoneLocales[middle];
		int difference = strncmp(locale, entry.name, length);
		if (difference == 0 && entry.name[length] != '\0')
			difference = -1;
		if (difference == 0) {
			fFormat = entry.format;
			fNameSet = entry.nameSet;
			return;
		}
		if (difference < 0)
			upper = middle;
		else
			lower = middle + 1;
	}
}


/*!	Zones without a name, in that language, have one made of their \a offset. */
const char*
TimeZoneNames::NameFor(int32 zoneIndex, int32 offset, bool dst) const
{
	if (fFormat < 0 || zoneIndex < 0
		|| zoneIndex >= (int32)B_COUNT_OF(kTimeZoneGroups)) {
		return NULL;
	}

	const uint8 group = kTimeZoneGroups[zoneIndex];
	if (group == 255) {
		// ICU's zone for names it doesn't know, which has an entry, too
		return NULL;
	}

	for (int32 i = kTimeZoneNameSets[fNameSet];
			i < kTimeZoneNameSets[fNameSet + 1]; i++) {
		const TimeZoneName& name = kTimeZoneNames[i];
		if (name.group == group) {
			uint16 string = dst ? name.dst : name.standard;
			if (string != 0)
				return kTimeZoneStrings + string;
			break;
		}
	}

	for (size_t i = 0; i < B_COUNT_OF(kTimeZoneOffsets); i++) {
		if (kTimeZoneOffsets[i] == offset)
			return kTimeZoneStrings + kTimeZoneOffsetNames[fFormat][i];
	}
	return NULL;
}


}	// namespace Libroot
}	// namespace BPrivate
