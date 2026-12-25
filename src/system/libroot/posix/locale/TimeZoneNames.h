/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _LIBROOT_TIME_ZONE_NAMES_H
#define _LIBROOT_TIME_ZONE_NAMES_H


#include <SupportDefs.h>


namespace BPrivate {
namespace Libroot {


// ICU's data the tables were made from
extern const char kTimeZoneDataFile[];
extern const char kTimeZoneResource[];
extern const char kTimeZoneDataVersion[];


/*!	The short name ICU gives a time zone, without DST and with it, in the
	language of a locale.
*/
class TimeZoneNames {
public:
								TimeZoneNames(const char* locale, int64 now);
									// "ll", "ll_CC", either with an encoding,
									// or "POSIX"

			const char*			NameFor(int32 zoneIndex, int32 offset,
									bool dst) const;
									// NULL, if only ICU knows it

private:
			int32				fFormat;
			int32				fNameSet;
};


}	// namespace Libroot
}	// namespace BPrivate


#endif	// _LIBROOT_TIME_ZONE_NAMES_H
